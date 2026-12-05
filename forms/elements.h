#pragma once

// The form elements, each a class of its own with the state the HTML
// spec gives it, as Blink's HTMLInputElement and the rest are.

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "dom/node.h"

namespace forms {

class FormElement;

// The HTML spec's interface lookup: a form element's own class, else a
// plain Element.
dom::Element* create_element(dom::Document& document, dom::Namespace ns, const std::u32string& local_name);

// Builds a new control's shadow tree and sets its state from its
// attributes, and starts an img's load, once they're set: by the parser
// after the tag's attributes, by scripts at once.
void element_created(dom::Element& element);
// Once the page is parsed: textareas and selects take their state from
// the children the parser added.
void prepare(dom::Document& document);

class FormElement : public dom::Element {
public:
    FormElement(dom::Document* document, dom::Namespace ns, std::u32string name)
        : Element(document, ns, std::move(name)) {}
};

// A listed, form-associated element (Blink's ListedElement).
class Control : public dom::Element {
public:
    using Element::Element;

    // The form it belongs to, as the spec's "reset the form owner" says.
    FormElement* form_owner() const;
    // The form the parser's form element pointer pointed to.
    void set_parser_form(FormElement* form) { parser_form_ = form; }

    // Set once the user has interacted with it and moved on, or tried
    // to submit its form; :user-invalid needs it.
    bool user_validity = false;
    // setCustomValidity()'s message: the customError state when not
    // empty.
    std::u32string custom_validity;

    virtual void build_shadow_tree() {}
    // The spec's reset algorithm.
    virtual void reset() { user_validity = false; }

private:
    FormElement* parser_form_ = nullptr;
};

// A selection in a text control's text, in code points: where it
// started and where its moving end is. The caret is one with both the
// same.
struct Selection {
    size_t anchor = 0, focus = 0;
    size_t start() const { return std::min(anchor, focus); }
    size_t end() const { return std::max(anchor, focus); }
    bool collapsed() const { return anchor == focus; }
};

// A control with an inner editor (Blink's TextControlElement): text
// fields and textarea. The text being edited lives in the editor's
// text node.
class TextControl : public Control {
public:
    using Control::Control;

    const std::u32string& text() const;
    // Replaces the text as the user's editing does: sets the dirty value
    // flag.
    void set_text_by_user(std::u32string text);
    bool edited_by_user() const { return edited_by_user_; }

    Selection selection;
    // How far the inner editor's contents are scrolled.
    double scroll_x = 0, scroll_y = 0;

    const dom::Element* inner_editor() const { return inner_editor_; }
    // Scrolled: its inner editor's box is laid out again, as its lines
    // are drawn at the scroll offsets.
    void scroll_changed() {
        if (inner_editor_) inner_editor_->set_needs_reattach();
    }
    bool placeholder_shown() const;
    virtual bool single_line() const = 0;
    bool read_only() const;
    // The value as the spec defines it, from the text.
    virtual std::u32string value() const = 0;

protected:
    // The placeholder div, if there's a placeholder, then the inner
    // editor.
    void build_editor();
    // Empties the shadow tree, for building it again.
    void clear_shadow();
    void set_text(std::u32string text, bool by_user);
    bool dirty_value_ = false;
    bool edited_by_user_ = false;

private:
    dom::Element* inner_editor_ = nullptr;
    dom::Text* text_ = nullptr;
};

enum class InputType {
    Text, Search, Tel, Url, Email, Password, Number, Checkbox, Radio, Hidden, Submit, Reset, Button, File,
};

class InputElement : public TextControl {
public:
    using TextControl::TextControl;

    InputType type() const { return type_; }
    // A text, search, tel, url, email, password or number input.
    bool is_text_field() const;
    bool is_button() const { return type_ == InputType::Submit || type_ == InputType::Reset || type_ == InputType::Button; }
    bool single_line() const override { return true; }

    std::u32string value() const override;
    // A number field whose text isn't a valid number.
    bool bad_input() const;

