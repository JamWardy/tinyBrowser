// The HTML Standard's elements for scripts: HTMLElement, links, labels,
// scripts, and the form controls' members.

#include <cmath>

#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "forms/submit.h"
#include "forms/validation.h"

namespace bindings {

namespace {

using dom::Node;

void each_descendant(Node& root, const std::function<void(Node&)>& visit) {
    for (Node* c : root.children()) {
        visit(*c);
        each_descendant(*c, visit);
    }
}

std::u16string text_of(const Node& n) {
    std::u16string out;
    for (const Node* c : n.children()) {
        if (c->type() == Node::Type::Text) out += from_dom(static_cast<const dom::Text*>(c)->data);
        else if (c->type() == Node::Type::Element) out += text_of(*c);
    }
    return out;
}

void set_text(Node& n, const std::u16string& text) {
    std::vector<Node*> old(n.children().begin(), n.children().end());
    for (Node* c : old) n.remove_child(c);
    if (!text.empty()) n.append_child(n.document().create<dom::Text>(to_dom(text)));
}

BrowserHooks& hooks() { return current_script_host()->hooks; }

int32_t non_negative_attribute(dom::Element& e, const char32_t* name, int32_t fallback) {
    auto v = e.attribute(name);
    if (!v) return fallback;
    double d = js::to_number(js::Value(js::make_string(from_dom(*v))));
    if (std::isnan(d) || d < 0) return fallback;
    return static_cast<int32_t>(d);
}

ValidityState* validity_of(forms::Control& c) {
    return cached<ValidityState>(&c, 10, [&] {
        auto* v = new ValidityState;
        v->control = &c;
        return v;
    });
}

// checkValidity (4.10.21.3): an invalid event when it fails.
bool check_validity(forms::Control& c) {
    if (!forms::is_candidate(c) || forms::validity(c).valid()) return true;
    fire(u"invalid", c, false, true);
    return false;
}

bool report_validity(forms::Control& c) {
    if (!forms::is_candidate(c) || forms::validity(c).valid()) return true;
    if (fire(u"invalid", c, false, true)) hooks().report_validity(c);
    return false;
}

NodeList* labels_of(dom::Element& control) {
    Node* doc = &control.document();
    dom::Element* target = &control;
    auto* l = new NodeList;
    l->nodes = [doc, target] {
        std::vector<Node*> out;
        each_descendant(*doc, [&](Node& n) {
            if (dom::Element* e = n.as_element(); e && e->is_html(U"label") && forms::labeled_control(*e) == target) out.push_back(e);
        });
        return out;
    };
    return l;
}

std::u16string lowered(std::u16string s) {
    for (char16_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

std::optional<net::Url> href_url(dom::Element& e) {
    auto href = e.attribute(U"href");
    if (!href) return std::nullopt;
    return net::parse_url(*href, &e.document().url());
}

std::u16string number_text(double d) { return js::number_to_string(d); }

}  // namespace

// ---- HTMLElement ----

bool HTMLElement_get_hidden(dom::Element& self) { return self.has_attribute(U"hidden"); }
void HTMLElement_set_hidden(dom::Element& self, bool value) {
    if (value) self.set_attribute(U"hidden", U"");
    else self.remove_attribute(U"hidden");
}
void HTMLElement_click(dom::Element& self) {
    if (forms::can_be_disabled(self) && forms::is_disabled(self)) return;
    hooks().click(self);
}
int32_t HTMLElement_get_tabIndex(dom::Element& self) {
    if (auto v = self.attribute(U"tabindex")) {
        double d = js::to_number(js::Value(js::make_string(from_dom(*v))));
        if (!std::isnan(d)) return static_cast<int32_t>(d);
    }
    bool focusable = dynamic_cast<forms::Control*>(&self) || ((self.is_html(U"a") || self.is_html(U"area")) && self.has_attribute(U"href"));
    return focusable ? 0 : -1;
}
void HTMLElement_set_tabIndex(dom::Element& self, int32_t value) { self.set_attribute(U"tabindex", to_dom(number_text(value))); }
void HTMLElement_focus(dom::Element& self, js::Value) { hooks().focus(&self); }
void HTMLElement_blur(dom::Element& self) {
    if (self.document().focused() == &self) hooks().focus(nullptr);
}
std::u16string HTMLElement_get_innerText(dom::Element& self) { return text_of(self); }
void HTMLElement_set_innerText(dom::Element& self, std::u16string value) { set_text(self, value); }
DOMStringMap* HTMLElement_get_dataset(dom::Element& self) {
    return cached<DOMStringMap>(&self, 11, [&] {
        auto* m = new DOMStringMap;
        m->element = &self;
        return m;
    });
}

// The dataset (3.2.6.6): data-foo-bar as fooBar.
std::vector<std::u16string> DOMStringMap_supported_names(DOMStringMap& self) {
    std::vector<std::u16string> out;
    for (const auto& a : self.element->attributes()) {
        std::u16string n = from_dom(a.local_name);
        if (!n.starts_with(u"data-")) continue;
        std::u16string name;
        for (size_t i = 5; i < n.size(); i++) {
            if (n[i] == '-' && i + 1 < n.size() && n[i + 1] >= 'a' && n[i + 1] <= 'z') name += n[++i] - 0x20;
            else name += n[i];
        }
        out.push_back(name);
    }
    return out;
}
namespace {
std::u32string data_attribute(const std::u16string& name) {
    std::u16string out = u"data-";
    for (size_t i = 0; i < name.size(); i++) {
        if (name[i] == '-' && i + 1 < name.size() && name[i + 1] >= 'a' && name[i + 1] <= 'z')
            throw_dom_exception(u"SyntaxError", u"'" + name + u"' is not a valid property name.");
        if (name[i] >= 'A' && name[i] <= 'Z') out += u"-" + std::u16string(1, name[i] + 0x20);
        else out += name[i];
    }
    return to_dom(out);
}
}  // namespace
std::optional<std::u16string> DOMStringMap_named_get(DOMStringMap& self, const std::u16string& name) {
    for (const auto& n : DOMStringMap_supported_names(self))
        if (n == name) return from_dom(*self.element->attribute(data_attribute(name)));
    return std::nullopt;
}
void DOMStringMap_named_set(DOMStringMap& self, const std::u16string& name, std::u16string value) {
    self.element->set_attribute(data_attribute(name), to_dom(value));
}
void DOMStringMap_named_delete(DOMStringMap& self, const std::u16string& name) {
    self.element->remove_attribute(data_attribute(name));
}

// ---- Links, labels, scripts, templates ----

std::u16string HTMLAnchorElement_get_text(dom::Element& self) { return text_of(self); }
void HTMLAnchorElement_set_text(dom::Element& self, std::u16string value) { set_text(self, value); }
std::u16string HTMLAnchorElement_get_href(dom::Element& self) {
    auto url = href_url(self);
    if (url) return js::to_u16(url->serialise());
    return from_dom(self.attribute(U"href").value_or(U""));
}
void HTMLAnchorElement_set_href(dom::Element& self, std::u16string value) { self.set_attribute(U"href", to_dom(value)); }
std::u16string HTMLAnchorElement_get_origin(dom::Element& self) {
    auto url = href_url(self);
    return url ? js::to_u16(net::serialise_origin(*url)) : u"";
}
std::u16string HTMLAnchorElement_get_protocol(dom::Element& self) {
    auto url = href_url(self);
    return url ? js::to_u16(url->scheme + ":") : u":";
}
std::u16string HTMLAnchorElement_get_host(dom::Element& self) {
    auto url = href_url(self);
    if (!url || !url->host) return u"";
    return js::to_u16(net::serialise_host(*url->host) + (url->port ? ":" + std::to_string(*url->port) : ""));
}
std::u16string HTMLAnchorElement_get_hostname(dom::Element& self) {
    auto url = href_url(self);
    return url && url->host ? js::to_u16(net::serialise_host(*url->host)) : u"";
}
std::u16string HTMLAnchorElement_get_port(dom::Element& self) {
    auto url = href_url(self);
    return url && url->port ? js::to_u16(std::to_string(*url->port)) : u"";
}
std::u16string HTMLAnchorElement_get_pathname(dom::Element& self) {
    auto url = href_url(self);
    return url ? js::to_u16(url->serialise_path()) : u"";
}
std::u16string HTMLAnchorElement_get_search(dom::Element& self) {
    auto url = href_url(self);
    return url && url->query && !url->query->empty() ? js::to_u16("?" + *url->query) : u"";
}
std::u16string HTMLAnchorElement_get_hash(dom::Element& self) {
    auto url = href_url(self);
    return url && url->fragment && !url->fragment->empty() ? js::to_u16("#" + *url->fragment) : u"";
}
forms::FormElement* HTMLLabelElement_get_form(dom::Element& self) {
    auto* c = dynamic_cast<forms::Control*>(forms::labeled_control(self));
    return c ? c->form_owner() : nullptr;
}
dom::Element* HTMLLabelElement_get_control(dom::Element& self) { return forms::labeled_control(self); }
std::u16string HTMLScriptElement_get_text(dom::Element& self) { return text_of(self); }
void HTMLScriptElement_set_text(dom::Element& self, std::u16string value) { set_text(self, value); }
dom::DocumentFragment* HTMLTemplateElement_get_content(dom::Element& self) { return self.template_contents(); }
forms::FormElement* HTMLFieldSetElement_get_form(dom::Element& self) {
    for (Node* n = self.parent(); n; n = n->parent())
        if (auto* f = dynamic_cast<forms::FormElement*>(n)) return f;
    return nullptr;
}

// ---- HTMLFormElement ----

std::u16string HTMLFormElement_get_action(forms::FormElement& self) {
    auto v = self.attribute(U"action");
    if (!v || v->empty()) return js::to_u16(self.document().url().serialise());
    auto url = net::parse_url(*v, &self.document().url());
    return url ? js::to_u16(url->serialise()) : from_dom(*v);
}
void HTMLFormElement_set_action(forms::FormElement& self, std::u16string value) { self.set_attribute(U"action", to_dom(value)); }
namespace {
std::u16string enumerated(dom::Element& e, const char32_t* name, std::initializer_list<const char16_t*> values, const char16_t* fallback) {
    std::u16string v = lowered(from_dom(e.attribute(name).value_or(U"")));
    for (const char16_t* allowed : values)
        if (v == allowed) return v;
    return fallback;
}
}  // namespace
std::u16string HTMLFormElement_get_enctype(forms::FormElement& self) {
    return enumerated(self, U"enctype", {u"application/x-www-form-urlencoded", u"multipart/form-data", u"text/plain"}, u"application/x-www-form-urlencoded");
}
void HTMLFormElement_set_enctype(forms::FormElement& self, std::u16string value) { self.set_attribute(U"enctype", to_dom(value)); }
std::u16string HTMLFormElement_get_encoding(forms::FormElement& self) { return HTMLFormElement_get_enctype(self); }
void HTMLFormElement_set_encoding(forms::FormElement& self, std::u16string value) { HTMLFormElement_set_enctype(self, value); }
std::u16string HTMLFormElement_get_method(forms::FormElement& self) {
    return enumerated(self, U"method", {u"get", u"post", u"dialog"}, u"get");
}
void HTMLFormElement_set_method(forms::FormElement& self, std::u16string value) { self.set_attribute(U"method", to_dom(value)); }
namespace {
// The form's listed elements, less image buttons (4.10.18.3).
std::vector<dom::Element*> form_elements(forms::FormElement& form) {
    std::vector<dom::Element*> out;
    for (forms::Control* c : forms::listed_elements(form)) out.push_back(c);
    return out;
}
}  // namespace
HTMLCollection* HTMLFormElement_get_elements(forms::FormElement& self) {
    return cached<HTMLCollection>(&self, 12, [&] {
        auto* c = new HTMLCollection;
        forms::FormElement* form = &self;
        c->elements = [form] { return form_elements(*form); };
        return c;
    });
}
uint32_t HTMLFormElement_get_length(forms::FormElement& self) { return static_cast<uint32_t>(form_elements(self).size()); }
dom::Element* HTMLFormElement_indexed_get(forms::FormElement& self, uint32_t index) {
    auto e = form_elements(self);
    return index < e.size() ? e[index] : nullptr;
}
std::vector<std::u16string> HTMLFormElement_supported_names(forms::FormElement& self) {
    std::vector<std::u16string> out;
    for (dom::Element* e : form_elements(self))
        for (auto attr : {U"id", U"name"})
            if (auto v = e->attribute(attr); v && !v->empty() && std::find(out.begin(), out.end(), from_dom(*v)) == out.end())
                out.push_back(from_dom(*v));
    return out;
}
namespace {
// A form's or its elements collection's named item: the one element with
// that id or name, or a live RadioNodeList of them if there are more.
js::Value named_item(std::function<std::vector<dom::Element*>()> elements, const std::u16string& name) {
    std::u32string n = to_dom(name);
    auto matching = [elements, n] {
        std::vector<Node*> out;
        for (dom::Element* e : elements())
            if (e->attribute(U"id") == n || e->attribute(U"name") == n) out.push_back(e);
        return out;
    };
    std::vector<Node*> found = n.empty() ? std::vector<Node*>{} : matching();
    if (found.empty()) return js::Value();
    if (found.size() == 1) return wrap_node(found[0]);
    auto* list = new NodeList;
    list->nodes = matching;
    return wrap(list, &kInfo_RadioNodeList);
}

forms::InputElement* as_radio(Node* n) {
    auto* input = dynamic_cast<forms::InputElement*>(n);
    return input && input->type() == forms::InputType::Radio ? input : nullptr;
}
}  // namespace

js::Value HTMLFormElement_named_get(forms::FormElement& self, const std::u16string& name) {
    return named_item([form = &self] { return form_elements(*form); }, name);
}
js::Value HTMLFormControlsCollection_namedItem(HTMLCollection& self, std::u16string name) {
    return named_item(self.elements, name);
}
std::vector<std::u16string> HTMLFormControlsCollection_supported_names(HTMLCollection& self) {
    return HTMLCollection_supported_names(self);
}

// RadioNodeList (4.10.3): the checked radio's value, and checking the
// radio with a value.
std::u16string RadioNodeList_get_value(NodeList& self) {
    for (Node* n : self.nodes())
        if (forms::InputElement* radio = as_radio(n); radio && radio->checked())
            return from_dom(radio->attribute(U"value").value_or(U"on"));
    return u"";
}
void RadioNodeList_set_value(NodeList& self, std::u16string value) {
    for (Node* n : self.nodes())
        if (forms::InputElement* radio = as_radio(n); radio && from_dom(radio->attribute(U"value").value_or(U"on")) == value) {
            radio->set_checked(true);
            return;
        }
}
void HTMLFormElement_submit(forms::FormElement& self) { hooks().submit_form(self, nullptr, true); }
void HTMLFormElement_requestSubmit(forms::FormElement& self, dom::Element* submitter) {
    if (submitter) {
        if (!forms::is_submit_button(*submitter))
            js::throw_type_error("Failed to execute 'requestSubmit' on 'HTMLFormElement': The specified element is not a submit button.");
        auto* c = dynamic_cast<forms::Control*>(submitter);
        if (!c || c->form_owner() != &self)
            throw_dom_exception(u"NotFoundError", u"Failed to execute 'requestSubmit' on 'HTMLFormElement': The specified element is not owned by this form element.");
    }
    hooks().submit_form(self, submitter, false);
}
void HTMLFormElement_reset(forms::FormElement& self) { hooks().reset_form(self); }
bool HTMLFormElement_checkValidity(forms::FormElement& self) {
    bool valid = true;
    for (forms::Control* c : forms::listed_elements(self))
        if (!check_validity(*c)) valid = false;
    return valid;
}
bool HTMLFormElement_reportValidity(forms::FormElement& self) {
    bool valid = true;
    forms::Control* first = nullptr;
    for (forms::Control* c : forms::listed_elements(self))
        if (forms::is_candidate(*c) && !forms::validity(*c).valid()) {
            valid = false;
            if (fire(u"invalid", *c, false, true) && !first) first = c;
        }
    if (first) hooks().report_validity(*first);
    return valid;
}

// ---- HTMLInputElement ----

namespace {
const char16_t* type_name(forms::InputType t) {
    using T = forms::InputType;
    switch (t) {
    case T::Text: return u"text";
    case T::Search: return u"search";
    case T::Tel: return u"tel";
    case T::Url: return u"url";
    case T::Email: return u"email";
    case T::Password: return u"password";
    case T::Number: return u"number";
    case T::Checkbox: return u"checkbox";
    case T::Radio: return u"radio";
    case T::Hidden: return u"hidden";
    case T::Submit: return u"submit";
    case T::Reset: return u"reset";
    case T::Button: return u"button";
    case T::File: return u"file";
    }
    return u"text";
}
}  // namespace
bool HTMLInputElement_get_checked(forms::InputElement& self) { return self.checked(); }
void HTMLInputElement_set_checked(forms::InputElement& self, bool value) {
    if (value && self.type() == forms::InputType::Radio) self.set_checked(true);
    else self.set_checked(value);
    hooks().rendering_needed();
}
forms::FormElement* HTMLInputElement_get_form(forms::InputElement& self) { return self.form_owner(); }
bool HTMLInputElement_get_indeterminate(forms::InputElement&) { return false; }
void HTMLInputElement_set_indeterminate(forms::InputElement&, bool) {}
int32_t HTMLInputElement_get_maxLength(forms::InputElement& self) { return non_negative_attribute(self, U"maxlength", -1); }
void HTMLInputElement_set_maxLength(forms::InputElement& self, int32_t value) {
    if (value < 0) throw_dom_exception(u"IndexSizeError", u"The value provided (" + number_text(value) + u") is negative.");
    self.set_attribute(U"maxlength", to_dom(number_text(value)));
}
int32_t HTMLInputElement_get_minLength(forms::InputElement& self) { return non_negative_attribute(self, U"minlength", -1); }
void HTMLInputElement_set_minLength(forms::InputElement& self, int32_t value) {
    if (value < 0) throw_dom_exception(u"IndexSizeError", u"The value provided (" + number_text(value) + u") is negative.");
    self.set_attribute(U"minlength", to_dom(number_text(value)));
}
uint32_t HTMLInputElement_get_size(forms::InputElement& self) {
    int32_t n = non_negative_attribute(self, U"size", 20);
    return n > 0 ? n : 20;
}
void HTMLInputElement_set_size(forms::InputElement& self, uint32_t value) {
    if (value == 0) throw_dom_exception(u"IndexSizeError", u"The value provided is 0, which is an invalid size.");
    self.set_attribute(U"size", to_dom(number_text(value)));
}
std::u16string HTMLInputElement_get_type(forms::InputElement& self) { return type_name(self.type()); }
void HTMLInputElement_set_type(forms::InputElement& self, std::u16string value) { self.set_attribute(U"type", to_dom(value)); }
std::u16string HTMLInputElement_get_value(forms::InputElement& self) { return from_dom(self.value()); }
void HTMLInputElement_set_value(forms::InputElement& self, std::u16string value) {
    // A file input's: only emptying it is allowed (HTML 4.10.5.4,
    // filename mode).
    if (self.type() == forms::InputType::File) {
        if (!value.empty()) throw_dom_exception(u"InvalidStateError", u"A file input can only be emptied.");
        self.set_file_names({});
        hooks().rendering_needed();
        return;
    }
    self.set_value(value);
    hooks().rendering_needed();
}
double HTMLInputElement_get_valueAsNumber(forms::InputElement& self) {
    if (self.type() != forms::InputType::Number) return NAN;
    return forms::parse_number(self.value()).value_or(NAN);
}
void HTMLInputElement_set_valueAsNumber(forms::InputElement& self, double value) {
    if (self.type() != forms::InputType::Number) throw_dom_exception(u"InvalidStateError", u"This input element does not support Number values.");
    self.set_value(std::isfinite(value) ? number_text(value) : u"");
}
namespace {
void step(forms::InputElement& self, int32_t n) {
    if (self.type() != forms::InputType::Number) throw_dom_exception(u"InvalidStateError", u"This form element is not steppable.");
    double by = 1;
    if (auto s = self.attribute(U"step"))
        if (auto p = forms::parse_number(*s); p && *p > 0) by = *p;
    double v = forms::parse_number(self.value()).value_or(0) + n * by;
    if (auto m = self.attribute(U"min"))
        if (auto p = forms::parse_number(*m); p && v < *p) v = *p;
    if (auto m = self.attribute(U"max"))
        if (auto p = forms::parse_number(*m); p && v > *p) v = *p;
    self.set_value(number_text(v));
}
}  // namespace
void HTMLInputElement_stepUp(forms::InputElement& self, int32_t n) { step(self, n); }
void HTMLInputElement_stepDown(forms::InputElement& self, int32_t n) { step(self, -n); }
bool HTMLInputElement_get_willValidate(forms::InputElement& self) { return forms::is_candidate(self); }
ValidityState* HTMLInputElement_get_validity(forms::InputElement& self) { return validity_of(self); }
std::u16string HTMLInputElement_get_validationMessage(forms::InputElement& self) {
    return forms::is_candidate(self) ? from_dom(forms::validation_message(self)) : u"";
}
bool HTMLInputElement_checkValidity(forms::InputElement& self) { return check_validity(self); }
bool HTMLInputElement_reportValidity(forms::InputElement& self) { return report_validity(self); }
void HTMLInputElement_setCustomValidity(forms::InputElement& self, std::u16string error) { self.custom_validity = to_dom(error); }
NodeList* HTMLInputElement_get_labels(forms::InputElement& self) { return labels_of(self); }
void HTMLInputElement_select(forms::InputElement& self) {
    self.selection = {0, self.text().size()};
    hooks().rendering_needed();
}
std::optional<uint32_t> HTMLInputElement_get_selectionStart(forms::InputElement& self) {
    if (!self.is_text_field()) return std::nullopt;
    return static_cast<uint32_t>(self.selection.start());
}
void HTMLInputElement_set_selectionStart(forms::InputElement& self, std::optional<uint32_t> value) {
    size_t end = std::max<size_t>(self.selection.end(), value.value_or(0));
    self.selection = {std::min<size_t>(value.value_or(0), self.text().size()), std::min(end, self.text().size())};
}
std::optional<uint32_t> HTMLInputElement_get_selectionEnd(forms::InputElement& self) {
    if (!self.is_text_field()) return std::nullopt;
    return static_cast<uint32_t>(self.selection.end());
}
void HTMLInputElement_set_selectionEnd(forms::InputElement& self, std::optional<uint32_t> value) {
    size_t end = std::min<size_t>(value.value_or(0), self.text().size());
    self.selection = {std::min(self.selection.start(), end), end};
}
std::optional<std::u16string> HTMLInputElement_get_selectionDirection(forms::InputElement& self) {
    if (!self.is_text_field()) return std::nullopt;
    return self.selection.focus < self.selection.anchor ? u"backward" : u"forward";
}
void HTMLInputElement_set_selectionDirection(forms::InputElement&, std::optional<std::u16string>) {}
void HTMLInputElement_setSelectionRange(forms::InputElement& self, uint32_t start, uint32_t end, std::optional<std::u16string> direction) {
    size_t len = self.text().size();
    size_t s = std::min<size_t>(start, len), e = std::min<size_t>(end, len);
    if (s > e) s = e;
    self.selection = direction == u"backward" ? forms::Selection{e, s} : forms::Selection{s, e};
    hooks().rendering_needed();
}

// ---- HTMLTextAreaElement ----

uint32_t HTMLTextAreaElement_get_cols(forms::TextAreaElement& self) {
    int32_t n = non_negative_attribute(self, U"cols", 20);
    return n > 0 ? n : 20;
}
void HTMLTextAreaElement_set_cols(forms::TextAreaElement& self, uint32_t value) { self.set_attribute(U"cols", to_dom(number_text(value ? value : 20))); }
forms::FormElement* HTMLTextAreaElement_get_form(forms::TextAreaElement& self) { return self.form_owner(); }
int32_t HTMLTextAreaElement_get_maxLength(forms::TextAreaElement& self) { return non_negative_attribute(self, U"maxlength", -1); }
void HTMLTextAreaElement_set_maxLength(forms::TextAreaElement& self, int32_t value) { self.set_attribute(U"maxlength", to_dom(number_text(value))); }
int32_t HTMLTextAreaElement_get_minLength(forms::TextAreaElement& self) { return non_negative_attribute(self, U"minlength", -1); }
void HTMLTextAreaElement_set_minLength(forms::TextAreaElement& self, int32_t value) { self.set_attribute(U"minlength", to_dom(number_text(value))); }
uint32_t HTMLTextAreaElement_get_rows(forms::TextAreaElement& self) {
    int32_t n = non_negative_attribute(self, U"rows", 2);
    return n > 0 ? n : 2;
}
void HTMLTextAreaElement_set_rows(forms::TextAreaElement& self, uint32_t value) { self.set_attribute(U"rows", to_dom(number_text(value ? value : 2))); }
std::u16string HTMLTextAreaElement_get_type(forms::TextAreaElement&) { return u"textarea"; }
std::u16string HTMLTextAreaElement_get_defaultValue(forms::TextAreaElement& self) { return text_of(self); }
void HTMLTextAreaElement_set_defaultValue(forms::TextAreaElement& self, std::u16string value) { set_text(self, value); }
std::u16string HTMLTextAreaElement_get_value(forms::TextAreaElement& self) { return from_dom(self.value()); }
void HTMLTextAreaElement_set_value(forms::TextAreaElement& self, std::u16string value) {
    self.set_value(to_dom(value));
    hooks().rendering_needed();
}
uint32_t HTMLTextAreaElement_get_textLength(forms::TextAreaElement& self) { return static_cast<uint32_t>(from_dom(self.value()).size()); }
bool HTMLTextAreaElement_get_willValidate(forms::TextAreaElement& self) { return forms::is_candidate(self); }
ValidityState* HTMLTextAreaElement_get_validity(forms::TextAreaElement& self) { return validity_of(self); }
std::u16string HTMLTextAreaElement_get_validationMessage(forms::TextAreaElement& self) {
    return forms::is_candidate(self) ? from_dom(forms::validation_message(self)) : u"";
}
bool HTMLTextAreaElement_checkValidity(forms::TextAreaElement& self) { return check_validity(self); }
bool HTMLTextAreaElement_reportValidity(forms::TextAreaElement& self) { return report_validity(self); }
void HTMLTextAreaElement_setCustomValidity(forms::TextAreaElement& self, std::u16string error) { self.custom_validity = to_dom(error); }
NodeList* HTMLTextAreaElement_get_labels(forms::TextAreaElement& self) { return labels_of(self); }
void HTMLTextAreaElement_select(forms::TextAreaElement& self) { self.selection = {0, self.text().size()}; }
uint32_t HTMLTextAreaElement_get_selectionStart(forms::TextAreaElement& self) { return static_cast<uint32_t>(self.selection.start()); }
void HTMLTextAreaElement_set_selectionStart(forms::TextAreaElement& self, uint32_t value) {
    size_t v = std::min<size_t>(value, self.text().size());
    self.selection = {v, std::max(v, self.selection.end())};
}
uint32_t HTMLTextAreaElement_get_selectionEnd(forms::TextAreaElement& self) { return static_cast<uint32_t>(self.selection.end()); }
void HTMLTextAreaElement_set_selectionEnd(forms::TextAreaElement& self, uint32_t value) {
    size_t v = std::min<size_t>(value, self.text().size());
    self.selection = {std::min(self.selection.start(), v), v};
}
std::u16string HTMLTextAreaElement_get_selectionDirection(forms::TextAreaElement& self) {
    return self.selection.focus < self.selection.anchor ? u"backward" : u"forward";
}
void HTMLTextAreaElement_set_selectionDirection(forms::TextAreaElement&, std::u16string) {}
void HTMLTextAreaElement_setSelectionRange(forms::TextAreaElement& self, uint32_t start, uint32_t end, std::optional<std::u16string> direction) {
    size_t len = self.text().size();
    size_t s = std::min<size_t>(start, len), e = std::min<size_t>(end, len);
    if (s > e) s = e;
    self.selection = direction == u"backward" ? forms::Selection{e, s} : forms::Selection{s, e};
}

// ---- HTMLButtonElement ----

forms::FormElement* HTMLButtonElement_get_form(forms::ButtonElement& self) { return self.form_owner(); }
std::u16string HTMLButtonElement_get_type(forms::ButtonElement& self) {
    switch (self.type()) {
    case forms::ButtonElement::Type::Reset: return u"reset";
    case forms::ButtonElement::Type::Button: return u"button";
    default: return u"submit";
    }
}
void HTMLButtonElement_set_type(forms::ButtonElement& self, std::u16string value) { self.set_attribute(U"type", to_dom(value)); }
bool HTMLButtonElement_get_willValidate(forms::ButtonElement& self) { return forms::is_candidate(self); }
ValidityState* HTMLButtonElement_get_validity(forms::ButtonElement& self) { return validity_of(self); }
std::u16string HTMLButtonElement_get_validationMessage(forms::ButtonElement& self) {
    return forms::is_candidate(self) ? from_dom(forms::validation_message(self)) : u"";
}
bool HTMLButtonElement_checkValidity(forms::ButtonElement& self) { return check_validity(self); }
bool HTMLButtonElement_reportValidity(forms::ButtonElement& self) { return report_validity(self); }
void HTMLButtonElement_setCustomValidity(forms::ButtonElement& self, std::u16string error) { self.custom_validity = to_dom(error); }
NodeList* HTMLButtonElement_get_labels(forms::ButtonElement& self) { return labels_of(self); }

// ---- HTMLSelectElement and HTMLOptionElement ----

forms::FormElement* HTMLSelectElement_get_form(forms::SelectElement& self) { return self.form_owner(); }
uint32_t HTMLSelectElement_get_size(forms::SelectElement& self) { return non_negative_attribute(self, U"size", 0); }
void HTMLSelectElement_set_size(forms::SelectElement& self, uint32_t value) { self.set_attribute(U"size", to_dom(number_text(value))); }
std::u16string HTMLSelectElement_get_type(forms::SelectElement& self) { return self.multiple() ? u"select-multiple" : u"select-one"; }
HTMLCollection* HTMLSelectElement_get_options(forms::SelectElement& self) {
    return cached<HTMLCollection>(&self, 13, [&] {
        auto* c = new HTMLCollection;
        forms::SelectElement* s = &self;
        c->select = s;
        c->elements = [s] {
            std::vector<dom::Element*> out;
            for (auto* o : s->options()) out.push_back(o);
            return out;
        };
        return c;
    });
}
uint32_t HTMLSelectElement_get_length(forms::SelectElement& self) { return static_cast<uint32_t>(self.options().size()); }
void HTMLSelectElement_set_length(forms::SelectElement& self, uint32_t value) {
    auto options = self.options();
    for (size_t i = value; i < options.size(); i++) options[i]->parent()->remove_child(options[i]);
    for (size_t i = options.size(); i < value; i++) {
        dom::Element* o = forms::create_element(self.document(), dom::Namespace::Html, U"option");
        self.append_child(o);
    }
}
forms::OptionElement* HTMLSelectElement_item(forms::SelectElement& self, uint32_t index) {
    auto o = self.options();
    return index < o.size() ? o[index] : nullptr;
}
void HTMLSelectElement_add(forms::SelectElement& self, dom::Element* element, js::Value before) {
    dom::Node* reference = nullptr;
    if (before.is_number()) {
        auto o = self.options();
        size_t i = static_cast<size_t>(js::to_int32(before));
        if (i < o.size()) reference = o[i];
    } else if (auto* n = dynamic_cast<dom::Node*>(unwrap(before, &kInfo_Node))) {
        reference = n;
    }
    if (element->parent()) element->parent()->remove_child(element);
    dom::Node* parent = reference ? reference->parent() : &self;
    parent->insert_before(element, reference);
}
void HTMLSelectElement_remove(forms::SelectElement& self, std::optional<int32_t> index) {
    if (!index) {
        if (self.parent()) self.parent()->remove_child(&self);
        return;
    }
    auto o = self.options();
    if (*index >= 0 && static_cast<size_t>(*index) < o.size()) o[*index]->parent()->remove_child(o[*index]);
}
HTMLCollection* HTMLSelectElement_get_selectedOptions(forms::SelectElement& self) {
    return cached<HTMLCollection>(&self, 14, [&] {
        auto* c = new HTMLCollection;
        forms::SelectElement* s = &self;
        c->elements = [s] {
            std::vector<dom::Element*> out;
            for (auto* o : s->options())
                if (o->selected) out.push_back(o);
            return out;
        };
        return c;
    });
}
int32_t HTMLSelectElement_get_selectedIndex(forms::SelectElement& self) {
    auto o = self.options();
    for (size_t i = 0; i < o.size(); i++)
        if (o[i]->selected) return static_cast<int32_t>(i);
    return -1;
}
void HTMLSelectElement_set_selectedIndex(forms::SelectElement& self, int32_t value) {
    auto o = self.options();
    for (size_t i = 0; i < o.size(); i++) {
        o[i]->selected = static_cast<int32_t>(i) == value;
        o[i]->dirty = true;
    }
    self.update_label();
    hooks().rendering_needed();
}
std::u16string HTMLSelectElement_get_value(forms::SelectElement& self) { return from_dom(self.value()); }
void HTMLSelectElement_set_value(forms::SelectElement& self, std::u16string value) {
    std::u32string v = to_dom(value);
    bool found = false;
    for (auto* o : self.options()) {
        o->selected = !found && o->value() == v;
        found = found || o->selected;
        o->dirty = true;
    }
    self.update_label();
    hooks().rendering_needed();
}
bool HTMLSelectElement_get_willValidate(forms::SelectElement& self) { return forms::is_candidate(self); }
ValidityState* HTMLSelectElement_get_validity(forms::SelectElement& self) { return validity_of(self); }
std::u16string HTMLSelectElement_get_validationMessage(forms::SelectElement& self) {
    return forms::is_candidate(self) ? from_dom(forms::validation_message(self)) : u"";
}
bool HTMLSelectElement_checkValidity(forms::SelectElement& self) { return check_validity(self); }
bool HTMLSelectElement_reportValidity(forms::SelectElement& self) { return report_validity(self); }
void HTMLSelectElement_setCustomValidity(forms::SelectElement& self, std::u16string error) { self.custom_validity = to_dom(error); }
NodeList* HTMLSelectElement_get_labels(forms::SelectElement& self) { return labels_of(self); }

uint32_t HTMLOptionsCollection_get_length(HTMLCollection& self) { return self.select ? HTMLSelectElement_get_length(*self.select) : 0; }
void HTMLOptionsCollection_set_length(HTMLCollection& self, uint32_t value) {
    if (self.select) HTMLSelectElement_set_length(*self.select, value);
}
int32_t HTMLOptionsCollection_get_selectedIndex(HTMLCollection& self) { return self.select ? HTMLSelectElement_get_selectedIndex(*self.select) : -1; }
void HTMLOptionsCollection_set_selectedIndex(HTMLCollection& self, int32_t value) {
    if (self.select) HTMLSelectElement_set_selectedIndex(*self.select, value);
}

forms::FormElement* HTMLOptionElement_get_form(forms::OptionElement& self) {
    forms::SelectElement* s = self.select();
    return s ? s->form_owner() : nullptr;
}
std::u16string HTMLOptionElement_get_label(forms::OptionElement& self) { return from_dom(self.label()); }
void HTMLOptionElement_set_label(forms::OptionElement& self, std::u16string value) { self.set_attribute(U"label", to_dom(value)); }
bool HTMLOptionElement_get_selected(forms::OptionElement& self) { return self.selected; }
void HTMLOptionElement_set_selected(forms::OptionElement& self, bool value) {
    forms::SelectElement* s = self.select();
    if (value && s && !s->multiple())
        for (auto* o : s->options()) o->selected = false;
    self.selected = value;
    self.dirty = true;
    if (s) {
        s->update_selectedness();
        s->update_label();
    }
    hooks().rendering_needed();
}
std::u16string HTMLOptionElement_get_value(forms::OptionElement& self) { return from_dom(self.value()); }
void HTMLOptionElement_set_value(forms::OptionElement& self, std::u16string value) { self.set_attribute(U"value", to_dom(value)); }
std::u16string HTMLOptionElement_get_text(forms::OptionElement& self) {
    std::u16string t = text_of(self), out;
    for (char16_t c : t) {
        bool space = c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
        if (!space) out += c;
        else if (!out.empty() && out.back() != ' ') out += u' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
void HTMLOptionElement_set_text(forms::OptionElement& self, std::u16string value) { set_text(self, value); }
int32_t HTMLOptionElement_get_index(forms::OptionElement& self) {
    forms::SelectElement* s = self.select();
    if (!s) return 0;
    auto o = s->options();
    for (size_t i = 0; i < o.size(); i++)
        if (o[i] == &self) return static_cast<int32_t>(i);
    return 0;
}

// ---- ValidityState ----

bool ValidityState_get_valueMissing(ValidityState& self) { return forms::validity(*self.control).value_missing; }
bool ValidityState_get_typeMismatch(ValidityState& self) { return forms::validity(*self.control).type_mismatch; }
bool ValidityState_get_patternMismatch(ValidityState&) { return false; }
bool ValidityState_get_tooLong(ValidityState& self) { return forms::validity(*self.control).too_long; }
bool ValidityState_get_tooShort(ValidityState& self) { return forms::validity(*self.control).too_short; }
bool ValidityState_get_rangeUnderflow(ValidityState& self) { return forms::validity(*self.control).range_underflow; }
bool ValidityState_get_rangeOverflow(ValidityState& self) { return forms::validity(*self.control).range_overflow; }
bool ValidityState_get_stepMismatch(ValidityState& self) { return forms::validity(*self.control).step_mismatch; }
bool ValidityState_get_badInput(ValidityState& self) { return forms::validity(*self.control).bad_input; }
bool ValidityState_get_customError(ValidityState& self) { return forms::validity(*self.control).custom_error; }
bool ValidityState_get_valid(ValidityState& self) {
    return !forms::is_candidate(*self.control) || forms::validity(*self.control).valid();
}

// ---- FormData ----

// Constructing the entry list (4.10.22.4), with its formdata event,
// whose listeners can change the entries.
FormData* construct_entry_list(forms::FormElement& form, dom::Element* submitter) {
    auto* f = new FormData;
    for (const auto& e : forms::entry_list(form, submitter)) f->entries.push_back({from_dom(e.name), from_dom(e.value)});
    Event* event = make_event(&kInfo_FormDataEvent, u"formdata", true, false);
    event->form_data = f;
    event->trusted = true;
    dispatch(*event, form);
    return f;
}

std::vector<forms::Entry> form_entries(forms::FormElement& form, dom::Element* submitter) {
    FormData* f = construct_entry_list(form, submitter);
    js::Value keep = wrap(f, &kInfo_FormData);
    (void)keep;
    std::vector<forms::Entry> out;
    for (const auto& [name, value] : f->entries) out.push_back({to_dom(name), to_dom(value)});
    return out;
}

FormData* FormData_construct(forms::FormElement* form, dom::Element* submitter) {
    return form ? construct_entry_list(*form, submitter) : new FormData;
}
void FormData_append(FormData& self, std::u16string name, std::u16string value) { self.entries.push_back({name, value}); }
void FormData_delete(FormData& self, std::u16string name) {
    std::erase_if(self.entries, [&](const auto& e) { return e.first == name; });
}
js::Value FormData_get(FormData& self, std::u16string name) {
    for (const auto& e : self.entries)
        if (e.first == name) return js::Value(js::make_string(e.second));
    return js::Value::null();
}
std::vector<std::u16string> FormData_getAll(FormData& self, std::u16string name) {
    std::vector<std::u16string> out;
    for (const auto& e : self.entries)
        if (e.first == name) out.push_back(e.second);
    return out;
}
bool FormData_has(FormData& self, std::u16string name) {
    for (const auto& e : self.entries)
        if (e.first == name) return true;
    return false;
}
void FormData_set(FormData& self, std::u16string name, std::u16string value) {
    bool replaced = false;
    std::vector<std::pair<std::u16string, std::u16string>> out;
    for (const auto& e : self.entries) {
        if (e.first != name) out.push_back(e);
        else if (!replaced) {
            out.push_back({name, value});
            replaced = true;
        }
    }
    if (!replaced) out.push_back({name, value});
    self.entries = std::move(out);
}
std::optional<std::pair<js::Value, js::Value>> FormData_pair_at(FormData& self, size_t index) {
    if (index >= self.entries.size()) return std::nullopt;
    return std::make_pair(js::Value(js::make_string(self.entries[index].first)), js::Value(js::make_string(self.entries[index].second)));
}

}  // namespace bindings
