#include "forms/validation.h"

#include <cmath>
#include <cstdio>
#include <functional>

#include "net/url.h"

namespace forms {

Validity validity_states(const Control& control);

namespace {

bool is_alnum(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

// The spec's "valid email address" grammar: a local part of letters,
// digits and !#$%&'*+/=?^_`{|}~.-, an @, then labels of letters, digits
// and inner hyphens, at most 63 long, joined by dots.
bool local_char(char32_t c) { return is_alnum(c) || std::u32string_view(U".!#$%&'*+/=?^_`{|}~-").find(c) != std::u32string_view::npos; }

bool valid_domain(std::u32string_view domain) {
    size_t start = 0;
    for (;;) {
        size_t dot = domain.find('.', start);
        std::u32string_view label = domain.substr(start, dot == std::u32string_view::npos ? dot : dot - start);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        for (char32_t c : label)
            if (!is_alnum(c) && c != '-') return false;
        if (dot == std::u32string_view::npos) return true;
        start = dot + 1;
    }
}

bool valid_email(std::u32string_view s) {
    size_t at = s.find('@');
    if (at == std::u32string_view::npos || at == 0) return false;
    for (size_t i = 0; i < at; i++)
        if (!local_char(s[i])) return false;
    return valid_domain(s.substr(at + 1));
}

// Splits a multiple email field's value at commas.
std::vector<std::u32string> split_commas(const std::u32string& s) {
    std::vector<std::u32string> out;
    size_t start = 0;
    for (;;) {
        size_t comma = s.find(',', start);
        out.push_back(s.substr(start, comma == std::u32string::npos ? comma : comma - start));
        if (comma == std::u32string::npos) return out;
        start = comma + 1;
    }
}

bool email_mismatch(const InputElement& input, const std::u32string& value) {
    if (value.empty()) return false;
    if (!input.has_attribute(U"multiple")) return !valid_email(value);
    for (const auto& address : split_commas(value))
        if (!valid_email(address)) return true;
    return false;
}

std::optional<long> attribute_integer(const dom::Element& e, std::u32string_view name) {
    auto v = e.attribute(name);
    if (!v || v->empty()) return std::nullopt;
    long n = 0;
    for (char32_t c : *v) {
        if (c < '0' || c > '9') return std::nullopt;
        n = n * 10 + (c - '0');
        if (n > 1'000'000'000) return std::nullopt;
    }
    return n;
}

std::optional<double> attribute_number(const dom::Element& e, std::u32string_view name) {
    auto v = e.attribute(name);
    return v ? parse_number(*v) : std::nullopt;
}

// The step, or nullopt for "any"; 1 if missing or invalid.
std::optional<double> step_of(const InputElement& input) {
    auto v = input.attribute(U"step");
    if (v) {
        std::u32string lowered;
        for (char32_t c : *v) lowered += c >= 'A' && c <= 'Z' ? c + 0x20 : c;
        if (lowered == U"any") return std::nullopt;
        if (auto n = parse_number(*v); n && *n > 0) return *n;
    }
    return 1;
}

// The step base: min, else the value attribute, else 0.
double step_base(const InputElement& input) {
    if (auto min = attribute_number(input, U"min")) return *min;
    if (auto value = attribute_number(input, U"value")) return *value;
    return 0;
}

bool step_mismatch(const InputElement& input, double value) {
    auto step = step_of(input);
    if (!step) return false;
    double steps = (value - step_base(input)) / *step;
    return std::fabs(steps - std::round(steps)) > 1e-9 * std::max(1.0, std::fabs(steps));
}

// The shortest text that reads back as the same number.
std::u32string number_text(double v) {
    char buffer[40];
    for (int precision = 1; precision <= 17; precision++) {
        std::snprintf(buffer, sizeof buffer, "%.*g", precision, v);
        if (std::strtod(buffer, nullptr) == v) break;
    }
    return std::u32string(buffer, buffer + std::char_traits<char>::length(buffer));
}

std::u32string count_text(size_t n) { return number_text(static_cast<double>(n)); }

bool radio_group_checked(const InputElement& radio) {
    auto name = radio.attribute(U"name");
    if (!name || name->empty()) return radio.checked();
    const dom::Node* root = &radio;
    while (root->parent()) root = root->parent();
    bool checked = false;
    FormElement* owner = radio.form_owner();
    std::function<void(const dom::Node&)> visit = [&](const dom::Node& node) {
        for (const dom::Node* child : node.children()) {
            if (auto* other = dynamic_cast<const InputElement*>(child);
                other && other->type() == InputType::Radio && other->checked() && other->form_owner() == owner &&
                other->attribute(U"name") == name)
                checked = true;
            visit(*child);
        }
    };
    visit(*root);
    return checked;
}

bool length_limited(const InputElement& input) {
    switch (input.type()) {
    case InputType::Text:
    case InputType::Search:
    case InputType::Tel:
    case InputType::Url:
    case InputType::Email:
    case InputType::Password: return true;
    default: return false;
    }
}

void check_length(const TextControl& control, const std::u32string& value, Validity& v) {
    if (!control.edited_by_user() || value.empty()) return;
    if (auto max = attribute_integer(control, U"maxlength"); max && value.size() > static_cast<size_t>(*max))
        v.too_long = true;
    if (auto min = attribute_integer(control, U"minlength"); min && value.size() < static_cast<size_t>(*min))
        v.too_short = true;
}

// Chrome's detailed message for an email address that doesn't parse.
std::u32string email_message(const std::u32string& address) {
    if (address.empty()) return U"Please enter a non-empty email address.";
    size_t at = address.find('@');
    if (at == std::u32string::npos)
        return U"Please include an '@' in the email address. '" + address + U"' is missing an '@'.";
    std::u32string local = address.substr(0, at), domain = address.substr(at + 1);
    if (local.empty()) return U"Please enter a part followed by '@'. '" + address + U"' is incomplete.";
    if (domain.empty()) return U"Please enter a part following '@'. '" + address + U"' is incomplete.";
    for (char32_t c : local)
        if (!local_char(c))
            return U"A part followed by '@' should not contain the symbol '" + std::u32string(1, c) + U"'.";
    for (char32_t c : domain)
        if (!is_alnum(c) && c != '-' && c != '.')
            return U"A part following '@' should not contain the symbol '" + std::u32string(1, c) + U"'.";
    if (!valid_domain(domain)) return U"'.' is used at a wrong position in '" + domain + U"'.";
    return U"Please enter an email address.";
}

}  // namespace

bool is_candidate(const Control& control) {
    if (is_disabled(control)) return false;
    for (const dom::Node* n = control.parent(); n; n = n->parent())
        if (const dom::Element* e = n->as_element(); e && e->is_html(U"datalist")) return false;
    if (auto* input = dynamic_cast<const InputElement*>(&control)) {
        if (input->type() == InputType::Hidden || input->type() == InputType::Reset ||
            input->type() == InputType::Button)
            return false;
        return !(input->is_text_field() && input->read_only());
    }
    if (auto* button = dynamic_cast<const ButtonElement*>(&control)) return button->type() == ButtonElement::Type::Submit;
    if (auto* textarea = dynamic_cast<const TextAreaElement*>(&control)) return !textarea->read_only();
    return true;
}

Validity validity(const Control& control) {
    Validity v = validity_states(control);
    v.custom_error = !control.custom_validity.empty();
    return v;
}

Validity validity_states(const Control& control) {
    Validity v;
    bool required = control.has_attribute(U"required");
    if (auto* input = dynamic_cast<const InputElement*>(&control)) {
        std::u32string value = input->value();
        switch (input->type()) {
        case InputType::Checkbox: v.value_missing = required && !input->checked(); return v;
        case InputType::Radio: {
            // Required if any radio in its group is; this one's enough here.
            v.value_missing = required && !radio_group_checked(*input);
            return v;
        }
        default: break;
        }
        if (!input->is_text_field()) return v;
        v.value_missing = required && value.empty();
        if (input->type() == InputType::Email) v.type_mismatch = email_mismatch(*input, value);
        if (input->type() == InputType::Url) v.type_mismatch = !value.empty() && !net::parse_url(value);
        if (length_limited(*input)) check_length(*input, value, v);
        if (input->type() == InputType::Number) {
            v.bad_input = input->bad_input();
            if (auto number = parse_number(value)) {
                if (auto min = attribute_number(*input, U"min"); min && *number < *min) v.range_underflow = true;
                if (auto max = attribute_number(*input, U"max"); max && *number > *max) v.range_overflow = true;
                v.step_mismatch = step_mismatch(*input, *number);
            }
        }
        return v;
    }
    if (auto* textarea = dynamic_cast<const TextAreaElement*>(&control)) {
        v.value_missing = required && textarea->value().empty();
        check_length(*textarea, textarea->value(), v);
        return v;
    }
    if (auto* select = dynamic_cast<const SelectElement*>(&control)) {
        if (required) {
            int selected = 0;
            bool only_placeholder = true;
            for (OptionElement* option : select->options()) {
                if (!option->selected) continue;
                selected++;
                if (option != select->placeholder_option()) only_placeholder = false;
            }
            v.value_missing = selected == 0 || only_placeholder;
        }
    }
    return v;
}

std::u32string validation_message(const Control& control) {
    if (!control.custom_validity.empty()) return control.custom_validity;
    Validity v = validity(control);
    auto* input = dynamic_cast<const InputElement*>(&control);
    if (v.value_missing) {
        if (input && input->type() == InputType::Checkbox) return U"Please check this box if you want to proceed.";
        if (input && input->type() == InputType::Radio) return U"Please select one of these options.";
        if (dynamic_cast<const SelectElement*>(&control)) return U"Please select an item in the list.";
        if (!(input && input->bad_input())) return U"Please fill out this field.";
    }
    if (v.bad_input) return U"Please enter a number.";
    if (v.type_mismatch && input) {
        if (input->type() == InputType::Url) return U"Please enter a URL.";
        std::u32string value = input->value();
        if (!input->has_attribute(U"multiple")) return email_message(value);
        for (const auto& address : split_commas(value))
            if (!valid_email(address)) return email_message(address);
        return U"Please enter a comma separated list of email addresses.";
    }
    auto* text_control = dynamic_cast<const TextControl*>(&control);
    if (v.too_long && text_control) {
        auto max = attribute_integer(control, U"maxlength");
        return U"Please shorten this text to " + count_text(*max) + U" characters or less (you are currently using " +
               count_text(text_control->value().size()) + U" characters).";
    }
    if (v.too_short && text_control) {
        auto min = attribute_integer(control, U"minlength");
        size_t length = text_control->value().size();
        return U"Please lengthen this text to " + count_text(*min) + U" characters or more (you are currently using " +
               (length == 1 ? U"1 character" : count_text(length) + U" characters") + U").";
    }
    if (input && (v.range_underflow || v.range_overflow || v.step_mismatch)) {
        if (v.range_underflow)
            return U"Value must be greater than or equal to " + number_text(*attribute_number(*input, U"min")) + U".";
        if (v.range_overflow)
            return U"Value must be less than or equal to " + number_text(*attribute_number(*input, U"max")) + U".";
        // The two nearest valid values, or the one below if the one above
        // passes max.
        double step = *step_of(*input), base = step_base(*input);
        double value = *parse_number(input->value());
        double low = base + std::floor((value - base) / step) * step;
        double high = low + step;
        auto max = attribute_number(*input, U"max");
        if (max && high > *max)
            return U"Please enter a valid value. The nearest valid value is " + number_text(low) + U".";
        return U"Please enter a valid value. The two nearest valid values are " + number_text(low) + U" and " +
               number_text(high) + U".";
    }
    return U"";
}

}  // namespace forms
