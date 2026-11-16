// tinybrowser URL: opens a window on the page.

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <functional>

#include "css/cascade.h"
#include "editing/editor.h"
#include "forms/elements.h"
#include "forms/submit.h"
#include "forms/validation.h"
#include "html/input.h"
#include "html/tree_builder.h"
#include "layout/layout.h"
#include "net/http.h"
#include "net/url.h"
#include "paint/paint.h"
#include "platform/platform.h"
#include "util/utf8.h"

namespace {

// The flat tree's parent: a shadow root's is its host.
dom::Element* flat_parent(const dom::Node& node) {
    dom::Node* parent = node.parent();
    if (!parent) return nullptr;
    if (parent->type() == dom::Node::Type::ShadowRoot) return static_cast<dom::ShadowRoot*>(parent)->host();
    return parent->as_element();
}

// The element a hit node is or is in.
dom::Element* element_of(const dom::Node* node) {
    if (!node) return nullptr;
    if (auto* e = const_cast<dom::Node*>(node)->as_element()) return e;
    return flat_parent(*node);
}

forms::TextControl* as_text_control(dom::Element* e) {
    if (auto* input = dynamic_cast<forms::InputElement*>(e)) return input->is_text_field() ? input : nullptr;
    return dynamic_cast<forms::TextAreaElement*>(e);
}

bool is_link(const dom::Element& e) { return (e.is_html(U"a") || e.is_html(U"area")) && e.has_attribute(U"href"); }

// Elements with activation behaviour, as the HTML spec gives them, and
// select, which opens its drop-down.
bool has_activation(const dom::Element& e) {
    if (is_link(e) || e.is_html(U"label") || dynamic_cast<const forms::ButtonElement*>(&e) ||
        dynamic_cast<const forms::SelectElement*>(&e))
        return true;
    auto* input = dynamic_cast<const forms::InputElement*>(&e);
    return input && (input->is_button() || input->type() == forms::InputType::Checkbox ||
                     input->type() == forms::InputType::Radio);
}

dom::Element* activation_target(dom::Element* e) {
    for (; e; e = flat_parent(*e))
        if (has_activation(*e)) return e;
    return nullptr;
}

std::optional<long> tabindex(const dom::Element& e) {
    auto v = e.attribute(U"tabindex");
    if (!v) return std::nullopt;
    size_t i = 0;
    while (i < v->size() && ((*v)[i] == ' ' || (*v)[i] == '\t' || (*v)[i] == '\n')) i++;
    bool negative = i < v->size() && (*v)[i] == '-';
    if (negative || (i < v->size() && (*v)[i] == '+')) i++;
    if (i == v->size() || (*v)[i] < '0' || (*v)[i] > '9') return std::nullopt;
    long n = 0;
    while (i < v->size() && (*v)[i] >= '0' && (*v)[i] <= '9' && n < 1'000'000) n = n * 10 + ((*v)[i++] - '0');
    return negative ? -n : n;
}

void each_element(dom::Node& root, const std::function<void(dom::Element&)>& visit) {
    for (dom::Node* child : root.children()) {
        if (dom::Element* e = child->as_element()) visit(*e);
        each_element(*child, visit);
    }
}

const css::Rgba kHighlight{0xB4, 0xD7, 0xFF, 1};
const css::Rgba kGrey{0x76, 0x76, 0x76, 1};

// One window's page and its history.
class Browser : public platform::Page {
public:
    void navigate(net::Request request) {
        // Following a link after going back drops the pages ahead.
        if (!history_.empty()) history_.resize(index_ + 1);
        history_.push_back(request);
        index_ = history_.size() - 1;
        load(request);
    }

    void back() override {
        if (index_ == 0) return;
        const net::Request& previous = history_[index_ - 1];
        if (previous.method == "POST" &&
            !platform::confirm("Confirm Form Resubmission",
                               "The page you're going back to used information you entered. Going back to it will "
                               "send that information again.",
                               "Continue"))
            return;
        index_--;
        load(history_[index_]);
    }

