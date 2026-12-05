#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "css/cascade.h"
#include "css/style.h"
#include "css/style_engine.h"
#include "dom/node.h"
#include "paint/display_list.h"

namespace layout {

struct BlockBox;
namespace internal {
struct LayoutCache;
}

// A text-decoration line set on an element and drawn on the text inside
// it, as CSS Text Decoration 3 propagates it.
struct Decoration {
    unsigned lines;  // css::kUnderline and the rest
    css::Rgba colour;
    // The decorating box's text-underline-offset, nullopt for auto.
    std::optional<double> underline_offset;
    bool operator==(const Decoration&) const = default;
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
    const dom::Text* node = nullptr;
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

// An absolutely positioned box among inline content, taking no room:
// where it is decides its static position.
struct OutOfFlow {
    BlockBox* box;
};

using InlineItem = std::variant<TextRun, LineBreak, InlineStart, InlineEnd, Atomic, OutOfFlow>;

struct TextFragment {
    double x, width;
    std::u32string text;
    paint::FontId font;
    const TextRun* run;
    size_t start;  // where its text starts in the run's
};

struct Line {
    double top = 0, height = 0, baseline = 0;
    // The part of its block's text it holds, as offsets into its runs'
    // text: what a text control's caret is placed by, as its inner
    // editor has one run.
    size_t text_start = 0, text_end = 0;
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
    // A pseudo-element's box: its element is its originating element.
    enum class Pseudo { None, Backdrop, Before, After };
    Pseudo pseudo = Pseudo::None;
    const css::ComputedStyle* style = nullptr;
    std::unique_ptr<css::ComputedStyle> own_style;  // an anonymous box's

    std::vector<std::unique_ptr<BlockBox>> children;
    std::vector<InlineItem> inline_content;
    std::vector<std::unique_ptr<InlineBox>> inline_boxes;
    std::vector<std::unique_ptr<BlockBox>> atomic_boxes;
    std::vector<Decoration> decorations;  // passed on to its text
    int list_ordinal = 0;                 // a list item's number
    // The icon a broken img's fallback shows, drawn as a control is.
    bool broken_image_icon = false;
    // An outermost svg's shapes, in order, with their styles (svg.cpp).
    struct SvgShape {
        const dom::Element* element;
        const css::ComputedStyle* style;
    };
    std::vector<SvgShape> svg_shapes;

    // What it was built in, so a later build can keep it: the
    // decorations and link from its ancestors (DESIGN.md, "Keeping the
    // box tree").
    std::vector<Decoration> inherited_decorations;
    const dom::Element* link = nullptr;
    // The box its position is relative to: its parent, the block whose
    // line holds it, or a table's grid box for a column. Null for the
    // root.
    BlockBox* parent = nullptr;
    // Layout's results for it, kept while the box is (internal.h).
    mutable std::shared_ptr<internal::LayoutCache> layout_cache;

    // Set by layout: the border box, relative to its parent box's, the
    // used margins, borders and padding, the lines if it holds inline
    // content, and a list item's marker, relative to its border box.
    double x = 0, y = 0, width = 0, height = 0;
    Edges margin{}, border{}, padding{};
    std::vector<Line> lines;
    std::vector<InlinePiece> inline_pieces;  // on its lines
    std::optional<Marker> marker;
    // Absolutely positioned: where its margin box's top left would have
    // been in flow, relative to its parent box, which its laying out sets
    // (CSS Positioned Layout 3 section 3.5.3).
    double static_x = 0, static_y = 0;
    // Relatively positioned: how far it's moved from where layout put it,
    // which paint and hit testing add to its position.
    double offset_x = 0, offset_y = 0;
    // Sticky against the viewport: what the window needs to place it as
    // the page scrolls (paint/display_list.h).
    std::optional<paint::Sticky> sticky;

    // A first baseline, from the border box's top, where it isn't its
    // first child's: a grid's first row's, or a table's first row's
    // rather than its caption's.
    std::optional<double> own_baseline;

    // What the box is in a table, for the boxes CSS Tables 3 makes; absent
    // for any other box.
    struct TableWrapper {};
    struct TableGrid {
        // Its columns and column groups, which aren't in the flow of its
        // rows.
        std::vector<std::unique_ptr<BlockBox>> columns;
        // The style table layout started from, as collapsing borders
        // changes it, so laying out again starts afresh.
        std::unique_ptr<css::ComputedStyle> saved_style;
    };
    struct TableRowGroup {};
    struct TableRow {};
    struct TableCell {
        // What painting it needs, set by table layout: the backgrounds of
        // its column group, column, row group and row, drawn beneath its
        // own (CSS Tables 3 section 5.3.2); whether it's hidden as empty;
        // and, in collapsed-borders mode, which of its sides are on the
        // table's edge, where its border is drawn at twice its used width
        // (section 5.3.3.1).
        struct Paint {
            std::vector<css::Rgba> layers;
            bool hidden_empty = false;
            bool collapsed = false;
            std::array<bool, 4> table_edge{};
        };
        std::optional<Paint> paint;
        // As the grid's: the style before collapsing borders changed it.
        std::unique_ptr<css::ComputedStyle> saved_style;
    };
    struct TableColumnGroup {};
    struct TableColumn {};
    struct TableCaption {};
    using TablePart = std::variant<TableWrapper, TableGrid, TableRowGroup, TableRow, TableCell, TableColumnGroup,
                                   TableColumn, TableCaption>;
    std::optional<TablePart> table;

    // The table part if it's a T, else null.
    template <typename T>
    T* table_part() {
        return table ? std::get_if<T>(&*table) : nullptr;
    }
    template <typename T>
    const T* table_part() const {
        return table ? std::get_if<T>(&*table) : nullptr;
    }

    bool is_anonymous() const { return element == nullptr; }
    // Drawn over the page: an element in the top layer, or its ::backdrop.
    bool in_top_layer() const {
        return pseudo == Pseudo::Backdrop || (element && element->document().in_top_layer(*element));
    }
    // Absolutely or fixed positioned: out of the flow, laid out against
    // its containing block after it.
    bool is_out_of_flow() const {
        return style->position == css::Position::Absolute || style->position == css::Position::Fixed;
    }
    double content_width() const {
        return width - border[css::kLeft] - padding[css::kLeft] - border[css::kRight] - padding[css::kRight];
    }
};

// The box tree for a document with its computed styles: the document
// element's block, or null if it makes no box. Boxes of the old tree
// whose elements' reattach flags are clear are kept; the flags are
// cleared after.
// The text each element's ::before and ::after show, their counters
// and attr()s worked out, kept from one build to the next so a change
// rebuilds the element's boxes.
struct GeneratedText {
    std::optional<std::u32string> before, after;
    bool operator==(const GeneratedText&) const = default;
};
using GeneratedTexts = std::unordered_map<const dom::Element*, GeneratedText>;

// Each element in the top layer has its boxes beside the root
// element's, last in the root box's children, after its ::backdrop's
// (CSS Positioned Layout 4 section 3). An element's ::before and
// ::after are its first and last children (CSS Pseudo-Elements 4
// section 4).
std::unique_ptr<BlockBox> build_box_tree(dom::Document& document, const css::StyleMap& styles,
                                         const css::PseudoStyles& pseudo, std::unique_ptr<BlockBox> old,
                                         GeneratedTexts& generated);

// Its border box on the page: its position added to its parents', with
// relative offsets, as if the page weren't scrolled.
paint::Rect page_rect(const BlockBox& box);

}  // namespace layout
