#include "editing/editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace editing {

namespace {

bool is_word_char(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c > 0x7F;
}

size_t word_left(const std::u32string& text, size_t at) {
    while (at > 0 && !is_word_char(text[at - 1])) at--;
    while (at > 0 && is_word_char(text[at - 1])) at--;
    return at;
}

size_t word_right(const std::u32string& text, size_t at) {
    while (at < text.size() && !is_word_char(text[at])) at++;
    while (at < text.size() && is_word_char(text[at])) at++;
    return at;
}

bool editable(const forms::TextControl& control) { return !control.read_only() && !forms::is_disabled(control); }

std::optional<long> max_length(const forms::TextControl& control) {
    auto v = control.attribute(U"maxlength");
    if (!v || v->empty()) return std::nullopt;
    long n = 0;
    for (char32_t c : *v) {
        if (c < '0' || c > '9') return std::nullopt;
        n = n * 10 + (c - '0');
        if (n > 1'000'000'000) return std::nullopt;
    }
    return n;
}

// Replaces start..end with text and puts the caret after it.
void replace(forms::TextControl& control, size_t start, size_t end, const std::u32string& text) {
    std::u32string value = control.text();
    value.replace(start, end - start, text);
    control.set_text_by_user(std::move(value));
    control.selection = {start + text.size(), start + text.size()};
}

void delete_range(forms::TextControl& control, size_t start, size_t end) {
    if (!editable(control) || start == end) return;
    replace(control, start, end, U"");
}

// A number field's step up or down, as stepUp() and stepDown() do:
// from the value (or 0), by the step, kept within min and max.
void step(forms::InputElement& input, int direction) {
    auto number_attribute = [&](std::u32string_view name) -> std::optional<double> {
        auto v = input.attribute(name);
        return v ? forms::parse_number(*v) : std::nullopt;
    };
    double by = 1;
    if (auto s = input.attribute(U"step"); s && forms::parse_number(*s) && *forms::parse_number(*s) > 0)
        by = *forms::parse_number(*s);
    double value = forms::parse_number(input.value()).value_or(0) + direction * by;
    if (auto min = number_attribute(U"min"); min && value < *min) value = *min;
    if (auto max = number_attribute(U"max"); max && value > *max) value = *max;
    char buffer[40];
    for (int precision = 1; precision <= 17; precision++) {
        std::snprintf(buffer, sizeof buffer, "%.*g", precision, value);
        if (std::strtod(buffer, nullptr) == value) break;
    }
    std::u32string text(buffer, buffer + std::char_traits<char>::length(buffer));
    input.set_text_by_user(text);
    input.selection = {text.size(), text.size()};
}

}  // namespace

std::u32string selected_text(const forms::TextControl& control) {
    return control.text().substr(control.selection.start(), control.selection.end() - control.selection.start());
}

void select_word(forms::TextControl& control, size_t offset) {
    const std::u32string& text = control.text();
    size_t start = offset, end = offset;
    if (offset < text.size() && is_word_char(text[offset])) {
        while (start > 0 && is_word_char(text[start - 1])) start--;
        while (end < text.size() && is_word_char(text[end])) end++;
    } else if (offset < text.size()) {
        end = offset + 1;
    }
    control.selection = {start, end};
}

void insert_text(forms::TextControl& control, std::u32string text) {
    if (!editable(control)) return;
    if (control.single_line()) std::erase_if(text, [](char32_t c) { return c == '\n' || c == '\r'; });
    if (auto* input = dynamic_cast<forms::InputElement*>(&control); input && input->type() == forms::InputType::Number)
        std::erase_if(text, [](char32_t c) { return std::u32string_view(U"0123456789.Ee-+").find(c) == std::u32string_view::npos; });
    size_t start = control.selection.start(), end = control.selection.end();
    if (auto max = max_length(control)) {
        size_t kept = control.text().size() - (end - start);
        size_t room = static_cast<size_t>(*max) > kept ? *max - kept : 0;
        if (text.size() > room) text.resize(room);
    }
    if (text.empty() && start == end) return;
    replace(control, start, end, text);
}

bool run_command(forms::TextControl& control, std::string_view command, const Geometry& geometry) {
    const std::u32string& text = control.text();
    forms::Selection& sel = control.selection;
    size_t length = text.size();

    // The ...AndModifySelection: variants move the focus end only.
    bool extend = false;
    std::string_view base = command;
    if (constexpr std::string_view suffix = "AndModifySelection:"; base.ends_with(suffix)) {
        extend = true;
        base = base.substr(0, base.size() - suffix.size());
    } else if (base.ends_with(":")) {
        base.remove_suffix(1);
    }

    auto line_edge = [&](size_t from, bool end) -> size_t {
        if (control.single_line()) return end ? length : 0;
        double x, y, h;
        geometry.caret(from, x, y, h);
        return geometry.offset_at(end ? std::numeric_limits<double>::max() / 4 : -1e9, y + h / 2);
    };
    auto vertical = [&](size_t from, int direction) -> size_t {
        if (control.single_line()) return direction < 0 ? 0 : length;
        double x, y, h;
        geometry.caret(from, x, y, h);
        double target = direction < 0 ? y - h / 2 : y + h * 1.5;
        size_t to = geometry.offset_at(x, target);
        // Already on the first or last line: to the start or end.
        if (to == from || (direction < 0 && to > from) || (direction > 0 && to < from)) return direction < 0 ? 0 : length;
        return to;
    };

    // Moves the caret, or with extend the selection's focus.
    auto move = [&](size_t to) {
        sel.focus = to;
        if (!extend) sel.anchor = to;
        return true;
    };
    // Moving left or right first collapses a selection to that side.
    auto collapse_or = [&](bool left, size_t to) {
        if (!extend && !sel.collapsed()) return move(left ? sel.start() : sel.end());
        return move(to);
    };

    size_t focus = sel.focus;
    if (base == "moveLeft" || base == "moveBackward") return collapse_or(true, focus > 0 ? focus - 1 : 0);
    if (base == "moveRight" || base == "moveForward") return collapse_or(false, std::min(length, focus + 1));
    if (base == "moveWordLeft" || base == "moveWordBackward") return move(word_left(text, focus));
    if (base == "moveWordRight" || base == "moveWordForward") return move(word_right(text, focus));
    if (base == "moveToBeginningOfLine" || base == "moveToLeftEndOfLine" || base == "moveToBeginningOfParagraph")
        return move(line_edge(focus, false));
    if (base == "moveToEndOfLine" || base == "moveToRightEndOfLine" || base == "moveToEndOfParagraph")
        return move(line_edge(focus, true));
    if (base == "moveToBeginningOfDocument" || base == "scrollToBeginningOfDocument") return move(0);
    if (base == "moveToEndOfDocument" || base == "scrollToEndOfDocument") return move(length);
    if (base == "moveUp" || base == "moveParagraphBackward") {
        if (auto* input = dynamic_cast<forms::InputElement*>(&control);
            input && input->type() == forms::InputType::Number && !extend) {
            if (editable(control)) step(*input, 1);
            return true;
        }
        return move(vertical(focus, -1));
    }
    if (base == "moveDown" || base == "moveParagraphForward") {
        if (auto* input = dynamic_cast<forms::InputElement*>(&control);
            input && input->type() == forms::InputType::Number && !extend) {
            if (editable(control)) step(*input, -1);
            return true;
        }
        return move(vertical(focus, 1));
    }
    if (command == "selectAll:") {
        sel = {0, length};
        return true;
    }

    // Deleting: the selection if there is one, else the given range.
    auto delete_to = [&](size_t to) {
        if (!sel.collapsed())
            delete_range(control, sel.start(), sel.end());
        else
            delete_range(control, std::min(to, focus), std::max(to, focus));
        return true;
    };
    if (command == "deleteBackward:" || command == "deleteBackwardByDecomposingPreviousCharacter:")
        return delete_to(focus > 0 ? focus - 1 : 0);
    if (command == "deleteForward:") return delete_to(std::min(length, focus + 1));
    if (command == "deleteWordBackward:") return delete_to(word_left(text, focus));
    if (command == "deleteWordForward:") return delete_to(word_right(text, focus));
    if (command == "deleteToBeginningOfLine:" || command == "deleteToBeginningOfParagraph:")
        return delete_to(line_edge(focus, false));
    if (command == "deleteToEndOfLine:" || command == "deleteToEndOfParagraph:") return delete_to(line_edge(focus, true));
    if (!control.single_line() &&
        (command == "insertNewline:" || command == "insertLineBreak:" || command == "insertNewlineIgnoringFieldEditor:")) {
        insert_text(control, U"\n");
        return true;
    }
    return false;
}

}  // namespace editing
