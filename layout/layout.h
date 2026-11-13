#pragma once

#include "layout/box.h"

namespace layout {

// Lays the box tree out for a viewport, setting every box's position,
// size and lines, in page coordinates.
void layout_tree(BlockBox& root, double viewport_width, double viewport_height);

// The link at a point on the page, if any.
const dom::Element* link_at(const BlockBox& root, double x, double y);

}  // namespace layout
