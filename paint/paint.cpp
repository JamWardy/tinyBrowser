// The display list, in CSS 2.1's painting order (Appendix E) for blocks
// in normal flow: each block's background and border, its list marker,
// its children, then its inline content.

#include "paint/paint.h"

#include <algorithm>
#include <cmath>

#include "forms/elements.h"
#include "images/image_element.h"
#include "layout/layout.h"
#include "platform/platform.h"

namespace paint {

namespace {

using layout::BlockBox;

// A box's border box's top left on the page, added up on the way down.
struct Point {
    double x, y;
};

Radii radii_of(const css::ComputedStyle& s, double width, double height) {
    Radii r;
    for (int i = 0; i < 4; i++) {
        if (auto* px = std::get_if<css::Px>(&s.border_radius[i]))
            r[i] = px->v;
        else if (auto* c = std::get_if<css::Calc>(&s.border_radius[i]))
            r[i] = c->resolve(std::min(width, height));
        else  // a percentage, of the smaller side as its one radius
            r[i] = std::get<css::Percent>(s.border_radius[i]).v * std::min(width, height) / 100;
    }
    return r;
}

bool visible(const css::Rgba& c) { return c.a > 0; }

double resolve(const css::LengthPercentage& v, double basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* c = std::get_if<css::Calc>(&v)) return c->resolve(basis);
    return std::get<css::Percent>(v).v * basis / 100;
}

css::Rgba mix(const css::Rgba& a, const css::Rgba& b, double t) {
    auto channel = [&](uint8_t x, uint8_t y) {
        return static_cast<uint8_t>(std::clamp(std::round(x + (y - x) * t), 0.0, 255.0));
    };
    return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b), a.a + (b.a - a.a) * t};
}

// A gradient's stops along a gradient line this long, as CSS Images 3
// section 3.4.3 fixes them up: positions in pixels, the first 0 and the
// last the end if left out, none before an earlier one, those between
// spread evenly; hints made into stops along Images 4's curve; and for
// a repeating one, repeated over the line. Then as offsets within 0 to
// 1, the ends' colours worked out where they fall.
std::vector<GradientStop> gradient_stops(const css::LinearGradient& g, double length) {
    struct Stop {
        std::optional<double> pos;
        std::optional<css::Rgba> colour;
    };
    std::vector<Stop> stops;
    for (const auto& s : g.stops)
        stops.push_back({s.position ? std::optional(resolve(*s.position, length)) : std::nullopt, s.colour});
    // The colour stops' positions: the ends, then clamping, then the
    // gaps.
    std::vector<size_t> colours;
    for (size_t i = 0; i < stops.size(); i++)
        if (stops[i].colour) colours.push_back(i);
    if (!stops[colours.front()].pos) stops[colours.front()].pos = 0;
    if (!stops[colours.back()].pos) stops[colours.back()].pos = length;
    double highest = -1e300;
    for (auto& s : stops)
        if (s.pos) {
            s.pos = std::max(*s.pos, highest);
            highest = *s.pos;
        }
    for (size_t i = 0; i < colours.size();) {
        size_t j = i + 1;
        while (j < colours.size() && !stops[colours[j]].pos) j++;
        if (j >= colours.size()) break;
        double a = *stops[colours[i]].pos, b = *stops[colours[j]].pos;
        for (size_t k = i + 1; k < j; k++) stops[colours[k]].pos = a + (b - a) * (k - i) / (j - i);
        i = j;
    }
    // Hints, between two colour stops.
    std::vector<std::pair<double, css::Rgba>> line;
    for (size_t i = 0; i < stops.size(); i++) {
        if (stops[i].colour) {
            line.push_back({*stops[i].pos, *stops[i].colour});
            continue;
        }
        const Stop& a = stops[i - 1];
        const Stop& b = stops[i + 1];
        double span = *b.pos - *a.pos;
        double t = span > 0 ? std::clamp((*stops[i].pos - *a.pos) / span, 0.0, 1.0) : 0.5;
        for (int k = 1; k < 10; k++) {
            double x = k / 10.0;
            double w = t <= 0 ? 1 : t >= 1 ? 0 : std::pow(x, std::log(0.5) / std::log(t));
            line.push_back({*a.pos + span * x, mix(*a.colour, *b.colour, w)});
        }
    }
    if (g.repeating) {
        double first = line.front().first, period = line.back().first - first;
        if (period <= 0) {
            // A repeat of no length is the average colour (section 3.2).
            css::Rgba c = line.front().second;
            return {{0, c}, {1, c}};
        }
        std::vector<std::pair<double, css::Rgba>> repeated;
        for (double k = std::floor(-first / period); first + k * period <= length; k++)
            for (const auto& [pos, colour] : line) repeated.push_back({pos + k * period, colour});
        line = std::move(repeated);
    }
    // Within 0 to the length, the colour at each end interpolated.
    auto colour_at = [&](double x) {
        if (x <= line.front().first) return line.front().second;
        for (size_t i = 1; i < line.size(); i++)
            if (x <= line[i].first) {
                double span = line[i].first - line[i - 1].first;
                return span > 0 ? mix(line[i - 1].second, line[i].second, (x - line[i - 1].first) / span) : line[i].second;
            }
        return line.back().second;
    };
    std::vector<GradientStop> out;
    out.push_back({0, colour_at(0)});
    for (const auto& [pos, colour] : line)
        if (pos > 0 && pos < length) out.push_back({pos / length, colour});
    out.push_back({1, colour_at(length)});
    return out;
}

