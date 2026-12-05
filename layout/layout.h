#pragma once

#include "layout/box.h"

namespace layout {

// Lays the box tree out for a viewport, setting every box's position,
// size and lines, in page coordinates.
void layout_tree(BlockBox& root, double viewport_width, double viewport_height);

// Each box a box holds: its children, or the atomic inlines and
// absolutely positioned boxes in its inline content.
template <typename F>
void for_each_child(const BlockBox& box, F f) {
    for (const auto& child : box.children) f(*child);
    for (const auto& item : box.inline_content) {
        if (auto* atomic = std::get_if<Atomic>(&item)) f(*atomic->box);
        if (auto* oof = std::get_if<OutOfFlow>(&item)) f(*oof->box);
    }
}

// Stacking (stacking.cpp): whether a box makes a stacking context, and
// whether it's a layer, painted by its stacking context rather than in
// flow: positioned, or a stacking context.
bool creates_stacking_context(const BlockBox& box);
bool is_layer(const BlockBox& box);
// Its z-index where that applies, else 0.
int stack_level(const BlockBox& box);
// Painted whole where it is in flow, as if it made a stacking context:
// an inline-block or the like, or a flex or grid item.
bool paints_atomically(const BlockBox& box);
// The layers a stacking context paints, by stack level, each level in
// tree order.
std::vector<const BlockBox*> layers_of(const BlockBox& context);
// A box's transform on the page, as a matrix (a, b, c, d, e, f: x' = a
// x + c y + e), its functions applied about its transform-origin (CSS
// Transforms 1 section 6); nullopt for none.
using Matrix = std::array<double, 6>;
std::optional<Matrix> transform_of(const BlockBox& box);
std::optional<Matrix> inverse(const Matrix& m);
// Its clip-path: inset() on the page, with its corners' radii.
std::optional<std::pair<paint::Rect, paint::Radii>> clip_path_of(const BlockBox& box);
// Whether a box's transform makes it the containing block of absolute
// and fixed boxes in it.
inline bool is_transformed(const BlockBox& box) { return !box.style->transform.empty(); }

// SVG (svg.cpp): an outermost svg is a replaced element, its shapes drawn
// in its content box through its viewBox (SVG 2 section 8.2).
bool is_svg_root(const dom::Element& e);
// Its user space to the page, for its content box; nullopt if its
// viewBox has a size of zero, which draws nothing.
std::optional<Matrix> svg_transform(const dom::Element& svg, paint::Rect content);
// The size percentages in it are of: its viewBox's, or its content box's.
std::pair<double, double> svg_viewport(const dom::Element& svg, paint::Rect content);
// Its natural ratio, from its viewBox.
std::optional<double> svg_ratio(const dom::Element& svg);
struct SvgRect {
    double x, y, width, height, rx, ry;
};
struct SvgLine {
    double x1, y1, x2, y2;
};
// A rect's geometry, nullopt if it isn't drawn; a line's.
std::optional<SvgRect> svg_rect(const dom::Element& rect, std::pair<double, double> viewport);
SvgLine svg_line(const dom::Element& line, std::pair<double, double> viewport);
double svg_stroke_width(const css::ComputedStyle& s, std::pair<double, double> viewport);

// The box a box's containing block comes from: its parent in flow; for
// an absolute one, the nearest positioned or transformed ancestor; for a
// fixed one, the nearest transformed one, or none, the viewport.
const BlockBox* containing_box(const BlockBox& box);
// Whether its overflow clips what's in it to its padding box.
bool clips(const BlockBox& box);

// The padding boxes that clip a layer painted in a stacking context,
// outermost first.
std::vector<paint::Rect> layer_clips(const BlockBox& layer, const BlockBox& context);

// How far down the page can be scrolled to: the bottom of every box that
// isn't fixed or clipped (CSS Overflow 3's scrollable overflow).
double document_height(const BlockBox& root);

// The node at a point on the page: the deepest element or text node
// drawn there, if any.
// The window's scroll position and height place fixed and sticky boxes.
const dom::Node* node_at(const BlockBox& root, double x, double y, double scroll_y, double viewport_height);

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