    // Styles are computed again for each layout, as vw and vh depend on
    // the window's size, and the page's state may have changed.
    void layout(double width, double height) override {
        width_ = width;
        height_ = height;
        boxes_.reset();
        display_list_.clear();
        if (!document_) return;
        build();
        if (autofocus_pending_) {
            autofocus_pending_ = false;
            autofocus();
            build();
        }
        if (keep_caret_in_view()) build();
        paint();
    }

    double height() const override {
        return boxes_ ? boxes_->y + boxes_->height + boxes_->margin[css::kBottom] : 0;
    }

    const paint::DisplayList& display_list() const override { return display_list_; }

    // ---- The mouse ----

    void mouse_down(double x, double y, int clicks, bool shift) override {
        if (!boxes_) return;
        if (popup_) {
            if (auto row = popup_row_at(x, y)) choose(*row);
            popup_.reset();
            changed();
            return;
        }
        bubble_.reset();
        dom::Element* hit = element_of(layout::node_at(*boxes_, x, y));

        // Focus goes to the nearest focusable element, or away.
        dom::Element* target = hit;
        while (target && !focusable(*target)) target = flat_parent(*target);
        focus(target, false);

        if (forms::TextControl* control = as_text_control(target)) {
            if (const layout::BlockBox* editor = editor_box(*control)) {
                size_t offset = layout::offset_at(*editor, x, y);
                if (clicks == 2)
                    editing::select_word(*control, offset);
                else if (clicks >= 3)
                    control->selection = {0, control->text().size()};
                else if (shift)
                    control->selection.focus = offset;
                else
                    control->selection = {offset, offset};
                selecting_ = clicks == 1 ? control : nullptr;
            }
        }
        pressed_ = activation_target(hit);
        changed();
    }

    void mouse_dragged(double x, double y) override {
        if (!selecting_ || !boxes_) return;
        if (const layout::BlockBox* editor = editor_box(*selecting_)) {
            selecting_->selection.focus = layout::offset_at(*editor, x, y);
            changed();
        }
    }

    // A click is a press and release on the same element.
    void mouse_up(double x, double y) override {
        selecting_ = nullptr;
        dom::Element* pressed = pressed_;
        pressed_ = nullptr;
        if (!pressed || !boxes_) return;
        if (activation_target(element_of(layout::node_at(*boxes_, x, y))) != pressed) return;
        activate(*pressed);
    }

    void mouse_moved(double x, double y) override {
        if (!popup_) return;
        auto row = popup_row_at(x, y);
        if (row && *row != popup_->highlighted) {
            popup_->highlighted = *row;
            changed();
        }
    }

    // The wheel scrolls a textarea under the pointer, until it reaches
    // an end.
    bool wheel(double x, double y, double dy) override {
        if (!boxes_ || popup_) return false;
        for (dom::Element* e = element_of(layout::node_at(*boxes_, x, y)); e; e = flat_parent(*e)) {
            auto* textarea = dynamic_cast<forms::TextAreaElement*>(e);
            if (!textarea) continue;
            double before = textarea->scroll_y;
            textarea->scroll_y = std::clamp(before - dy, 0.0, max_scroll_y(*textarea));
            if (textarea->scroll_y == before) return false;
            changed();
            return true;
        }
        return false;
    }

    // ---- Typing ----

    void insert_text(const std::u32string& text) override {
        if (!document_ || popup_) return;
        bubble_.reset();
        dom::Element* focused = document_->focused();
        if (forms::TextControl* control = as_text_control(focused)) {
            editing::insert_text(*control, text);
        } else if (text == U" " && focused) {
            // Space activates a button, checkbox or radio, and opens a
            // select.
            if (dynamic_cast<forms::SelectElement*>(focused) || (has_activation(*focused) && !is_link(*focused) &&
                                                                 !focused->is_html(U"label")))
                activate(*focused);
        }
        changed();
    }