// A background layer's gradient, sized and placed in the positioning
// area (the padding box) and tiled over the painting area (the border
// box), as CSS Backgrounds 3 sections 3.6 to 3.9 say for an image with
// no natural size.
void paint_gradient(const css::LinearGradient& g, const css::BackgroundSize& size,
                    const css::BackgroundPosition& position, Rect border_box, Rect area, Radii radii,
                    DisplayList& list) {
    double w = area.width, h = area.height;
    if (size.kind == css::BackgroundSize::Kind::Size) {
        // auto, without a natural size or ratio, fills the area.
        if (size.size[0]) w = resolve(*size.size[0], area.width);
        if (size.size[1]) h = resolve(*size.size[1], area.height);
    }
    if (w <= 0 || h <= 0) return;
    double x = resolve(position.x, area.width - w), y = resolve(position.y, area.height - h);
    if (position.from_right) x = area.width - w - x;
    if (position.from_bottom) y = area.height - h - y;
    // The gradient line through the tile's centre (section 3.1.1): an
    // angle from up, clockwise, or towards a corner, perpendicular to the
    // diagonal between the other two.
    double angle = g.angle * M_PI / 180;
    if (g.corner) angle = std::atan2(g.corner->first * h, -(g.corner->second * w));
    double length = std::fabs(w * std::sin(angle)) + std::fabs(h * std::cos(angle));
    double dx = std::sin(angle) * length / 2, dy = -std::cos(angle) * length / 2;
    if (length <= 0) return;
    list.push_back(DrawGradient{border_box, radii, {area.x + x, area.y + y, w, h},
                                {w / 2 - dx, h / 2 - dy, w / 2 + dx, h / 2 + dy}, gradient_stops(g, length)});
}

