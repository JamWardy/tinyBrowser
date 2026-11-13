#pragma once

#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "dom/node.h"

namespace layout {

// What CSS will compute, for now from the HTML spec's Rendering
// section only.
enum class Display { None, Block, Inline };
Display display_of(const dom::Element& element);

// A piece of a block's inline content: text from one text node, with
// what it needs from its ancestors.
struct TextRun {
    std::u32string text;
    // white-space: pre, from pre, listing, plaintext or xmp.
    bool preserve_whitespace = false;
    // The a or area with an href it's in, if any.
    const dom::Element* link = nullptr;
};

// A <br>.
struct LineBreak {};

using InlineItem = std::variant<TextRun, LineBreak>;

// A piece of a line, positioned.
struct TextFragment {
    double x = 0;
    double width = 0;
    std::u32string text;
    const dom::Element* link = nullptr;
};

struct Line {
    double top = 0;
    double height = 0;
    double baseline = 0;
    std::vector<TextFragment> fragments;
};

// A block box: an element's, or an anonymous one around inline content
// beside blocks. It holds blocks or inline content, never both, as CSS
// 2.1 section 9.2.1.1 makes it.
struct BlockBox {
    const dom::Element* element = nullptr;  // null when anonymous
    std::vector<std::unique_ptr<BlockBox>> children;
    std::vector<InlineItem> inline_content;

    // Set by layout: the box's position and size, and its lines if it
    // holds inline content. What Chromium keeps apart as the fragment
    // tree.
    double x = 0, y = 0, width = 0, height = 0;
    std::vector<Line> lines;
};

// The box tree for a document: the document element's block, or null if
// it has none.
std::unique_ptr<BlockBox> build_box_tree(const dom::Document& document);

}  // namespace layout
