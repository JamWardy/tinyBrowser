#pragma once

#include "layout/box.h"
#include "paint/display_list.h"

namespace paint {

// The display list for a laid-out box tree, in the order to draw it.
DisplayList paint_tree(const layout::BlockBox& root);

}  // namespace paint
