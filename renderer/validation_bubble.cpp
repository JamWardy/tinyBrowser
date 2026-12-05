#include "renderer/validation_bubble.h"

#include <cmath>

#include "platform/platform.h"

namespace renderer {

void ValidationBubble::paint(const layout::BlockBox& box, paint::DisplayList& list) const {
    paint::FontId font = platform::font_for({{U"system-ui", true}}, 13, 400, false);
    paint::FontId bold = platform::font_for({{U"system-ui", true}}, 13, 700, false);
    const auto& m = platform::font_metrics(font);
    double text_width = platform::text_width(font, message);
    paint::Rect at = layout::page_rect(box);
    paint::Rect rect{at.x, at.y + box.height + 6, text_width + 46, std::ceil(m.ascent + m.descent) + 20};
    css::Rgba border{0xC4, 0xC4, 0xC4, 1};
    list.push_back(paint::FillRect{rect, css::Rgba{255, 255, 255, 1}, {4, 4, 4, 4}});
    list.push_back(paint::DrawBorder{
        rect, {1, 1, 1, 1}, {border, border, border, border},
        {css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid},
        {4, 4, 4, 4}});
    double baseline = rect.y + 10 + m.ascent;
    paint::Rect sign{rect.x + 10, rect.y + (rect.height - 16) / 2, 16, 16};
    list.push_back(paint::FillRect{sign, css::Rgba{0xF2, 0x99, 0x00, 1}, {3, 3, 3, 3}});
    double mark = platform::text_width(bold, U"!");
    list.push_back(paint::DrawText{sign.x + (16 - mark) / 2, baseline, U"!", bold, css::Rgba{255, 255, 255, 1}});
    list.push_back(paint::DrawText{rect.x + 34, baseline, message, font, css::Rgba{0, 0, 0, 1}});
}

}  // namespace renderer