// A box's background and border, as CSS Backgrounds 3 paints them: its
// outer shadows, its colour, its image layers bottom up, its inset
// shadows, then its border. The first shadow is on top.
void paint_background_and_border(const css::ComputedStyle& s, Rect rect, std::array<double, 4> widths,
                                 bool draw_background, DisplayList& list) {
    Radii radii = radii_of(s, rect.width, rect.height);
    for (auto it = s.box_shadow.rbegin(); it != s.box_shadow.rend(); ++it)
        if (!it->inset && visible(it->colour))
            list.push_back(DrawShadow{rect, radii, widths, it->x, it->y, it->blur, it->spread, it->colour, false});
    if (draw_background && visible(s.background_color)) list.push_back(FillRect{rect, s.background_color, radii});
    if (draw_background) {
        Rect area{rect.x + widths[css::kLeft], rect.y + widths[css::kTop],
                  rect.width - widths[css::kLeft] - widths[css::kRight],
                  rect.height - widths[css::kTop] - widths[css::kBottom]};
        size_t n = s.background_image.size();
        for (size_t i = n; i-- > 0;)
            if (auto* g = std::get_if<css::LinearGradient>(&s.background_image[i]))
                paint_gradient(*g, s.background_size[i % s.background_size.size()],
                               s.background_position[i % s.background_position.size()], rect, area, radii, list);
    }
    for (auto it = s.box_shadow.rbegin(); it != s.box_shadow.rend(); ++it)
        if (it->inset && visible(it->colour))
            list.push_back(DrawShadow{rect, radii, widths, it->x, it->y, it->blur, it->spread, it->colour, true});
    if (std::any_of(widths.begin(), widths.end(), [](double w) { return w > 0; }))
        list.push_back(DrawBorder{rect, widths, s.border_color, s.border_style, radii});
}

void paint_decorations(const layout::TextFragment& f, double x, double baseline, DisplayList& list) {
    const auto& m = platform::font_metrics(f.font);
    for (const auto& d : f.run->decorations) {
        double thickness = std::max(1.0, m.underline_thickness);
        // text-underline-offset is from the alphabetic baseline (CSS Text
        // Decoration 4 section 2.5); auto is the font's own place.
        if (d.lines & css::kUnderline)
            list.push_back(FillRect{{x, baseline + d.underline_offset.value_or(m.underline_position), f.width, thickness},
                                    d.colour});
        if (d.lines & css::kOverline)
            list.push_back(FillRect{{x, baseline - m.ascent, f.width, thickness}, d.colour});
        if (d.lines & css::kLineThrough)
            list.push_back(FillRect{{x, baseline - m.x_height / 2, f.width, thickness}, d.colour});
    }
}

