#include "fonts/font_faces.h"
#include "renderer/select_popup.h"

#include <algorithm>
#include <cmath>

#include "platform/platform.h"

namespace renderer {

namespace {

const css::Rgba kHighlight{0xB4, 0xD7, 0xFF, 1};
const css::Rgba kGrey{0x76, 0x76, 0x76, 1};

}  // namespace

std::optional<SelectPopup> SelectPopup::open(forms::SelectElement& select) {
    SelectPopup popup{&select, {}};
    for (dom::Node* child : select.children()) {
        if (auto* option = dynamic_cast<forms::OptionElement*>(child)) {
            popup.rows.push_back({option, option->label(), option->disabled(), false});
        } else if (dom::Element* group = child->as_element(); group && group->is_html(U"optgroup")) {
            popup.rows.push_back({nullptr, group->attribute(U"label").value_or(U""), true, false});
            for (dom::Node* grandchild : group->children())
                if (auto* option = dynamic_cast<forms::OptionElement*>(grandchild))
                    popup.rows.push_back({option, option->label(), option->disabled(), true});
        }
    }
    if (popup.rows.empty()) return std::nullopt;
    for (size_t i = 0; i < popup.rows.size(); i++)
        if (popup.rows[i].option && popup.rows[i].option == select.selected_option()) popup.highlighted = i;
    return popup;
}

std::optional<size_t> SelectPopup::row_at(double x, double y) const {
    const paint::Rect& r = rect;
    if (x < r.x || x >= r.x + r.width || y < r.y || y >= r.y + r.height) return std::nullopt;
    size_t row = static_cast<size_t>((y - r.y - 1) / row_height);
    if (row >= rows.size() || !rows[row].option || rows[row].disabled) return std::nullopt;
    return row;
}

bool SelectPopup::choose(size_t row) {
    forms::OptionElement* before = select->selected_option();
    select->select_by_user(rows[row].option);
    select->user_validity = true;
    return select->selected_option() != before;
}

void SelectPopup::step_highlight(int direction) {
    for (long i = static_cast<long>(highlighted) + direction; i >= 0 && i < static_cast<long>(rows.size());
         i += direction) {
        if (rows[i].option && !rows[i].disabled) {
            highlighted = i;
            break;
        }
    }
}

void SelectPopup::paint(const layout::BlockBox& box, double view_top, double view_height, paint::DisplayList& list) {
    const css::ComputedStyle& s = *box.style;
    paint::FontId font = fonts::font_of(s);
    css::ComputedStyle bold_style = s;
    bold_style.font_weight = 700;
    paint::FontId bold = fonts::font_of(bold_style);
    const auto& m = platform::font_metrics(font);
    row_height = std::ceil(m.ascent + m.descent + m.line_gap) + 4;
    double widest = 0;
    for (const PopupRow& row : rows)
        widest = std::max(widest, platform::text_width(row.option ? font : bold, row.label) + (row.indented ? 22 : 12));
    double width = std::max(box.width, widest + 12);
    double height = row_height * rows.size() + 2;
    paint::Rect at = layout::page_rect(box);
    double top = at.y + box.height;
    if (top + height > view_top + view_height && at.y - height >= view_top) top = at.y - height;
    rect = {at.x, top, width, height};

    list.push_back(paint::FillRect{rect, css::Rgba{255, 255, 255, 1}});
    list.push_back(paint::DrawBorder{
        rect, {1, 1, 1, 1}, {kGrey, kGrey, kGrey, kGrey},
        {css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid}});
    for (size_t i = 0; i < rows.size(); i++) {
        const PopupRow& row = rows[i];
        double y = top + 1 + i * row_height;
        if (i == highlighted && row.option)
            list.push_back(paint::FillRect{{rect.x + 1, y, width - 2, row_height}, kHighlight});
        css::Rgba colour = row.option && !row.disabled ? css::Rgba{0, 0, 0, 1} : css::Rgba{0x6D, 0x6D, 0x6D, 1};
        if (!row.option) colour = {0, 0, 0, 1};
        list.push_back(paint::DrawText{rect.x + (row.indented ? 16 : 6), y + 2 + m.ascent, row.label,
                                       row.option ? font : bold, colour});
    }
}

bool step_select(forms::SelectElement& select, int direction) {
    std::vector<forms::OptionElement*> options = select.options();
    long at = -1;
    for (size_t i = 0; i < options.size(); i++)
        if (options[i] == select.selected_option()) at = static_cast<long>(i);
    for (long i = at + direction; i >= 0 && i < static_cast<long>(options.size()); i += direction) {
        if (!options[i]->disabled()) {
            select.select_by_user(options[i]);
            select.user_validity = true;
            return true;
        }
    }
    return false;
}

}  // namespace renderer
