#include "forms/elements.h"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>

#include "dialog/dialog_element.h"
#include "forms/validation.h"
#include "images/image_element.h"

namespace forms {

namespace {

char32_t lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }
std::u32string lowered(std::u32string s) {
    for (char32_t& c : s) c = lower(c);
    return s;
}
bool is_space(char32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

std::u32string strip_newlines(std::u32string s) {
    std::erase_if(s, [](char32_t c) { return c == '\n' || c == '\r'; });
    return s;
}

std::u32string strip_whitespace(const std::u32string& s) {
    size_t start = 0, end = s.size();
    while (start < end && is_space(s[start])) start++;
    while (end > start && is_space(s[end - 1])) end--;
    return s.substr(start, end - start);
}

std::u32string strip_and_collapse(const std::u32string& s) {
    std::u32string out;
    for (char32_t c : s) {
        if (!is_space(c))
            out += c;
        else if (!out.empty() && out.back() != ' ')
            out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// CR and CRLF become LF.
std::u32string normalise_newlines(const std::u32string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\r') {
            out += '\n';
            if (i + 1 < s.size() && s[i + 1] == '\n') i++;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::u32string text_content(const dom::Node& node) {
    std::u32string out;
    for (const dom::Node* child : node.children()) {
        if (child->type() == dom::Node::Type::Text)
            out += static_cast<const dom::Text*>(child)->data;
        else
            out += text_content(*child);
    }
    return out;
}

const dom::Node& root_of(const dom::Node& node) {
    const dom::Node* n = &node;
    while (n->parent()) n = n->parent();
    return *n;
}

dom::Element* element_by_id(const dom::Node& root, const std::u32string& id) {
    dom::Element* found = nullptr;
    each_element(root, [&](dom::Element& e) {
        if (!found && e.attribute(U"id") == id) found = &e;
    });
    return found;
}

dom::Element* new_div(dom::Document& document, std::u32string pseudo) {
    auto* div = document.create<dom::Element>(dom::Namespace::Html, U"div");
    div->set_shadow_pseudo(std::move(pseudo));
    return div;
}

// A select's display size: its size attribute if above zero, else 4
// with multiple and 1 without.
long display_size(const dom::Element& select) {
    if (auto v = select.attribute(U"size"))
        if (auto n = non_negative_integer(*v); n && *n > 0) return *n;
    return select.has_attribute(U"multiple") ? 4 : 1;
}

bool is_labelable(const dom::Element& e) {
    if (e.ns() != dom::Namespace::Html) return false;
    if (auto* input = dynamic_cast<const InputElement*>(&e)) return input->type() != InputType::Hidden;
    const auto& n = e.local_name();
    return n == U"button" || n == U"meter" || n == U"output" || n == U"progress" || n == U"select" ||
           n == U"textarea";
}

}  // namespace

void each_element(const dom::Node& root, const std::function<void(dom::Element&)>& visit) {
    for (dom::Node* child : root.children()) {
        if (dom::Element* e = child->as_element()) visit(*e);
        each_element(*child, visit);
    }
}

std::optional<long> non_negative_integer(const std::u32string& s) {
    size_t i = 0;
    while (i < s.size() && is_space(s[i])) i++;
    if (i < s.size() && s[i] == '+') i++;
    if (i == s.size() || s[i] < '0' || s[i] > '9') return std::nullopt;
    long v = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9' && v < 1'000'000'000) v = v * 10 + (s[i++] - '0');
    return v;
}


dom::Element* create_element(dom::Document& document, dom::Namespace ns, const std::u32string& name) {
    if (ns == dom::Namespace::Html) {
        if (name == U"form") return document.create<FormElement>(ns, name);
        if (name == U"input") return document.create<InputElement>(ns, name);
        if (name == U"textarea") return document.create<TextAreaElement>(ns, name);
        if (name == U"select") return document.create<SelectElement>(ns, name);
        if (name == U"option") return document.create<OptionElement>(ns, name);
        if (name == U"button") return document.create<ButtonElement>(ns, name);
        if (name == U"img") return document.create<images::ImageElement>(ns, name);
        if (name == U"dialog") return document.create<dialog::DialogElement>(ns, name);
    }
    return document.create<dom::Element>(ns, name);
}

void element_created(dom::Element& e) {
    if (auto* control = dynamic_cast<Control*>(&e)) {
        control->build_shadow_tree();
        control->reset();
    }
    // An img made with a src starts loading it.
    if (auto* image = dynamic_cast<images::ImageElement*>(&e); image && image->has_attribute(U"src")) image->update();
}

void prepare(dom::Document& document) {
    each_element(document, [](dom::Element& e) {
        if (auto* textarea = dynamic_cast<TextAreaElement*>(&e)) textarea->children_changed();
        if (auto* select = dynamic_cast<SelectElement*>(&e)) select->children_changed();
    });
}

// ---- Control ----

FormElement* Control::form_owner() const {
    if (parser_form_) return parser_form_;
    if (auto id = attribute(U"form")) return dynamic_cast<FormElement*>(element_by_id(root_of(*this), *id));
    for (dom::Node* n = parent(); n; n = n->parent())
        if (auto* form = dynamic_cast<FormElement*>(n)) return form;
    return nullptr;
}

// ---- TextControl ----

const std::u32string& TextControl::text() const {
    static const std::u32string empty;
    return text_ ? text_->data : empty;
}

void TextControl::set_text(std::u32string text, bool by_user) {
    if (text_) text_->set_data(std::move(text));
    if (by_user) edited_by_user_ = dirty_value_ = true;
}

void TextControl::set_text_by_user(std::u32string text) { set_text(std::move(text), true); }

bool TextControl::placeholder_shown() const { return has_attribute(U"placeholder") && text().empty(); }

bool TextControl::read_only() const { return has_attribute(U"readonly"); }

void TextControl::clear_shadow() {
    if (dom::ShadowRoot* root = shadow_root())
        while (!root->children().empty()) root->remove_child(root->children().back());
    inner_editor_ = nullptr;
    text_ = nullptr;
}

void TextControl::build_editor() {
    std::u32string kept = text();
    clear_shadow();
    dom::ShadowRoot* root = attach_shadow();
    dom::Document& doc = document();
    if (auto placeholder = attribute(U"placeholder")) {
        dom::Element* div = new_div(doc, U"placeholder");
        std::u32string text = single_line() ? strip_newlines(*placeholder) : normalise_newlines(*placeholder);
        div->append_child(doc.create<dom::Text>(std::move(text)));
        root->append_child(div);
    }
    inner_editor_ = new_div(doc, U"-internal-inner-editor");
    text_ = doc.create<dom::Text>(kept);
    inner_editor_->append_child(text_);
    root->append_child(inner_editor_);
}

// ---- InputElement ----

bool InputElement::is_text_field() const {
    switch (type_) {
    case InputType::Text:
    case InputType::Search:
    case InputType::Tel:
    case InputType::Url:
    case InputType::Email:
    case InputType::Password:
    case InputType::Number: return true;
    default: return false;
    }
}

std::u32string InputElement::sanitise(std::u32string value) const {
    switch (type_) {
    case InputType::Text:
    case InputType::Search:
    case InputType::Tel:
    case InputType::Password: return strip_newlines(std::move(value));
    case InputType::Url: return strip_whitespace(strip_newlines(std::move(value)));
    case InputType::Email: {
        if (!has_attribute(U"multiple")) return strip_whitespace(strip_newlines(std::move(value)));
        std::u32string out;
        size_t start = 0;
        for (;;) {
            size_t comma = value.find(',', start);
            if (!out.empty() || start > 0) out += ',';
            out += strip_whitespace(value.substr(start, comma == std::u32string::npos ? comma : comma - start));
            if (comma == std::u32string::npos) break;
            start = comma + 1;
        }
        return out;
    }
    case InputType::Number: return parse_number(value) ? value : U"";
    default: return value;
    }
}

std::u32string InputElement::value() const {
    if (is_text_field()) return sanitise(text());
    // The filename mode: a made-up path before the first file's name.
    if (type_ == InputType::File) return file_names_.empty() ? U"" : U"C:\\fakepath\\" + file_names_[0];
    auto v = attribute(U"value");
    if (type_ == InputType::Checkbox || type_ == InputType::Radio) return v.value_or(U"on");
    return v.value_or(U"");
}

bool InputElement::bad_input() const { return type_ == InputType::Number && !text().empty() && !parse_number(text()); }

void InputElement::set_checked(bool checked) {
    checked_ = checked;
    dirty_checkedness_ = true;
    if (type_ != InputType::Radio || !checked) return;
    for (InputElement* other : radio_group())
        if (other != this) other->checked_ = false;
}

std::vector<InputElement*> InputElement::radio_group() {
    auto name = attribute(U"name");
    if (type_ != InputType::Radio || !name || name->empty()) return {this};
    std::vector<InputElement*> group;
    FormElement* owner = form_owner();
    each_element(root_of(*this), [&](dom::Element& e) {
        auto* other = dynamic_cast<InputElement*>(&e);
        if (other && other->type_ == InputType::Radio && other->form_owner() == owner && other->attribute(U"name") == name)
            group.push_back(other);
    });
    return group;
}

void InputElement::build_shadow_tree() {
    static const std::pair<std::u32string_view, InputType> types[] = {
        {U"text", InputType::Text},         {U"search", InputType::Search},     {U"tel", InputType::Tel},
        {U"url", InputType::Url},           {U"email", InputType::Email},       {U"password", InputType::Password},
        {U"number", InputType::Number},     {U"checkbox", InputType::Checkbox}, {U"radio", InputType::Radio},
        {U"hidden", InputType::Hidden},     {U"submit", InputType::Submit},     {U"reset", InputType::Reset},
        {U"button", InputType::Button},     {U"file", InputType::File},
    };
    type_ = InputType::Text;
    file_label_ = nullptr;
    std::u32string type = lowered(attribute(U"type").value_or(U""));
    for (auto [name, t] : types)
        if (type == name) type_ = t;

    if (is_text_field()) {
        build_editor();
    } else if (is_button()) {
        clear_shadow();
        // Its label: the value, or Chrome's default label.
        std::u32string label = attribute(U"value").value_or(type_ == InputType::Submit  ? U"Submit"
                                                            : type_ == InputType::Reset ? U"Reset"
                                                                                        : U"");
        attach_shadow()->append_child(document().create<dom::Text>(std::move(label)));
    } else if (type_ == InputType::File) {
        // As Blink's FileInputType: a button, then what's chosen.
        clear_shadow();
        dom::ShadowRoot* root = attach_shadow();
        dom::Element* button = new_div(document(), U"-webkit-file-upload-button");
        button->append_child(document().create<dom::Text>(has_attribute(U"multiple") ? U"Choose Files" : U"Choose File"));
        root->append_child(button);
        file_label_ = document().create<dom::Text>(U"");
        root->append_child(file_label_);
        update_file_label();
    }
}

void InputElement::set_file_names(std::vector<std::u32string> names) {
    file_names_ = std::move(names);
    files_generation_++;
    update_file_label();
}

// Chrome's words: none chosen, the one's name, or how many.
void InputElement::update_file_label() {
    if (!file_label_) return;
    std::u32string text = file_names_.empty() ? (has_attribute(U"multiple") ? U"No files chosen" : U"No file chosen")
                          : file_names_.size() == 1 ? file_names_[0]
                                                    : [&] {
                                                          std::u32string n;
                                                          for (char c : std::to_string(file_names_.size())) n += c;
                                                          return n + U" files";
                                                      }();
    file_label_->set_data(text);
}

void InputElement::attribute_changed(const std::u32string& name) {
    if (name == U"type" || name == U"placeholder" || (is_button() && name == U"value") ||
        (type_ == InputType::File && name == U"multiple")) {
        // A new type keeps what was typed, sanitised for it.
        std::u32string kept = text();
        bool was_text_field = is_text_field();
        build_shadow_tree();
        if (is_text_field()) {
            if (was_text_field && edited_by_user()) set_text(sanitise(kept), false);
            else set_text(sanitise(attribute(U"value").value_or(U"")), false);
        }
        return;
    }
    if (name == U"value" && !dirty_value_) set_text(sanitise(attribute(U"value").value_or(U"")), false);
    if (name == U"checked" && !dirty_checkedness_) checked_ = has_attribute(U"checked");
}

void InputElement::set_value(std::u16string value) {
    std::u32string v;
    for (size_t i = 0; i < value.size(); i++) {
        char32_t c = value[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < value.size() && value[i + 1] >= 0xDC00 && value[i + 1] <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (value[++i] - 0xDC00);
        v += c;
    }
    if (is_text_field()) {
        set_text(sanitise(v), false);
        dirty_value_ = true;
        selection = {text().size(), text().size()};
    } else {
        set_attribute(U"value", v);
    }
}

void InputElement::reset() {
    Control::reset();
    if (type_ == InputType::File && !file_names_.empty()) set_file_names({});
    dirty_value_ = edited_by_user_ = false;
    set_text(sanitise(attribute(U"value").value_or(U"")), false);
    selection = {};
    checked_ = has_attribute(U"checked");
    dirty_checkedness_ = false;
}

// ---- TextAreaElement ----

void TextAreaElement::build_shadow_tree() { build_editor(); }

void TextAreaElement::reset() {
    Control::reset();
    dirty_value_ = edited_by_user_ = false;
    set_text(normalise_newlines(text_content(*this)), false);
    selection = {};
}

// The children changed steps: the raw value follows the text content
// until it's dirty.
void TextAreaElement::children_changed() {
    if (!dirty_value_ && inner_editor()) set_text(normalise_newlines(text_content(*this)), false);
}

void TextAreaElement::attribute_changed(const std::u32string& name) {
    if (name == U"placeholder") build_editor();
}

void TextAreaElement::set_value(std::u32string value) {
    set_text(normalise_newlines(value), false);
    dirty_value_ = true;
    selection = {text().size(), text().size()};
}

// ---- OptionElement and SelectElement ----

std::u32string OptionElement::value() const {
    if (auto v = attribute(U"value")) return *v;
    return strip_and_collapse(text_content(*this));
}

std::u32string OptionElement::label() const {
    if (auto v = attribute(U"label"); v && !v->empty()) return *v;
    return strip_and_collapse(text_content(*this));
}

SelectElement* OptionElement::select() const {
    dom::Node* p = parent();
    if (p && p->as_element() && p->as_element()->is_html(U"optgroup")) p = p->parent();
    return dynamic_cast<SelectElement*>(p);
}

void OptionElement::attribute_changed(const std::u32string& name) {
    if (name == U"selected" && !dirty) {
        selected = has_attribute(U"selected");
        if (SelectElement* s = select()) {
            if (selected && !s->multiple())
                for (OptionElement* o : s->options())
                    if (o != this) o->selected = false;
            s->update_selectedness();
            s->update_label();
        }
    }
    if (name == U"label" || name == U"value")
        if (SelectElement* s = select()) s->update_label();
}

void OptionElement::children_changed() {
    if (SelectElement* s = select()) s->update_label();
}

bool OptionElement::disabled() const {
    if (has_attribute(U"disabled")) return true;
    const dom::Element* parent_element = parent() ? parent()->as_element() : nullptr;
    return parent_element && parent_element->is_html(U"optgroup") && parent_element->has_attribute(U"disabled");
}

std::vector<OptionElement*> SelectElement::options() const {
    std::vector<OptionElement*> out;
    for (dom::Node* child : children()) {
        if (auto* option = dynamic_cast<OptionElement*>(child)) {
            out.push_back(option);
        } else if (dom::Element* e = child->as_element(); e && e->is_html(U"optgroup")) {
            for (dom::Node* grandchild : e->children())
                if (auto* option = dynamic_cast<OptionElement*>(grandchild)) out.push_back(option);
        }
    }
    return out;
}

OptionElement* SelectElement::selected_option() const {
    for (OptionElement* option : options())
        if (option->selected) return option;
    return nullptr;
}

std::u32string SelectElement::value() const {
    OptionElement* option = selected_option();
    return option ? option->value() : U"";
}

void SelectElement::update_selectedness() {
    if (multiple()) return;
    std::vector<OptionElement*> all = options();
    OptionElement* last = nullptr;
    for (OptionElement* option : all)
        if (option->selected) last = option;
    if (last) {
        for (OptionElement* option : all) option->selected = option == last;
        return;
    }
    // None selected, and a display size of 1: the first enabled one.
    if (display_size(*this) > 1) return;
    for (OptionElement* option : all) {
        if (!option->disabled()) {
            option->selected = true;
            return;
        }
    }
}

OptionElement* SelectElement::placeholder_option() const {
    if (!has_attribute(U"required") || multiple() || display_size(*this) != 1) return nullptr;
    std::vector<OptionElement*> all = options();
    if (all.empty() || all[0]->parent() != this || !all[0]->value().empty()) return nullptr;
    return all[0];
}

void SelectElement::select_by_user(OptionElement* option) {
    for (OptionElement* other : options()) {
        if (other != option && !multiple()) other->selected = false;
    }
    option->selected = true;
    option->dirty = true;
    update_label();
}

void SelectElement::update_label() {
    if (!label_) return;
    OptionElement* option = selected_option();
    label_->set_data(option ? option->label() : U"");
}

void SelectElement::build_shadow_tree() {
    dom::Element* inner = new_div(document(), U"-internal-menu-list-inner");
    label_ = document().create<dom::Text>(U"");
    inner->append_child(label_);
    attach_shadow()->append_child(inner);
}

// The selectedness setting algorithm runs when options come and go.
void SelectElement::children_changed() {
    for (OptionElement* o : options())
        if (!o->dirty && o->has_attribute(U"selected") && !o->selected && !multiple()) {
            for (OptionElement* other : options()) other->selected = false;
            o->selected = true;
        }
    update_selectedness();
    update_label();
}

void SelectElement::reset() {
    Control::reset();
    for (OptionElement* option : options()) {
        option->selected = option->has_attribute(U"selected");
        option->dirty = false;
    }
    update_selectedness();
    update_label();
}

ButtonElement::Type ButtonElement::type() const {
    std::u32string t = lowered(attribute(U"type").value_or(U""));
    if (t == U"reset") return Type::Reset;
    if (t == U"button") return Type::Button;
    return Type::Submit;
}

// ---- Questions about any element ----

bool can_be_disabled(const dom::Element& e) {
    if (e.ns() != dom::Namespace::Html) return false;
    const auto& n = e.local_name();
    return n == U"button" || n == U"input" || n == U"select" || n == U"textarea" || n == U"optgroup" ||
           n == U"option" || n == U"fieldset";
}

bool is_disabled(const dom::Element& e) {
    if (auto* option = dynamic_cast<const OptionElement*>(&e)) return option->disabled();
    if (!can_be_disabled(e)) return false;
    if (e.has_attribute(U"disabled")) return true;
    if (e.is_html(U"optgroup")) return false;
    const dom::Node* child = &e;
    for (const dom::Node* n = e.parent(); n; child = n, n = n->parent()) {
        const dom::Element* a = n->as_element();
        if (!a || !a->is_html(U"fieldset") || !a->has_attribute(U"disabled")) continue;
        // Not if it's in the fieldset's first legend.
        const dom::Element* first_legend = nullptr;
        for (const dom::Node* c : a->children())
            if (const dom::Element* ce = c->as_element(); ce && ce->is_html(U"legend")) {
                first_legend = ce;
                break;
            }
        if (first_legend && first_legend == child) continue;
        return true;
    }
    return false;
}

bool is_checked(const dom::Element& e) {
    if (auto* input = dynamic_cast<const InputElement*>(&e))
        return (input->type() == InputType::Checkbox || input->type() == InputType::Radio) && input->checked();
    if (auto* option = dynamic_cast<const OptionElement*>(&e)) return option->selected;
    return false;
}

bool placeholder_shown(const dom::Element& e) {
    auto* control = dynamic_cast<const TextControl*>(&e);
    if (auto* input = dynamic_cast<const InputElement*>(&e); input && !input->is_text_field()) return false;
    return control && control->placeholder_shown();
}

bool can_be_required(const dom::Element& e) {
    if (auto* input = dynamic_cast<const InputElement*>(&e))
        return input->is_text_field() || input->type() == InputType::Checkbox || input->type() == InputType::Radio;
    return dynamic_cast<const TextAreaElement*>(&e) || dynamic_cast<const SelectElement*>(&e);
}

bool is_required(const dom::Element& e) { return can_be_required(e) && e.has_attribute(U"required"); }

bool is_read_write(const dom::Element& e) {
    auto* control = dynamic_cast<const TextControl*>(&e);
    if (!control) return false;
    if (auto* input = dynamic_cast<const InputElement*>(&e); input && !input->is_text_field()) return false;
    return !control->read_only() && !is_disabled(e);
}

bool validity_applies(const dom::Element& e) {
    if (dynamic_cast<const FormElement*>(&e) || e.is_html(U"fieldset")) return true;
    auto* control = dynamic_cast<const Control*>(&e);
    return control && is_candidate(*control);
}

bool is_valid(const dom::Element& e) {
    if (auto* control = dynamic_cast<const Control*>(&e)) return !is_candidate(*control) || validity(*control).valid();
    if (auto* form = dynamic_cast<const FormElement*>(&e)) {
        for (Control* control : listed_elements(*form))
            if (is_candidate(*control) && !validity(*control).valid()) return false;
        return true;
    }
    if (e.is_html(U"fieldset")) {
        bool valid = true;
        each_element(e, [&](dom::Element& d) {
            if (auto* control = dynamic_cast<Control*>(&d); control && is_candidate(*control) && !validity(*control).valid())
                valid = false;
        });
        return valid;
    }
    return true;
}

bool user_validity(const dom::Element& e) {
    auto* control = dynamic_cast<const Control*>(&e);
    return control && control->user_validity && is_candidate(*control);
}

bool is_submit_button(const dom::Element& e) {
    if (auto* button = dynamic_cast<const ButtonElement*>(&e)) return button->type() == ButtonElement::Type::Submit;
    auto* input = dynamic_cast<const InputElement*>(&e);
    return input && input->type() == InputType::Submit;
}

std::vector<Control*> listed_elements(const FormElement& form) {
    std::vector<Control*> out;
    each_element(root_of(form), [&](dom::Element& e) {
        if (auto* control = dynamic_cast<Control*>(&e); control && control->form_owner() == &form)
            out.push_back(control);
    });
    return out;
}

dom::Element* labeled_control(const dom::Element& label) {
    if (auto id = label.attribute(U"for")) {
        dom::Element* e = element_by_id(root_of(label), *id);
        return e && is_labelable(*e) ? e : nullptr;
    }
    dom::Element* found = nullptr;
    each_element(label, [&](dom::Element& e) {
        if (!found && is_labelable(e)) found = &e;
    });
    return found;
}

std::optional<double> parse_number(const std::u32string& s) {
    size_t i = 0;
    auto digits = [&] {
        size_t start = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++;
        return i > start;
    };
    if (i < s.size() && s[i] == '-') i++;
    bool whole = digits();
    bool fraction = false;
    if (i < s.size() && s[i] == '.') {
        i++;
        fraction = digits();
        if (!fraction) return std::nullopt;
    }
    if (!whole && !fraction) return std::nullopt;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) i++;
        if (!digits()) return std::nullopt;
    }
    if (i != s.size()) return std::nullopt;
    std::string ascii(s.begin(), s.end());
    double v = std::strtod(ascii.c_str(), nullptr);
    if (!std::isfinite(v)) return std::nullopt;
    return v;
}

}  // namespace forms