// A table cell: the backgrounds of its column group, column, row group
// and row beneath its own, then its border, which in collapsed-borders
// mode is drawn at twice its used width on the table's edge (CSS Tables
// 3 sections 5.3.2 and 5.3.3.1).
void paint_cell(const BlockBox& box, Point at, DisplayList& list) {
    const auto& paint = *box.table_part<BlockBox::TableCell>()->paint;
    if (paint.hidden_empty) return;
    const auto& s = *box.style;
    Rect rect{at.x, at.y, box.width, box.height};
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

const EditingPaint* g_editing = nullptr;

// What the theme draws for a control: a checkbox or radio in its
// content box, or a select's arrow in its end padding.
void paint_control(const BlockBox& box, Point at, DisplayList& list) {
    using Kind = DrawControl::Kind;
    Rect content{at.x + box.border[css::kLeft] + box.padding[css::kLeft],
                 at.y + box.border[css::kTop] + box.padding[css::kTop], box.content_width(),
                 box.height - box.border[css::kTop] - box.padding[css::kTop] - box.border[css::kBottom] -
                     box.padding[css::kBottom]};
    // appearance: none leaves a widget its primitive appearance: just
    // its box (CSS Basic User Interface 4 section 7.2).
    if (box.style->appearance == css::Appearance::None) return;
    bool disabled = forms::is_disabled(*box.element);
    if (auto* input = dynamic_cast<const forms::InputElement*>(box.element)) {
        if (input->type() == forms::InputType::Checkbox || input->type() == forms::InputType::Radio)
            list.push_back(DrawControl{input->type() == forms::InputType::Checkbox ? Kind::Checkbox : Kind::Radio,
                                       content, input->checked(), disabled, box.style->color,
                                       box.style->accent_color});
    } else if (dynamic_cast<const forms::SelectElement*>(box.element)) {
        // The arrow's 15px at the end of the content box, where the
        // inner element's end padding leaves room.
        Rect arrow{content.x + content.width - 16, content.y, 15, content.height};
        list.push_back(DrawControl{Kind::SelectArrow, arrow, false, disabled, box.style->color, std::nullopt});
    }
}

// An img's image, sized by object-fit in its content box and centred
// there (object-position's initial 50% 50%), clipped to the content
// box's curve (CSS Images 3 section 4.5, CSS Backgrounds 3 section 5.3).
void paint_image(const BlockBox& box, Point at, DisplayList& list) {
    auto* image = dynamic_cast<const images::ImageElement*>(box.element);
    const images::Decoded* decoded = image && image->potentially_available() ? image->decoded() : nullptr;
    if (!decoded) return;
    const auto& s = *box.style;
    using css::kBottom, css::kLeft, css::kRight, css::kTop;
    Rect content{at.x + box.border[kLeft] + box.padding[kLeft], at.y + box.border[kTop] + box.padding[kTop],
                 box.content_width(),
                 box.height - box.border[kTop] - box.padding[kTop] - box.border[kBottom] - box.padding[kBottom]};
    double nw = decoded->image().width, nh = decoded->image().height;
    double contain = std::min(content.width / nw, content.height / nh);
    double w = content.width, h = content.height;
    switch (s.object_fit) {
    case css::ObjectFit::Fill: break;
    case css::ObjectFit::Contain: w = nw * contain, h = nh * contain; break;
    case css::ObjectFit::Cover: {
        double cover = std::max(content.width / nw, content.height / nh);
        w = nw * cover, h = nh * cover;
        break;
    }
    case css::ObjectFit::None: w = nw, h = nh; break;
    case css::ObjectFit::ScaleDown: {
        double scale = std::min(1.0, contain);
        w = nw * scale, h = nh * scale;
        break;
    }
    }
    // The content box's curve: each radius less the border and padding
    // beside it.
    Radii radii = radii_of(s, box.width, box.height);
    double insets[4][2] = {{box.border[kLeft] + box.padding[kLeft], box.border[kTop] + box.padding[kTop]},
                           {box.border[kRight] + box.padding[kRight], box.border[kTop] + box.padding[kTop]},
                           {box.border[kRight] + box.padding[kRight], box.border[kBottom] + box.padding[kBottom]},
                           {box.border[kLeft] + box.padding[kLeft], box.border[kBottom] + box.padding[kBottom]}};
    for (int i = 0; i < 4; i++) radii[i] = std::max(0.0, radii[i] - std::max(insets[i][0], insets[i][1]));
    list.push_back(BeginClip{content, radii});
    list.push_back(DrawImage{{content.x + (content.width - w) / 2, content.y + (content.height - h) / 2, w, h},
                             decoded->frames[std::min(image->frame, decoded->frames.size() - 1)].id});
    list.push_back(EndClip{});
}

// An outermost svg's shapes, in its content box through its viewBox,
// clipped to the box as the default style sheet's overflow: clip for
// it does in Chrome: each rect's fill, then its stroke, centred on its
// edge (SVG 2 sections 13.2 and 13.5); each line's stroke.
void paint_svg(const BlockBox& box, Point at, DisplayList& list) {
    if (box.svg_shapes.empty()) return;
    using css::kBottom, css::kLeft, css::kRight, css::kTop;
    Rect content{at.x + box.border[kLeft] + box.padding[kLeft], at.y + box.border[kTop] + box.padding[kTop],
                 box.content_width(),
                 box.height - box.border[kTop] - box.padding[kTop] - box.border[kBottom] - box.padding[kBottom]};
    auto m = layout::svg_transform(*box.element, content);
    if (!m) return;
    auto viewport = layout::svg_viewport(*box.element, content);
    auto with = [](css::Rgba c, double opacity) {
        c.a *= opacity;
        return c;
    };
    list.push_back(BeginClip{content});
    list.push_back(BeginTransform{*m});
    for (const auto& shape : box.svg_shapes) {
        const auto& s = *shape.style;
        double width = layout::svg_stroke_width(s, viewport);
        if (shape.element->local_name() == U"rect") {
            auto r = layout::svg_rect(*shape.element, viewport);
            if (!r) continue;
            Radii radii{r->rx, r->rx, r->rx, r->rx};
            if (s.fill && s.fill->a > 0)
                list.push_back(FillRect{{r->x, r->y, r->width, r->height}, with(*s.fill, s.fill_opacity), radii});
            if (s.stroke && s.stroke->a > 0 && width > 0) {
                css::Rgba c = with(*s.stroke, s.stroke_opacity);
                Radii outer = radii;
                for (double& radius : outer) radius = radius > 0 ? radius + width / 2 : 0;
                list.push_back(DrawBorder{{r->x - width / 2, r->y - width / 2, r->width + width, r->height + width},
                                          {width, width, width, width},
                                          {c, c, c, c},
                                          {css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Solid,
                                           css::BorderStyle::Solid},
                                          outer});
            }
        } else if (s.stroke && s.stroke->a > 0 && width > 0) {
            auto l = layout::svg_line(*shape.element, viewport);
            list.push_back(DrawLine{l.x1, l.y1, l.x2, l.y2, width, with(*s.stroke, s.stroke_opacity)});
        }
    }
    list.push_back(EndTransform{});
    list.push_back(EndClip{});
}

// An outline, outside the border box by its offset, drawn after the
// box's contents (CSS Basic User Interface 4, section 3).
void paint_outline(const BlockBox& box, Point at, DisplayList& list) {
    const auto& s = *box.style;
    if (s.outline_style == css::OutlineStyle::None || s.outline_width <= 0) return;
    double out = s.outline_offset;
    if (s.outline_style == css::OutlineStyle::Auto) {
        Radii radii = radii_of(s, box.width, box.height);
        for (double& r : radii) r = r > 0 ? r + out : 0;
        list.push_back(DrawFocusRing{{at.x - out, at.y - out, box.width + 2 * out, box.height + 2 * out}, radii});
        return;
    }
    double w = s.outline_width;
    Rect rect{at.x - out - w, at.y - out - w, box.width + 2 * (out + w), box.height + 2 * (out + w)};
    static const css::BorderStyle styles[] = {
        css::BorderStyle::None,   css::BorderStyle::Solid, css::BorderStyle::Solid, css::BorderStyle::Dashed,
        css::BorderStyle::Dotted, css::BorderStyle::Double, css::BorderStyle::Groove, css::BorderStyle::Ridge,
        css::BorderStyle::Inset,  css::BorderStyle::Outset};
    css::BorderStyle style = styles[static_cast<int>(s.outline_style)];
    list.push_back(DrawBorder{rect, {w, w, w, w}, {s.outline_color, s.outline_color, s.outline_color, s.outline_color},
                              {style, style, style, style}, {}});
}

bool clips(const css::ComputedStyle& s) {
    return s.overflow_x != css::Overflow::Visible || s.overflow_y != css::Overflow::Visible;
}

// Blink's paint phases: block backgrounds and borders, then what's
// inline (text, replaced content, controls and markers), then outlines.
enum class Phase { Background, Foreground, Outline };

const BlockBox* g_skip_background = nullptr;

void paint_own_background(const BlockBox& box, Point at, DisplayList& list) {
    if (auto* cell = box.table_part<BlockBox::TableCell>(); cell && cell->paint) {
        paint_cell(box, at, list);
    } else if (!box.is_anonymous() && !box.table_part<BlockBox::TableRow>() &&
               !box.table_part<BlockBox::TableRowGroup>()) {
        // Rows and row groups paint nothing of their own: their cells
        // paint their backgrounds (CSS Tables 3 section 5.3.2).
        paint_background_and_border(*box.style, {at.x, at.y, box.width, box.height}, box.border,
                                    &box != g_skip_background, list);
    }
}

void paint_atomically(const BlockBox& box, Point at, DisplayList& list);

// One phase for a box and what's in flow in it, the layers in it left
// to their stacking context.
void paint_phase(const BlockBox& box, Point at, Phase phase, bool own_background, DisplayList& list) {
    const auto& s = *box.style;
    if (phase == Phase::Background && own_background) paint_own_background(box, at, list);
    if (phase == Phase::Foreground) {
        if (box.element && box.pseudo == BlockBox::Pseudo::None) {
            paint_control(box, at, list);
            paint_image(box, at, list);
            paint_svg(box, at, list);
        }
        if (box.broken_image_icon)
            list.push_back(DrawControl{DrawControl::Kind::BrokenImage, {at.x, at.y, box.width, box.height}, false,
                                       false, s.color, std::nullopt});
        if (box.marker && !platform::font_hidden(box.marker->font))
            list.push_back(DrawText{at.x + box.marker->x, at.y + box.marker->baseline, box.marker->text,
                                    box.marker->font, box.marker->colour});
    }

    // Overflow clips at the padding box.
    bool clip = clips(s);
    if (clip)
        list.push_back(BeginClip{{at.x + box.border[css::kLeft], at.y + box.border[css::kTop],
                                  box.width - box.border[css::kLeft] - box.border[css::kRight],
                                  box.height - box.border[css::kTop] - box.border[css::kBottom]}});

    for (const auto& child : box.children) {
        if (layout::is_layer(*child)) continue;
        Point c{at.x + child->x, at.y + child->y};
        if (layout::paints_atomically(*child)) {
            if (phase == Phase::Foreground) paint_atomically(*child, c, list);
            continue;
        }
        paint_phase(*child, c, phase, true, list);
    }

    if (phase == Phase::Foreground) {
        // The selection's highlight goes behind the text.
        bool editing = g_editing && g_editing->editor == &box;
        if (editing && g_editing->start != g_editing->end)
            for (const Rect& r : layout::selection_rects(box, g_editing->start, g_editing->end))
                list.push_back(FillRect{r, css::Rgba{0xB4, 0xD7, 0xFF, 1}});
        for (const auto& piece : box.inline_pieces) {
            std::array<double, 4> widths = piece.box->style->border_width;
            if (!piece.start_edge) widths[css::kLeft] = 0;
            if (!piece.end_edge) widths[css::kRight] = 0;
            Rect rect{at.x + piece.rect.x, at.y + piece.rect.y, piece.rect.width, piece.rect.height};
            paint_background_and_border(*piece.box->style, rect, widths, true, list);
        }
        for (const auto& line : box.lines) {
            for (const auto& f : line.fragments) {
                // A web font in its block period draws nothing yet.
                css::Rgba colour = f.run->style->color;
                if (platform::font_hidden(f.font)) colour.a = 0;
                list.push_back(DrawText{at.x + f.x, at.y + line.baseline, f.text, f.font, colour,
                                        f.run->style->letter_spacing});
                paint_decorations(f, at.x + f.x, at.y + line.baseline, list);
            }
            for (const BlockBox* atomic : line.atomics)
                if (!layout::is_layer(*atomic)) paint_atomically(*atomic, {at.x + atomic->x, at.y + atomic->y}, list);
        }
        if (editing && g_editing->start == g_editing->end && g_editing->caret_on) {
            layout::CaretRect caret = layout::caret_rect(box, g_editing->start);
            list.push_back(FillRect{{caret.x, caret.y, 1, caret.height}, s.color});
        }
    }
    if (clip) list.push_back(EndClip{});
    if (phase == Phase::Outline) paint_outline(box, at, list);
}

// Painted whole, as if it made a stacking context (CSS 2.1 Appendix E,
// step 7.2.1.4).
void paint_atomically(const BlockBox& box, Point at, DisplayList& list) {
    for (Phase phase : {Phase::Background, Phase::Foreground, Phase::Outline})
        paint_phase(box, at, phase, true, list);
}

Point page_point(const BlockBox& box) {
    Rect r = layout::page_rect(box);
    return {r.x, r.y};
}

void paint_context(const BlockBox& root, DisplayList& list);

// A layer, in the clips of the boxes on its containing block chain.
void paint_layer(const BlockBox& layer, const BlockBox& context, DisplayList& list) {
    std::vector<Rect> clips = layout::layer_clips(layer, context);
    for (const Rect& r : clips) list.push_back(BeginClip{r});
    if (layout::creates_stacking_context(layer)) paint_context(layer, list);
    else paint_atomically(layer, page_point(layer), list);
    for (size_t i = 0; i < clips.size(); i++) list.push_back(EndClip{});
}

// A stacking context, in CSS 2.1 Appendix E's order: its own background
// and border, the layers below 0, what's in flow (backgrounds, then
// what's inline, then outlines), then the layers at 0 or auto in tree
// order and those above.
void paint_context(const BlockBox& root, DisplayList& list) {
    const auto& s = *root.style;
    // A fixed box in a transformed one moves with it, not the window.
    bool fixed = s.position == css::Position::Fixed && root.parent;
    for (const BlockBox* p = root.parent; p && fixed; p = p->parent) fixed = !layout::is_transformed(*p);
    bool sticky = root.sticky.has_value();
    auto transform = layout::transform_of(root);
    auto clip_path = layout::clip_path_of(root);
    bool group = s.opacity < 1;
    if (fixed) list.push_back(BeginFixed{});
    if (sticky) list.push_back(BeginSticky{*root.sticky});
    if (transform) list.push_back(BeginTransform{*transform});
    if (clip_path) list.push_back(BeginClip{clip_path->first, clip_path->second});
    if (group) list.push_back(BeginOpacity{s.opacity});

    Point at = page_point(root);
    std::vector<const BlockBox*> layers = layout::layers_of(root);
    auto first_level = std::find_if(layers.begin(), layers.end(),
                                    [](const BlockBox* b) { return layout::stack_level(*b) >= 0; });
    paint_own_background(root, at, list);
    for (auto it = layers.begin(); it != first_level; ++it) paint_layer(**it, root, list);
    for (Phase phase : {Phase::Background, Phase::Foreground, Phase::Outline})
        paint_phase(root, at, phase, false, list);
    for (auto it = first_level; it != layers.end(); ++it) paint_layer(**it, root, list);

    if (group) list.push_back(EndOpacity{});
    if (clip_path) list.push_back(EndClip{});
    if (transform) list.push_back(EndTransform{});
    if (sticky) list.push_back(EndSticky{});
    if (fixed) list.push_back(EndFixed{});
}

const BlockBox* body_box(const BlockBox& root) {
    for (const auto& child : root.children)
        if (child->element && child->element->is_html(U"body")) return child.get();
    return nullptr;
}

}  // namespace

