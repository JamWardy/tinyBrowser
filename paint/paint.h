#pragma once

#include "layout/box.h"
#include "paint/display_list.h"

namespace paint {

// The display list for a laid-out box tree, in the order to draw it, on
// a canvas at least the viewport's size.
DisplayList paint_tree(const layout::BlockBox& root, double viewport_width, double viewport_height);

}  // namespace paint
