#pragma once

// Typing in a text control: inserting text and Cocoa's standard editing
// commands, on the control's text and selection, as Blink's editing
// commands do.

#include <functional>
#include <string>
#include <string_view>

#include "forms/elements.h"

namespace editing {

// Where things are in the control's laid-out inner editor, in page
// coordinates, for the commands that move by lines.
struct Geometry {
    // The caret's left and top, and its height, for an offset.
    std::function<void(size_t offset, double& x, double& y, double& height)> caret;
    std::function<size_t(double x, double y)> offset_at;
};

// Replaces the selection with text, as typing or pasting does: newlines
// dropped in a single-line field, only number characters in a number
// field, and no more than maxlength allows.
void insert_text(forms::TextControl& control, std::u32string text);

// Runs one of Cocoa's editing commands, such as "moveLeft:" or
// "deleteWordBackward:". False if it isn't one.
bool run_command(forms::TextControl& control, std::string_view command, const Geometry& geometry);

std::u32string selected_text(const forms::TextControl& control);

// The word around an offset, for a double click.
void select_word(forms::TextControl& control, size_t offset);

}  // namespace editing