    void command(const std::string& name) override {
        if (!document_) return;
        bubble_.reset();
        if (popup_) {
            popup_command(name);
            return;
        }
        if (name == "insertTab:" || name == "insertBacktab:") {
            tab(name == "insertBacktab:");
            return;
        }
        if (name == "cancelOperation:") {
            changed();
            return;
        }
        dom::Element* focused = document_->focused();
        if (forms::TextControl* control = as_text_control(focused)) {
            text_command(*control, name);
            return;
        }
        if (auto* select = dynamic_cast<forms::SelectElement*>(focused)) {
            if (name == "moveUp:" || name == "moveDown:") step_select(*select, name == "moveUp:" ? -1 : 1);
            else if (name == "insertNewline:") open_popup(*select);
            changed();
            return;
        }
        // Enter activates a button or follows a link.
        if (name == "insertNewline:" && focused && has_activation(*focused) && !focused->is_html(U"label")) {
            auto* input = dynamic_cast<forms::InputElement*>(focused);
            if (is_link(*focused) || dynamic_cast<forms::ButtonElement*>(focused) || (input && input->is_button()))
                activate(*focused);
        }
    }

    void blink() override {
        if (!document_ || !as_text_control(document_->focused())) return;
        caret_on_ = !caret_on_;
        repaint();
    }

private:
    // ---- Loading ----

    void load(const net::Request& request) {
        popup_.reset();
        bubble_.reset();
        pressed_ = nullptr;
        selecting_ = nullptr;
        try {
            net::Response response = net::fetch(request);
            std::u32string input = html::input_stream(response.header("Content-Type"), response.body);
            document_ = html::parse(std::move(input), response.url);
        } catch (const std::runtime_error& e) {
            document_ = html::parse(error_page(e.what()), request.url);
        }
        forms::prepare(*document_);
        autofocus_pending_ = true;
        std::u32string title = document_->title();
        platform::set_title(title.empty() ? request.url.serialise() : util::utf8_encode(title));
        style_sheets_ = load_style_sheets(*document_);
        platform::page_changed();
    }

    // The page's style sheets in tree order: each <style>'s text, and
    // each <link rel=stylesheet>, fetched now and waited for. One that
    // fails to load is skipped.
    static std::vector<css::StyleSheet> load_style_sheets(const dom::Document& document) {
        std::vector<css::StyleSheet> sheets;
        std::vector<const dom::Node*> stack{&document};
        while (!stack.empty()) {
            const dom::Node* node = stack.back();
            stack.pop_back();
            for (auto it = node->children().rbegin(); it != node->children().rend(); ++it) stack.push_back(*it);
            const dom::Element* e = node->as_element();
            if (!e) continue;
            if (e->is_html(U"style")) {
                std::u32string text;
                for (const dom::Node* child : e->children())
                    if (child->type() == dom::Node::Type::Text) text += static_cast<const dom::Text*>(child)->data;
                sheets.push_back(css::make_style_sheet(text, css::Origin::Author));
            } else if (e->is_html(U"link") && has_token(e->attribute(U"rel").value_or(U""), U"stylesheet")) {
                auto href = e->attribute(U"href");
                auto url = href ? net::parse_url(*href, &document.url()) : std::nullopt;
                if (!url) continue;
                try {
                    net::Response response = net::fetch(*url);
                    if (response.status < 200 || response.status > 299) continue;
                    std::string_view body = response.body;
                    if (body.starts_with("\xEF\xBB\xBF")) body.remove_prefix(3);
                    sheets.push_back(css::make_style_sheet(util::utf8_decode(body), css::Origin::Author));
                } catch (const net::NetworkError&) {
                }
            }
        }
        return sheets;
    }

    // Whether a space-separated attribute value has a token, ignoring
    // ASCII case, as rel's are compared.
    static bool has_token(const std::u32string& value, std::u32string_view token) {
        size_t start = 0;
        while (start < value.size()) {
            size_t end = value.find_first_of(U" \t\n\f\r", start);
            if (end == std::u32string::npos) end = value.size();
            std::u32string_view word(value.data() + start, end - start);
            if (word.size() == token.size() &&
                std::equal(word.begin(), word.end(), token.begin(), [](char32_t a, char32_t b) {
                    auto lower = [](char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; };
                    return lower(a) == lower(b);
                }))
                return true;
            start = end + 1;
        }
        return false;
    }

