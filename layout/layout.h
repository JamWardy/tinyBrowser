#pragma once

#include "layout/box.h"

namespace layout {

// Lays the box tree out for a viewport, setting every box's position,
// size and lines, in page coordinates.
void layout_tree(BlockBox& root, double viewport_width, double viewport_height);

// The node at a point on the page: the deepest element or text node
// drawn there, if any.
const dom::Node* node_at(const BlockBox& root, double x, double y);

// The box an element generates, if it makes a block box.
const BlockBox* box_for(const BlockBox& root, const dom::Element& element);

// In a text control's inner editor box, laid out: where the caret goes
// for an offset into its text, and the offset nearest a point.
struct CaretRect {
    double x, y, height;
};
CaretRect caret_rect(const BlockBox& editor, size_t offset);
size_t offset_at(const BlockBox& editor, double x, double y);
// The rectangles a selection covers, a line each.
std::vector<paint::Rect> selection_rects(const BlockBox& editor, size_t start, size_t end);

}  // namespace layout
