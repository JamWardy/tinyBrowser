#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "css/cascade.h"
#include "css/style.h"
#include "dom/node.h"
#include "paint/display_list.h"

namespace layout {

struct BlockBox;

// A text-decoration line set on an element and drawn on the text inside
// it, as CSS Text Decoration 3 propagates it.
struct Decoration {
    unsigned lines;  // css::kUnderline and the rest
    css::Rgba colour;
};

// An inline element: its own margins, borders, padding and background
// are drawn on each line it covers.
struct InlineBox {
    const dom::Element* element;
    const css::ComputedStyle* style;
};

// An inline box's border box on one line, and whether that piece has its
// start or end edge: one broken across lines, or around a block, has
// each edge once.
struct InlinePiece {
    const InlineBox* box;
    paint::Rect rect;
    bool start_edge, end_edge;
};

// Text from one text node, with what it takes from its ancestors.
struct TextRun {
    std::u32string text;
    const css::ComputedStyle* style;
    const dom::Element* link;  // the a or area with an href it's in
    std::vector<Decoration> decorations;
};
struct LineBreak {
    const css::ComputedStyle* style;
};
// Where an inline element starts and ends, `edge` false where it was
// split around a block and goes on.
struct InlineStart {
    InlineBox* box;
    bool edge;
};
struct InlineEnd {
    InlineBox* box;
    bool edge;
};
// An inline-block or inline-flex, laid out as a block on the line.
struct Atomic {
    BlockBox* box;
};

using InlineItem = std::variant<TextRun, LineBreak, InlineStart, InlineEnd, Atomic>;

struct TextFragment {
    double x, width;
    std::u32string text;
    paint::FontId font;
    const TextRun* run;
};

struct Line {
    double top = 0, height = 0, baseline = 0;
    std::vector<TextFragment> fragments;
    std::vector<BlockBox*> atomics;
};

// Used values for each side, in pixels.
using Edges = std::array<double, 4>;

struct Marker {
    std::u32string text;
    paint::FontId font;
    double x = 0, baseline = 0;
    css::Rgba colour;
};

// A block box: an element's, or an anonymous one around inline content
// beside blocks. It holds blocks or inline content, never both, as CSS
// 2.1 section 9.2.1.1 makes it.
struct BlockBox {
    const dom::Element* element = nullptr;  // null when anonymous
    const css::ComputedStyle* style = nullptr;
    std::unique_ptr<css::ComputedStyle> own_style;  // an anonymous box's

    std::vector<std::unique_ptr<BlockBox>> children;
    std::vector<InlineItem> inline_content;
    std::vector<std::unique_ptr<InlineBox>> inline_boxes;
    std::vector<std::unique_ptr<BlockBox>> atomic_boxes;
    std::vector<Decoration> decorations;  // passed on to its text
    int list_ordinal = 0;                 // a list item's number

    // Set by layout, in page coordinates once it's done: the border box,
    // the used margins, borders and padding, the lines if it holds
    // inline content, and a list item's marker.
    double x = 0, y = 0, width = 0, height = 0;
    Edges margin{}, border{}, padding{};
    std::vector<Line> lines;
    std::vector<InlinePiece> inline_pieces;  // on its lines
    std::optional<Marker> marker;
    // A grid container's first baseline, from its border box's top: its
    // first row's, which needn't be its first child's.
    std::optional<double> grid_baseline;

    bool is_anonymous() const { return element == nullptr; }
    double content_width() const {
        return width - border[css::kLeft] - padding[css::kLeft] - border[css::kRight] - padding[css::kRight];
    }
};

// The box tree for a document with its computed styles: the document
// element's block, or null if it makes no box.
std::unique_ptr<BlockBox> build_box_tree(const dom::Document& document, const css::StyleMap& styles);

}  // namespace layout