    // As Chrome shows an error page in the tab, here the error is the page.
    static std::u32string error_page(const std::string& message) {
        std::u32string escaped;
        for (char32_t c : util::utf8_decode(message)) {
            if (c == '&')
                escaped += U"&amp;";
            else if (c == '<')
                escaped += U"&lt;";
            else
                escaped += c;
        }
        return U"<!doctype html><title>Can't load the page</title><p>tinybrowser: " + escaped;
    }

    // ---- Style, layout and paint ----

    void build() {
        styles_ = css::compute_styles(*document_, style_sheets_, width_, height_);
        boxes_ = layout::build_box_tree(*document_, styles_);
        if (boxes_) layout::layout_tree(*boxes_, width_, height_);
    }

    void paint() {
        display_list_.clear();
        if (!boxes_) return;
        std::optional<paint::EditingPaint> editing;
        if (forms::TextControl* control = as_text_control(document_->focused()))
            if (const layout::BlockBox* editor = editor_box(*control))
                editing = paint::EditingPaint{editor, control->selection.start(), control->selection.end(), caret_on_};
        display_list_ = paint::paint_tree(*boxes_, width_, height_, editing ? &*editing : nullptr);
        paint_popup();
        paint_bubble();
    }

    // The caret's blink: the same layout, painted again.
    void repaint() { paint(); }

    // After a change: lay out again, with the caret on.
    void changed() {
        caret_on_ = true;
        platform::page_updated();
    }

    const layout::BlockBox* editor_box(const forms::TextControl& control) const {
        if (!boxes_ || !control.inner_editor()) return nullptr;
        return layout::box_for(*boxes_, *control.inner_editor());
    }

    // The most a textarea's text can scroll: its height past the
    // textarea's padding box.
    double max_scroll_y(const forms::TextAreaElement& textarea) const {
        const layout::BlockBox* editor = editor_box(textarea);
        const layout::BlockBox* host = boxes_ ? layout::box_for(*boxes_, textarea) : nullptr;
        if (!editor || !host) return 0;
        double visible = host->height - host->border[css::kTop] - host->border[css::kBottom];
        return std::max(0.0, editor->height + host->padding[css::kTop] + host->padding[css::kBottom] - visible);
    }

    // Scrolls the focused text control so its caret is in view: true if
    // it scrolled.
    bool keep_caret_in_view() {
        forms::TextControl* control = as_text_control(document_->focused());
        if (!control) return false;
        size_t length = control->text().size();
        control->selection.anchor = std::min(control->selection.anchor, length);
        control->selection.focus = std::min(control->selection.focus, length);
        const layout::BlockBox* editor = editor_box(*control);
        if (!editor) return false;
        layout::CaretRect caret = layout::caret_rect(*editor, control->selection.focus);
        double before_x = control->scroll_x, before_y = control->scroll_y;
        if (control->single_line()) {
            double left = editor->x, right = editor->x + editor->width;
            if (caret.x < left) control->scroll_x -= left - caret.x;
            else if (caret.x + 1 > right) control->scroll_x += caret.x + 1 - right;
            // Never scrolled past the text's end.
            double text_right = left;
            for (const auto& line : editor->lines)
                for (const auto& f : line.fragments) text_right = std::max(text_right, f.x + f.width);
            double most = std::max(0.0, text_right + control->scroll_x + 1 - right);
            control->scroll_x = std::clamp(control->scroll_x, 0.0, most);
        } else if (const layout::BlockBox* host = layout::box_for(*boxes_, *control)) {
            double top = host->y + host->border[css::kTop] + host->padding[css::kTop];
            double bottom = host->y + host->height - host->border[css::kBottom] - host->padding[css::kBottom];
            if (caret.y < top) control->scroll_y -= top - caret.y;
            else if (caret.y + caret.height > bottom) control->scroll_y += caret.y + caret.height - bottom;
            control->scroll_y =
                std::clamp(control->scroll_y, 0.0, max_scroll_y(*static_cast<forms::TextAreaElement*>(control)));
        }
        return control->scroll_x != before_x || control->scroll_y != before_y;
    }

