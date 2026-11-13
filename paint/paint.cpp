#include "paint/paint.h"

#include "platform/platform.h"

namespace paint {

namespace {

constexpr Colour kText = {0, 0, 0};
// The Rendering section's :link colour.
constexpr Colour kLink = {0x00, 0x00, 0xEE};

void paint_block(const layout::BlockBox& box, DisplayList& list) {
    for (const auto& child : box.children) paint_block(*child, list);
    const auto& metrics = platform::font_metrics();
    for (const layout::Line& line : box.lines) {
        for (const layout::TextFragment& fragment : line.fragments) {
            Colour colour = fragment.link ? kLink : kText;
            list.push_back(DrawText{fragment.x, line.baseline, fragment.text, colour});
            if (fragment.link)
                list.push_back(FillRect{fragment.x, line.baseline + metrics.underline_position, fragment.width,
                                        metrics.underline_thickness, colour});
        }
    }
}

}  // namespace

DisplayList paint_tree(const layout::BlockBox& root) {
    DisplayList list;
    paint_block(root, list);
    return list;
}

}  // namespace paint
