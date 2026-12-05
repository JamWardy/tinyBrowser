#pragma once

// A select's drop-down list, which the renderer paints over the page.

#include <optional>
#include <string>
#include <vector>

#include "forms/elements.h"
#include "layout/box.h"
#include "paint/display_list.h"

namespace renderer {

struct PopupRow {
    forms::OptionElement* option;  // null for an optgroup's label
    std::u32string label;
    bool disabled;
    bool indented;
};

struct SelectPopup {
    forms::SelectElement* select;
    std::vector<PopupRow> rows;
    size_t highlighted = 0;
    // Where it was last painted.
    paint::Rect rect{};
    double row_height = 0;

    // Null if the select has no options or groups to list.
    static std::optional<SelectPopup> open(forms::SelectElement& select);

    // The row at a point, if it's an option that can be chosen.
    std::optional<size_t> row_at(double x, double y) const;
    // Selects the row's option, as the user; true if the selection
    // changed.
    bool choose(size_t row);
    // Moves the highlight to the next option that can be chosen.
    void step_highlight(int direction);

    // Under the select's box (or above if there's no room below in the
    // view), in the select's font.
    void paint(const layout::BlockBox& box, double view_top, double view_height, paint::DisplayList& list);
};

// A closed select's arrow keys choose the option before or after: true
// if one was chosen.
bool step_select(forms::SelectElement& select, int direction);

}  // namespace renderer