    // ---- Focus ----

    // Shown: it and its flat-tree ancestors have a display.
    bool rendered(const dom::Element& e) const {
        for (const dom::Element* a = &e; a; a = flat_parent(*a)) {
            auto it = styles_.find(a);
            if (it == styles_.end() || it->second->display == css::Display::None) return false;
        }
        return true;
    }

    // The HTML spec's focusable areas, less what isn't shown or is
    // disabled.
    bool focusable(const dom::Element& e) const {
        if (e.shadow_host()) return false;
        bool kind = is_link(e) || dynamic_cast<const forms::ButtonElement*>(&e) ||
                    dynamic_cast<const forms::SelectElement*>(&e) ||
                    dynamic_cast<const forms::TextAreaElement*>(&e) || tabindex(e).has_value();
        if (auto* input = dynamic_cast<const forms::InputElement*>(&e)) kind = input->type() != forms::InputType::Hidden;
        if (!kind || !rendered(e)) return false;
        return !(forms::can_be_disabled(e) && forms::is_disabled(e));
    }

    void focus(dom::Element* element, bool from_keyboard) {
        dom::Element* old = document_->focused();
        // Leaving a control after editing it is when its user validity
        // starts to count.
        if (old != element)
            if (auto* control = as_text_control(old); control && control->edited_by_user()) control->user_validity = true;
        // :focus-visible: always for what takes typing, else only from
        // the keyboard.
        document_->set_focus(element, from_keyboard || as_text_control(element));
        caret_on_ = true;
    }

