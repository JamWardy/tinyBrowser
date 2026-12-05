#pragma once

#include "layout/box.h"
#include "paint/display_list.h"

namespace paint {

// The focused text control's selection, to draw in its inner editor
// box: a highlight behind the text, or, if it's collapsed and the caret
// is in its on phase, the caret.
struct EditingPaint {
    const layout::BlockBox* editor;
    size_t start, end;
    bool caret_on;
};

// The display list for a laid-out box tree, in the order to draw it, on
// a canvas at least the viewport's size.
// One box and what's in it, as the page paints them, for a drag image.
DisplayList paint_box(const layout::BlockBox& box);

DisplayList paint_tree(const layout::BlockBox& root, double viewport_width, double viewport_height,
                       const EditingPaint* editing = nullptr);

}  // namespace paint
