// The display list, in CSS 2.1's painting order (Appendix E) for blocks
// in normal flow: each block's background and border, its list marker,
// its children, then its inline content.

#include "paint/paint.h"

#include <algorithm>

#include "platform/platform.h"

namespace paint {

namespace {

using layout::BlockBox;

Radii radii_of(const css::ComputedStyle& s, double width, double height) {
    Radii r;
    for (int i = 0; i < 4; i++) {
        if (auto* px = std::get_if<css::Px>(&s.border_radius[i]))
            r[i] = px->v;
        else  // a percentage, of the smaller side as its one radius
            r[i] = std::get<css::Percent>(s.border_radius[i]).v * std::min(width, height) / 100;
    }
    return r;
}

bool visible(const css::Rgba& c) { return c.a > 0; }

void paint_background_and_border(const css::ComputedStyle& s, Rect rect, std::array<double, 4> widths,
                                 bool draw_background, DisplayList& list) {
    Radii radii = radii_of(s, rect.width, rect.height);
    if (draw_background && visible(s.background_color)) list.push_back(FillRect{rect, s.background_color, radii});
    if (std::any_of(widths.begin(), widths.end(), [](double w) { return w > 0; }))
        list.push_back(DrawBorder{rect, widths, s.border_color, s.border_style, radii});
}

void paint_decorations(const layout::TextFragment& f, double baseline, DisplayList& list) {
    const auto& m = platform::font_metrics(f.font);
    for (const auto& d : f.run->decorations) {
        double thickness = std::max(1.0, m.underline_thickness);
        if (d.lines & css::kUnderline)
            list.push_back(FillRect{{f.x, baseline + m.underline_position, f.width, thickness}, d.colour});
        if (d.lines & css::kOverline)
            list.push_back(FillRect{{f.x, baseline - m.ascent, f.width, thickness}, d.colour});
        if (d.lines & css::kLineThrough)
            list.push_back(FillRect{{f.x, baseline - m.x_height / 2, f.width, thickness}, d.colour});
    }
}

// A table cell: the backgrounds of its column group, column, row group
// and row beneath its own, then its border, which in collapsed-borders
// mode is drawn at twice its used width on the table's edge (CSS Tables
// 3 sections 5.3.2 and 5.3.3.1).
void paint_cell(const BlockBox& box, DisplayList& list) {
    const auto& paint = *box.cell_paint;
    if (paint.hidden_empty) return;
    const auto& s = *box.style;
    Rect rect{box.x, box.y, box.width, box.height};
    if (!paint.collapsed) {
        for (const auto& layer : paint.layers)
            if (visible(layer)) list.push_back(FillRect{rect, layer, radii_of(s, rect.width, rect.height)});
        paint_background_and_border(s, rect, box.border, true, list);
        return;
    }
    for (const auto& layer : paint.layers)
        if (visible(layer)) list.push_back(FillRect{rect, layer});
    if (visible(s.background_color)) list.push_back(FillRect{rect, s.background_color});
    std::array<double, 4> widths = box.border;
    Rect border = rect;
    for (int side = 0; side < 4; side++) {
        if (!paint.table_edge[side]) continue;
        // The half outside the cell, in the table's border area.
        double outer = widths[side];
        widths[side] *= 2;
        if (side == css::kTop) { border.y -= outer; border.height += outer; }
        if (side == css::kBottom) border.height += outer;
        if (side == css::kLeft) { border.x -= outer; border.width += outer; }
        if (side == css::kRight) border.width += outer;
    }
    if (std::any_of(widths.begin(), widths.end(), [](double w) { return w > 0; }))
        list.push_back(DrawBorder{border, widths, s.border_color, s.border_style, {}});
}

void paint_block(const BlockBox& box, const BlockBox* skip_background, DisplayList& list) {
    const auto& s = *box.style;
    bool group = s.opacity < 1;
    if (group) list.push_back(BeginOpacity{s.opacity});

    using Role = BlockBox::TableRole;
    if (box.cell_paint) {
        paint_cell(box, list);
    } else if (!box.is_anonymous() && box.table_role != Role::Row && box.table_role != Role::RowGroup) {
        // Rows and row groups paint nothing of their own: their cells
        // paint their backgrounds (CSS Tables 3 section 5.3.2).
        paint_background_and_border(s, {box.x, box.y, box.width, box.height}, box.border, &box != skip_background,
                                    list);
    }
    if (box.marker)
        list.push_back(DrawText{box.marker->x, box.marker->baseline, box.marker->text, box.marker->font,
                                box.marker->colour});

    for (const auto& child : box.children) paint_block(*child, skip_background, list);

    for (const auto& piece : box.inline_pieces) {
        std::array<double, 4> widths = piece.box->style->border_width;
        if (!piece.start_edge) widths[css::kLeft] = 0;
        if (!piece.end_edge) widths[css::kRight] = 0;
        paint_background_and_border(*piece.box->style, piece.rect, widths, true, list);
    }
    for (const auto& line : box.lines) {
        for (const auto& f : line.fragments) {
            list.push_back(DrawText{f.x, line.baseline, f.text, f.font, f.run->style->color});
            paint_decorations(f, line.baseline, list);
        }
        for (const BlockBox* atomic : line.atomics) paint_block(*atomic, skip_background, list);
    }
    if (group) list.push_back(EndOpacity{});
}

const BlockBox* body_box(const BlockBox& root) {
    for (const auto& child : root.children)
        if (child->element && child->element->is_html(U"body")) return child.get();
    return nullptr;
}

}  // namespace

DisplayList paint_tree(const BlockBox& root, double viewport_width, double viewport_height) {
    DisplayList list;
    // The root's background covers the whole canvas, and if it has none,
    // the body's does instead (CSS Backgrounds 3, section 2.11.2).
    const BlockBox* source = &root;
    if (!visible(root.style->background_color) && root.element && root.element->is_html(U"html"))
        if (const BlockBox* body = body_box(root)) source = body;
    if (visible(source->style->background_color)) {
        double width = std::max(viewport_width, root.x + root.width + root.margin[css::kRight]);
        double height = std::max(viewport_height, root.y + root.height + root.margin[css::kBottom]);
        list.push_back(FillRect{{0, 0, width, height}, source->style->background_color});
    }
    paint_block(root, source, list);
    return list;
}

}  // namespace paint
