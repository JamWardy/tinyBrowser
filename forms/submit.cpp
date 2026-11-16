#include "forms/submit.h"

#include <random>

#include "forms/validation.h"
#include "util/utf8.h"

namespace forms {

namespace {

std::u32string lowered(std::u32string s) {
    for (char32_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

// CR not before LF, and LF not after CR, become CRLF (4.10.22.6).
std::u32string crlf(const std::u32string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\r') {
            out += U"\r\n";
            if (i + 1 < s.size() && s[i + 1] == '\n') i++;
        } else if (s[i] == '\n') {
            out += U"\r\n";
        } else {
            out += s[i];
        }
    }
    return out;
}

// An attribute of the submitter's that overrides the form's (formaction
// and the like), else the form's.
std::optional<std::u32string> submitter_or_form(const FormElement& form, const dom::Element* submitter,
                                                std::u32string_view own, std::u32string_view form_attribute) {
    if (submitter && submitter != &form && is_submit_button(*submitter))
        if (auto v = submitter->attribute(own)) return v;
    return form.attribute(form_attribute);
}

enum class Method { Get, Post, Dialog };
enum class Enctype { UrlEncoded, Multipart, TextPlain };

Method method_of(const std::optional<std::u32string>& v) {
    std::u32string m = lowered(v.value_or(U""));
    if (m == U"post") return Method::Post;
    if (m == U"dialog") return Method::Dialog;
    return Method::Get;
}

Enctype enctype_of(const std::optional<std::u32string>& v) {
    std::u32string e = lowered(v.value_or(U""));
    if (e == U"multipart/form-data") return Enctype::Multipart;
    if (e == U"text/plain") return Enctype::TextPlain;
    return Enctype::UrlEncoded;
}

std::string multipart_name(const std::u32string& name) {
    std::string out;
    for (char c : util::utf8_encode(name)) {
        if (c == '\n') out += "%0A";
        else if (c == '\r') out += "%0D";
        else if (c == '"') out += "%22";
        else out += c;
    }
    return out;
}

std::string random_boundary() {
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    std::random_device device;
    std::string out = "----TinybrowserFormBoundary";
    for (int i = 0; i < 16; i++) out += chars[device() % (sizeof chars - 1)];
    return out;
}

}  // namespace

std::string urlencode(const std::vector<Entry>& entries) {
    auto encode = [](const std::u32string& s) {
        std::string out;
        for (unsigned char byte : util::utf8_encode(s)) {
            bool keep = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
                        byte == '*' || byte == '-' || byte == '.' || byte == '_';
            if (keep) {
                out += static_cast<char>(byte);
            } else if (byte == ' ') {
                out += '+';
            } else {
                static const char hex[] = "0123456789ABCDEF";
                out += '%';
                out += hex[byte >> 4];
                out += hex[byte & 15];
            }
        }
        return out;
    };
    std::string out;
    for (const Entry& e : entries) {
        if (!out.empty()) out += '&';
        out += encode(e.name) + "=" + encode(e.value);
    }
    return out;
}

std::vector<Entry> entry_list(const FormElement& form, const dom::Element* submitter) {
    std::vector<Entry> entries;
    for (Control* field : listed_elements(form)) {
        bool in_datalist = false;
        for (const dom::Node* n = field->parent(); n; n = n->parent())
            if (const dom::Element* e = n->as_element(); e && e->is_html(U"datalist")) in_datalist = true;
        if (in_datalist || is_disabled(*field)) continue;
        auto* input = dynamic_cast<InputElement*>(field);
        bool is_button = dynamic_cast<ButtonElement*>(field) || (input && input->is_button());
        if (is_button && field != submitter) continue;
        if (input && (input->type() == InputType::Checkbox || input->type() == InputType::Radio) && !input->checked())
            continue;
        auto name = field->attribute(U"name");
        if (!name || name->empty()) continue;

        if (auto* select = dynamic_cast<SelectElement*>(field)) {
            for (OptionElement* option : select->options())
                if (option->selected && !option->disabled()) entries.push_back({*name, option->value()});
        } else if (input) {
            if (input->type() == InputType::Hidden && lowered(*name) == U"_charset_")
                entries.push_back({*name, U"UTF-8"});
            else
                entries.push_back({*name, input->value()});
        } else if (auto* textarea = dynamic_cast<TextAreaElement*>(field)) {
            entries.push_back({*name, textarea->value()});
        } else {
            entries.push_back({*name, field->attribute(U"value").value_or(U"")});
        }
        // dirname: the direction, always left to right here.
        if (auto dirname = field->attribute(U"dirname"); dirname && !dirname->empty() &&
                                                         (dynamic_cast<TextAreaElement*>(field) ||
                                                          (input && (input->type() == InputType::Text ||
                                                                     input->type() == InputType::Search))))
            entries.push_back({*dirname, U"ltr"});
    }
    return entries;
}

std::optional<net::Request> submission_request(const FormElement& form, const dom::Element* submitter) {
    std::vector<Entry> entries = entry_list(form, submitter);
    for (Entry& e : entries) {
        e.name = crlf(e.name);
        e.value = crlf(e.value);
    }

    Method method = method_of(submitter_or_form(form, submitter, U"formmethod", U"method"));
    if (method == Method::Dialog) return std::nullopt;  // no dialogs to close
    std::u32string action = submitter_or_form(form, submitter, U"formaction", U"action").value_or(U"");
    const net::Url& document_url = form.document().url();
    auto url = action.empty() ? std::optional<net::Url>(document_url) : net::parse_url(action, &document_url);
    if (!url) return std::nullopt;
    Enctype enctype = enctype_of(submitter_or_form(form, submitter, U"formenctype", U"enctype"));

    net::Request request;
    request.url = *url;
    if (method == Method::Get) {
        // Mutate action URL: the entries replace the query.
        request.url.query = urlencode(entries);
        return request;
    }
    request.method = "POST";
    request.headers.push_back({"Origin", net::serialise_origin(document_url)});
    std::string body, type;
    switch (enctype) {
    case Enctype::UrlEncoded:
        body = urlencode(entries);
        type = "application/x-www-form-urlencoded";
        break;
    case Enctype::Multipart: {
        std::string boundary = random_boundary();
        for (const Entry& e : entries)
            body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + multipart_name(e.name) +
                    "\"\r\n\r\n" + util::utf8_encode(e.value) + "\r\n";
        body += "--" + boundary + "--\r\n";
        type = "multipart/form-data; boundary=" + boundary;
        break;
    }
    case Enctype::TextPlain:
        for (const Entry& e : entries) body += util::utf8_encode(e.name + U"=" + e.value + U"\r\n");
        type = "text/plain";
        break;
    }
    request.headers.push_back({"Content-Type", type});
    request.body = std::move(body);
    return request;
}

Control* first_invalid(const FormElement& form) {
    Control* first = nullptr;
    for (Control* control : listed_elements(form)) {
        control->user_validity = true;
        if (!first && is_candidate(*control) && !validity(*control).valid()) first = control;
    }
    return first;
}

void reset_form(const FormElement& form) {
    for (Control* control : listed_elements(form)) control->reset();
}

}  // namespace forms
