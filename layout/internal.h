#pragma once

// What layout.cpp and flex.cpp share; not for the rest of tinybrowser.

#include <optional>

#include "layout/box.h"

namespace layout::internal {

// Collapsing margins add up as the largest positive one plus the most
// negative one.
struct CollapsedMargin {
    double positive = 0, negative = 0;
    void add(double m) {
        if (m > 0) positive = std::max(positive, m);
        else negative = std::min(negative, m);
    }
    void add(const CollapsedMargin& m) {
        positive = std::max(positive, m.positive);
        negative = std::min(negative, m.negative);
    }
    double value() const { return positive + negative; }
};

struct BlockResult {
    CollapsedMargin top, bottom;
    bool collapses_through = false;  // an empty block, its margins all one
};

// A border-box width or height decided by the caller, as flex layout
// decides its items'.
struct SizeOverride {
    std::optional<double> width, height;
    // The height property ignored, as a table cell's first pass is.
    bool ignore_height = false;
    bool operator==(const SizeOverride&) const = default;
};

// The layout cache (DESIGN.md, "The layout cache"): a box's results by
// the inputs it was laid out with, as LayoutNG keeps LayoutResults by
// their ConstraintSpace.
struct LayoutKey {
    double cb_width;
    std::optional<double> cb_height;
    bool new_context;
    std::optional<SizeOverride> size;
    bool operator==(const LayoutKey&) const = default;
};
// Where a box put one it places, and the inputs that one was laid out
// with.
struct Placement {
    BlockBox* box;
    double x, y;
    std::optional<LayoutKey> key;
};
struct LayoutEntry {
    LayoutKey key;
    BlockResult result;
    double width, height;
    Edges margin, border, padding;
    std::vector<Line> lines;
    std::vector<InlinePiece> inline_pieces;
    std::optional<Marker> marker;
    std::optional<double> own_baseline;
    std::vector<Placement> placed;
};
struct LayoutCache {
    // Most recent first.
    std::vector<LayoutEntry> entries;
    // What the box's fields hold now, and with which result.
    std::optional<LayoutKey> current;
    BlockResult current_result;
    std::optional<std::pair<double, double>> intrinsic[2];  // by use_width: min and max
};

// Lays a block out, its children placed relative to its border box.
BlockResult layout_block(BlockBox& box, double cb_width, std::optional<double> cb_height, bool new_context,
                         const SizeOverride* size = nullptr);

// Border-box widths: the narrowest without overflowing (min-content)
// and the widest it would take (max-content). A width property counts
// unless asked not to, as flex items' content-based minimums ask.
struct Intrinsic {
    double min, max;
};
Intrinsic intrinsic_widths(const BlockBox& box, bool use_width = true);

paint::FontId font_of(const css::ComputedStyle& s);
// The height a line of this style's text takes.
double line_height_of(const css::ComputedStyle& s);

// From the box's border box top, if it has a line anywhere.
std::optional<double> first_baseline(const BlockBox& box);

// A width given as min-content, max-content or fit-content, as a border
// box (CSS Sizing 3 section 3.2), fit-content filling what's available;
// nullopt for any other value.
template <typename V>
std::optional<double> intrinsic_width(const BlockBox& box, const V& v, double available) {
    if (!css::is_intrinsic(v)) return std::nullopt;
    Intrinsic in = intrinsic_widths(box, false);
    if (std::holds_alternative<css::MinContent>(v)) return in.min;
    if (std::holds_alternative<css::MaxContent>(v)) return in.max;
    return std::min(std::max(in.min, available), in.max);
}

void set_edges(BlockBox& box, double cb_width);
// CSS 2.1 section 10.3.3's widths and margins; with a content width
// given, only the margins are solved.
void solve_width(BlockBox& box, double cb_width, std::optional<double> forced_width);
double resolve(const css::LengthPercentage& v, double basis);
std::optional<double> resolve(const css::LengthPercentageAuto& v, std::optional<double> basis);
std::optional<double> resolve(const css::MaxSize& v, std::optional<double> basis);

inline bool is_flex_container(const BlockBox& box) {
    return box.style->display == css::Display::Flex || box.style->display == css::Display::InlineFlex;
}
inline bool is_grid_container(const BlockBox& box) {
    return box.style->display == css::Display::Grid || box.style->display == css::Display::InlineGrid;
}
// An inline-level box that lays out as a block: inline-block,
// inline-flex or inline-grid.
inline bool is_atomic_inline(const BlockBox& box) {
    auto d = box.style->display;
    return d == css::Display::InlineBlock || d == css::Display::InlineFlex || d == css::Display::InlineGrid;
}

// Replaced elements (replaced.cpp): an img showing its image.
bool is_replaced(const BlockBox& box);
BlockResult layout_replaced(BlockBox& box, double cb_width, std::optional<double> cb_height, const SizeOverride* size);
Intrinsic replaced_intrinsic_widths(const BlockBox& box, bool use_width);

// Flex layout (flex.cpp): places the container's items relative to its
// border box, and gives its content height.
double layout_flex(BlockBox& container, double content_width, std::optional<double> content_height);
// The container's content widths, without its own padding and border.
Intrinsic flex_intrinsic_widths(const BlockBox& container);

// Table layout (table.cpp): lays out a table wrapper box and all in it,
// giving its size and margins.
BlockResult layout_table(BlockBox& wrapper, double cb_width, std::optional<double> cb_height,
                         const SizeOverride* size);
// A table wrapper box's border-box widths.
Intrinsic table_intrinsic_widths(const BlockBox& wrapper);

// Positioning (positioned.cpp), after normal flow: relative and sticky
// offsets, and absolutely positioned boxes laid out and placed.
void position_boxes(BlockBox& root, double viewport_width, double viewport_height);

// Grid layout (grid.cpp), likewise.
double layout_grid(BlockBox& container, double content_width, std::optional<double> content_height);
Intrinsic grid_intrinsic_widths(const BlockBox& container);

}  // namespace layout::internal
