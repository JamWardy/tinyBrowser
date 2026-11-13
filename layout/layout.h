#pragma once

#include "layout/box.h"

namespace layout {

// Lays the box tree out at this width, setting every box's position and
// size and its lines.
void layout_tree(BlockBox& root, double width);

// The link at a point on the page, if any.
const dom::Element* link_at(const BlockBox& root, double x, double y);

}  // namespace layout