    bool checked() const { return checked_; }
    // As the user or the checked setter checks it: sets the dirty
    // checkedness flag, and unchecks the rest of a radio's group.
    void set_checked(bool checked);
    // A radio's group: the radios with its form owner and name, itself
    // included.
    std::vector<InputElement*> radio_group();

    void build_shadow_tree() override;
    void reset() override;
    void attribute_changed(const std::u32string& name) override;
    // As the value IDL attribute's setter: the dirty value flag set.
    void set_value(std::u16string value);

    // The value sanitisation algorithm for this input's type.
    std::u32string sanitise(std::u32string value) const;

    // A file input's selected files' names (HTML 4.10.5.1.18), for its
    // label and value; the File objects are the bindings'. Each new
    // list counts up, so the bindings know when theirs is stale.
    const std::vector<std::u32string>& file_names() const { return file_names_; }
    int files_generation() const { return files_generation_; }
    void set_file_names(std::vector<std::u32string> names);

private:
    void update_file_label();
    InputType type_ = InputType::Text;
    std::vector<std::u32string> file_names_;
    int files_generation_ = 0;
    dom::Text* file_label_ = nullptr;
    bool checked_ = false;
    bool dirty_checkedness_ = false;
};

class TextAreaElement : public TextControl {
public:
    using TextControl::TextControl;
    bool single_line() const override { return false; }
    std::u32string value() const override { return text(); }
    void build_shadow_tree() override;
    void reset() override;
    void children_changed() override;
    void attribute_changed(const std::u32string& name) override;
    void set_value(std::u32string value);
};

class OptionElement : public dom::Element {
public:
    using Element::Element;
    bool selected = false;
    bool dirty = false;
    void attribute_changed(const std::u32string& name) override;
    void children_changed() override;
    class SelectElement* select() const;
    std::u32string value() const;
    // Its label attribute, or its text with whitespace collapsed.
    std::u32string label() const;
    bool disabled() const;
};

class SelectElement : public Control {
public:
    using Control::Control;
    // Its options, in tree order, those in optgroups included.
    std::vector<OptionElement*> options() const;
    bool multiple() const { return has_attribute(U"multiple"); }
    std::u32string value() const;
    OptionElement* selected_option() const;
    // Selects one option, deselecting the rest, as the user does.
    void select_by_user(OptionElement* option);
    // The spec's selectedness setting algorithm.
    void update_selectedness();
    // The placeholder label option, if it has one.
    OptionElement* placeholder_option() const;

    void build_shadow_tree() override;
    void reset() override;
    void children_changed() override;
    // Shows the selected option's label in the inner div.
    void update_label();

private:
    dom::Text* label_ = nullptr;
};

class ButtonElement : public Control {
public:
    using Control::Control;
    enum class Type { Submit, Reset, Button };
    Type type() const;
};

// ---- What the rest of tinybrowser asks of any element ----

// The spec's "disabled": its own attribute, or in a disabled fieldset
// outside that fieldset's first legend.
bool can_be_disabled(const dom::Element& e);
bool is_disabled(const dom::Element& e);
bool is_checked(const dom::Element& e);
bool placeholder_shown(const dom::Element& e);
bool can_be_required(const dom::Element& e);
bool is_required(const dom::Element& e);
bool is_read_write(const dom::Element& e);
// Whether :valid and :invalid apply: a candidate for constraint
// validation, or a form or fieldset.
bool validity_applies(const dom::Element& e);
bool is_valid(const dom::Element& e);
bool user_validity(const dom::Element& e);

// A submit button: a <button> of type submit, or a submit input.
bool is_submit_button(const dom::Element& e);
// The controls whose form owner is this form, in tree order.
std::vector<Control*> listed_elements(const FormElement& form);
// A label's labeled control, if it has one.
dom::Element* labeled_control(const dom::Element& label);

// The HTML spec's "valid floating-point number", parsed.
std::optional<double> parse_number(const std::u32string& s);
// Each element in a tree, in tree order.
void each_element(const dom::Node& root, const std::function<void(dom::Element&)>& visit);
// HTML's rules for parsing non-negative integers, leading whitespace and
// trailing junk allowed.
std::optional<long> non_negative_integer(const std::u32string& s);

}  // namespace forms