    // The sequential focus navigation order: positive tabindexes first,
    // by value, then 0 or none in tree order; negative ones are skipped.
    void tab(bool backward) {
        std::vector<std::pair<long, dom::Element*>> order;
        each_element(*document_, [&](dom::Element& e) {
            if (!focusable(e)) return;
            long index = tabindex(e).value_or(0);
            if (index >= 0) order.push_back({index, &e});
        });
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
            return (a.first == 0 ? LONG_MAX : a.first) < (b.first == 0 ? LONG_MAX : b.first);
        });
        if (order.empty()) return;
        long current = -1;
        for (size_t i = 0; i < order.size(); i++)
            if (order[i].second == document_->focused()) current = static_cast<long>(i);
        long n = static_cast<long>(order.size());
        long next = current < 0 ? (backward ? n - 1 : 0) : ((current + (backward ? -1 : 1)) % n + n) % n;
        dom::Element* element = order[next].second;
        focus(element, true);
        // Tabbing into a text control selects its text, as macOS fields do.
        if (forms::TextControl* control = as_text_control(element))
            control->selection = {0, control->text().size()};
        changed();
        scroll_to(*element);
    }

    void autofocus() {
        dom::Element* found = nullptr;
        each_element(*document_, [&](dom::Element& e) {
            if (!found && e.has_attribute(U"autofocus") && focusable(e)) found = &e;
        });
        if (found) focus(found, true);
    }

    void scroll_to(const dom::Element& element) {
        platform::page_updated();
        if (!boxes_) return;
        if (const layout::BlockBox* box = layout::box_for(*boxes_, element))
            platform::scroll_into_view(box->y - 8, box->y + box->height + 48);
    }

    // ---- Activation ----

    void activate(dom::Element& e) {
        if (forms::can_be_disabled(e) && forms::is_disabled(e)) return;
        if (is_link(e)) {
            if (auto url = net::parse_url(*e.attribute(U"href"), &document_->url())) {
                net::Request request;
                request.url = *url;
                navigate(request);
            }
            return;
        }
        if (auto* select = dynamic_cast<forms::SelectElement*>(&e)) {
            focus(select, false);
            open_popup(*select);
            changed();
            return;
        }
        if (e.is_html(U"label")) {
            dom::Element* control = forms::labeled_control(e);
            if (!control) return;
            if (focusable(*control)) focus(control, false);
            if (has_activation(*control)) activate(*control);
            else changed();
            return;
        }
        auto* control = dynamic_cast<forms::Control*>(&e);
        if (!control) return;
        if (auto* input = dynamic_cast<forms::InputElement*>(&e)) {
            if (input->type() == forms::InputType::Checkbox) {
                input->set_checked_by_user(!input->checked());
                input->user_validity = true;
            } else if (input->type() == forms::InputType::Radio) {
                input->set_checked_by_user(true);
                input->user_validity = true;
            } else if (input->type() == forms::InputType::Reset) {
                if (forms::FormElement* form = input->form_owner()) forms::reset_form(*form);
            } else if (input->type() == forms::InputType::Submit) {
                submit(input->form_owner(), input);
                return;
            }
            changed();
            return;
        }
        if (auto* button = dynamic_cast<forms::ButtonElement*>(&e)) {
            if (button->type() == forms::ButtonElement::Type::Submit) {
                submit(button->form_owner(), button);
                return;
            }
            if (button->type() == forms::ButtonElement::Type::Reset)
                if (forms::FormElement* form = button->form_owner()) forms::reset_form(*form);
            changed();
        }
    }

    // ---- Submitting ----

    void submit(forms::FormElement* form, dom::Element* submitter) {
        if (!form) return;
        bool no_validate = form->has_attribute(U"novalidate") ||
                           (submitter && forms::is_submit_button(*submitter) && submitter->has_attribute(U"formnovalidate"));
        forms::Control* invalid = forms::first_invalid(*form);
        if (invalid && !no_validate) {
            focus(invalid, true);
            bubble_ = Bubble{invalid, forms::validation_message(*invalid)};
            changed();
            scroll_to(*invalid);
            return;
        }
        if (auto request = forms::submission_request(*form, submitter)) navigate(*request);
    }

    // Enter in a field: a click on the form's default button, or with no
    // submit button, submitting it if it has at most one field that
    // blocks implicit submission.
    void implicit_submit(forms::Control& field) {
        forms::FormElement* form = field.form_owner();
        if (!form) return;
        int blocking = 0;
        for (forms::Control* control : forms::listed_elements(*form)) {
            if (forms::is_submit_button(*control)) {
                if (!forms::is_disabled(*control)) activate(*control);
                return;
            }
            if (auto* input = dynamic_cast<forms::InputElement*>(control); input && input->is_text_field()) blocking++;
        }
        if (blocking <= 1) submit(form, nullptr);
    }

    // ---- Typing in a text control ----

    void text_command(forms::TextControl& control, const std::string& name) {
        auto* input = dynamic_cast<forms::InputElement*>(&control);
        bool password = input && input->type() == forms::InputType::Password;
        if (name == "copy:" || name == "cut:") {
            if (password || control.selection.collapsed()) return;
            platform::set_clipboard_text(editing::selected_text(control));
            if (name == "cut:") editing::insert_text(control, U"");
        } else if (name == "paste:") {
            editing::insert_text(control, platform::clipboard_text());
        } else if (control.single_line() && (name == "insertNewline:" || name == "insertLineBreak:")) {
            implicit_submit(control);
            return;
        } else {
            editing::Geometry geometry{
                [&](size_t offset, double& x, double& y, double& height) {
                    const layout::BlockBox* editor = editor_box(control);
                    layout::CaretRect r = editor ? layout::caret_rect(*editor, offset) : layout::CaretRect{0, 0, 0};
                    x = r.x;
                    y = r.y;
                    height = r.height;
                },
                [&](double x, double y) -> size_t {
                    const layout::BlockBox* editor = editor_box(control);
                    return editor ? layout::offset_at(*editor, x, y) : 0;
                }};
            if (!editing::run_command(control, name, geometry)) return;
        }
        changed();
    }

    // ---- The select drop-down ----

    struct PopupRow {
        forms::OptionElement* option;  // null for an optgroup's label
        std::u32string label;
        bool disabled;
        bool indented;
    };
    struct Popup {
        forms::SelectElement* select;
        std::vector<PopupRow> rows;
        size_t highlighted = 0;
        paint::Rect rect{};
        double row_height = 0;
    };

    void open_popup(forms::SelectElement& select) {
        Popup popup{&select, {}};
        for (dom::Node* child : select.children()) {
            if (auto* option = dynamic_cast<forms::OptionElement*>(child)) {
                popup.rows.push_back({option, option->label(), option->disabled(), false});
            } else if (dom::Element* group = child->as_element(); group && group->is_html(U"optgroup")) {
                popup.rows.push_back({nullptr, group->attribute(U"label").value_or(U""), true, false});
                for (dom::Node* grandchild : group->children())
                    if (auto* option = dynamic_cast<forms::OptionElement*>(grandchild))
                        popup.rows.push_back({option, option->label(), option->disabled(), true});
            }
        }
        if (popup.rows.empty()) return;
        for (size_t i = 0; i < popup.rows.size(); i++)
            if (popup.rows[i].option && popup.rows[i].option == select.selected_option()) popup.highlighted = i;
        popup_ = std::move(popup);
    }

    std::optional<size_t> popup_row_at(double x, double y) const {
        const paint::Rect& r = popup_->rect;
        if (x < r.x || x >= r.x + r.width || y < r.y || y >= r.y + r.height) return std::nullopt;
        size_t row = static_cast<size_t>((y - r.y - 1) / popup_->row_height);
        if (row >= popup_->rows.size() || !popup_->rows[row].option || popup_->rows[row].disabled) return std::nullopt;
        return row;
    }

    void choose(size_t row) {
        forms::SelectElement* select = popup_->select;
        select->select_by_user(popup_->rows[row].option);
        select->user_validity = true;
    }

    void popup_command(const std::string& name) {
        if (name == "moveUp:" || name == "moveDown:") {
            int direction = name == "moveUp:" ? -1 : 1;
            for (long i = static_cast<long>(popup_->highlighted) + direction;
                 i >= 0 && i < static_cast<long>(popup_->rows.size()); i += direction) {
                if (popup_->rows[i].option && !popup_->rows[i].disabled) {
                    popup_->highlighted = i;
                    break;
                }
            }
        } else if (name == "insertNewline:") {
            if (popup_->rows[popup_->highlighted].option) choose(popup_->highlighted);
            popup_.reset();
        } else if (name == "cancelOperation:") {
            popup_.reset();
        }
        changed();
    }

    // A closed select's arrow keys choose the option before or after.
    void step_select(forms::SelectElement& select, int direction) {
        std::vector<forms::OptionElement*> options = select.options();
        long at = -1;
        for (size_t i = 0; i < options.size(); i++)
            if (options[i] == select.selected_option()) at = static_cast<long>(i);
        for (long i = at + direction; i >= 0 && i < static_cast<long>(options.size()); i += direction) {
            if (!options[i]->disabled()) {
                select.select_by_user(options[i]);
                select.user_validity = true;
                return;
            }
        }
    }

    // The list, under the select (or above if there's no room below), in
    // the select's font.
    void paint_popup() {
        if (!popup_) return;
        const layout::BlockBox* box = layout::box_for(*boxes_, *popup_->select);
        if (!box) {
            popup_.reset();
            return;
        }
        const css::ComputedStyle& s = *box->style;
        paint::FontId font = platform::font_for(s.font_family, s.font_size, s.font_weight, s.italic);
        paint::FontId bold = platform::font_for(s.font_family, s.font_size, 700, s.italic);
        const auto& m = platform::font_metrics(font);
        double row_height = std::ceil(m.ascent + m.descent + m.line_gap) + 4;
        double widest = 0;
        for (const PopupRow& row : popup_->rows)
            widest = std::max(widest, platform::text_width(row.option ? font : bold, row.label) + (row.indented ? 22 : 12));
        double width = std::max(box->width, widest + 12);
        double height = row_height * popup_->rows.size() + 2;
        double top = box->y + box->height;
        double view_top = platform::scroll_top();
        if (top + height > view_top + height_ && box->y - height >= view_top) top = box->y - height;
        popup_->rect = {box->x, top, width, height};
        popup_->row_height = row_height;

        display_list_.push_back(paint::FillRect{popup_->rect, css::Rgba{255, 255, 255, 1}});
        display_list_.push_back(
            paint::DrawBorder{popup_->rect, {1, 1, 1, 1}, {kGrey, kGrey, kGrey, kGrey},
                              {css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid,
                               css::BorderStyle::Solid}});
        for (size_t i = 0; i < popup_->rows.size(); i++) {
            const PopupRow& row = popup_->rows[i];
            double y = top + 1 + i * row_height;
            if (i == popup_->highlighted && row.option)
                display_list_.push_back(paint::FillRect{{box->x + 1, y, width - 2, row_height}, kHighlight});
            css::Rgba colour = row.option && !row.disabled ? css::Rgba{0, 0, 0, 1} : css::Rgba{0x6D, 0x6D, 0x6D, 1};
            if (!row.option) colour = {0, 0, 0, 1};
            display_list_.push_back(paint::DrawText{box->x + (row.indented ? 16 : 6), y + 2 + m.ascent, row.label,
                                                    row.option ? font : bold, colour});
        }
    }

    // ---- The validation bubble ----

    struct Bubble {
        forms::Control* control;
        std::u32string message;
    };

    // Under the control: a warning sign and the message, in a white box.
    void paint_bubble() {
        if (!bubble_) return;
        const layout::BlockBox* box = layout::box_for(*boxes_, *bubble_->control);
        if (!box) return;
        paint::FontId font = platform::font_for({{U"system-ui", true}}, 13, 400, false);
        paint::FontId bold = platform::font_for({{U"system-ui", true}}, 13, 700, false);
        const auto& m = platform::font_metrics(font);
        double text_width = platform::text_width(font, bubble_->message);
        paint::Rect rect{box->x, box->y + box->height + 6, text_width + 46, std::ceil(m.ascent + m.descent) + 20};
        css::Rgba border{0xC4, 0xC4, 0xC4, 1};
        display_list_.push_back(paint::FillRect{rect, css::Rgba{255, 255, 255, 1}, {4, 4, 4, 4}});
        display_list_.push_back(paint::DrawBorder{
            rect, {1, 1, 1, 1}, {border, border, border, border},
            {css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid},
            {4, 4, 4, 4}});
        double baseline = rect.y + 10 + m.ascent;
        paint::Rect sign{rect.x + 10, rect.y + (rect.height - 16) / 2, 16, 16};
        display_list_.push_back(paint::FillRect{sign, css::Rgba{0xF2, 0x99, 0x00, 1}, {3, 3, 3, 3}});
        double mark = platform::text_width(bold, U"!");
        display_list_.push_back(
            paint::DrawText{sign.x + (16 - mark) / 2, baseline, U"!", bold, css::Rgba{255, 255, 255, 1}});
        display_list_.push_back(paint::DrawText{rect.x + 34, baseline, bubble_->message, font, css::Rgba{0, 0, 0, 1}});
    }

    std::vector<net::Request> history_;
    size_t index_ = 0;
    std::unique_ptr<dom::Document> document_;
    std::vector<css::StyleSheet> style_sheets_;
    css::StyleMap styles_;
    std::unique_ptr<layout::BlockBox> boxes_;
    paint::DisplayList display_list_;
    double width_ = 0, height_ = 0;
    bool autofocus_pending_ = false;
    bool caret_on_ = true;
    dom::Element* pressed_ = nullptr;          // what the mouse went down on, if it activates
    forms::TextControl* selecting_ = nullptr;  // being drag-selected in
    std::optional<Popup> popup_;
    std::optional<Bubble> bubble_;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: tinybrowser URL\n");
        return 2;
    }
    auto url = net::parse_url(util::utf8_decode(argv[1]));
    if (!url) {
        std::fprintf(stderr, "tinybrowser: not a URL: %s\n", argv[1]);
        return 1;
    }
    Browser browser;
    net::Request request;
    request.url = *url;
    browser.navigate(request);
    platform::run(browser);
    return 0;
}