DisplayList paint_box(const BlockBox& box) {
    g_editing = nullptr;
    g_skip_background = nullptr;
    DisplayList list;
    if (layout::creates_stacking_context(box)) paint_context(box, list);
    else paint_atomically(box, page_point(box), list);
    return list;
}

DisplayList paint_tree(const BlockBox& root, double viewport_width, double viewport_height,
                       const EditingPaint* editing) {
    g_editing = editing;
    DisplayList list;
    // The root's background covers the whole canvas, and if it has none,
    // the body's does instead (CSS Backgrounds 3, section 2.11.2).
    const BlockBox* source = &root;
    if (!visible(root.style->background_color) && root.element && root.element->is_html(U"html"))
        if (const BlockBox* body = body_box(root)) source = body;
    if (visible(source->style->background_color)) {
        double width = std::max(viewport_width, root.x + root.width + root.margin[css::kRight]);
        double height = std::max(viewport_height, layout::document_height(root));
        list.push_back(FillRect{{0, 0, width, height}, source->style->background_color});
    }
    g_skip_background = source;
    paint_context(root, list);
    // Then the top layer, in order, each a stacking context (CSS
    // Positioned Layout 4 section 4).
    for (const auto& child : root.children)
        if (child->in_top_layer()) paint_context(*child, list);
    return list;
}

}  // namespace paint
