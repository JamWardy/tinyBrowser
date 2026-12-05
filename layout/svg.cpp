// SVG (SVG 2): an outermost svg element is a replaced element, and its
// rect and line elements are drawn in it through its viewBox, as Blink's
// LayoutSVGRoot draws its children itself rather than as CSS boxes.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

#include "layout/layout.h"

namespace layout {

namespace {

// Numbers separated by whitespace and perhaps a comma.
std::vector<double> numbers(const std::u32string& text) {
    std::vector<double> out;
    std::string s(text.begin(), text.end());
    const char* p = s.c_str();
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (!*p) break;
        char* end;
        double v = std::strtod(p, &end);
        if (end == p) return {};
        out.push_back(v);
        p = end;
    }
    return out;
}

struct ViewBox {
    double x, y, width, height;
};

// A negative size makes it invalid, so there's none (section 8.6).
std::optional<ViewBox> view_box(const dom::Element& svg) {
    auto v = svg.attribute(U"viewBox");
    if (!v) return std::nullopt;
    auto n = numbers(*v);
    if (n.size() != 4 || n[2] < 0 || n[3] < 0) return std::nullopt;
    return ViewBox{n[0], n[1], n[2], n[3]};
}

// A length attribute: a number, in user units or px, or a percentage of
// the viewport's size in its axis; nullopt if it isn't one.
std::optional<double> length(const dom::Element& e, std::u32string_view name, double basis) {
    auto v = e.attribute(name);
    if (!v) return std::nullopt;
    std::string s(v->begin(), v->end());
    char* end;
    double n = std::strtod(s.c_str(), &end);
    if (end == s.c_str()) return std::nullopt;
    std::string unit(end);
    while (!unit.empty() && unit.back() == ' ') unit.pop_back();
    if (unit.empty() || unit == "px") return n;
    if (unit == "%") return n * basis / 100;
    return std::nullopt;
}

}  // namespace

bool is_svg_root(const dom::Element& e) {
    if (e.ns() != dom::Namespace::Svg || e.local_name() != U"svg") return false;
    const dom::Element* parent = e.parent() ? e.parent()->as_element() : nullptr;
    return !parent || parent->ns() != dom::Namespace::Svg;
}

std::optional<double> svg_ratio(const dom::Element& svg) {
    auto vb = view_box(svg);
    if (!vb || vb->width <= 0 || vb->height <= 0) return std::nullopt;
    return vb->width / vb->height;
}

std::pair<double, double> svg_viewport(const dom::Element& svg, paint::Rect content) {
    if (auto vb = view_box(svg)) return {vb->width, vb->height};
    return {content.width, content.height};
}

// The viewBox's equivalent transform (section 8.2): scaled to the content
// box, uniformly unless preserveAspectRatio is none, keeping the whole
// viewBox in view (meet) or covering the box (slice), then placed by its
// align.
std::optional<Matrix> svg_transform(const dom::Element& svg, paint::Rect content) {
    auto vb = view_box(svg);
    if (!vb) return Matrix{1, 0, 0, 1, content.x, content.y};
    if (vb->width == 0 || vb->height == 0) return std::nullopt;
    std::u32string align = U"xMidYMid";
    bool slice = false;
    if (auto p = svg.attribute(U"preserveAspectRatio")) {
        std::vector<std::u32string> words;
        std::u32string word;
        for (char32_t c : *p + U" ") {
            if (c == ' ' || c == '\t' || c == '\n') {
                if (!word.empty()) words.push_back(word);
                word.clear();
            } else {
                word += c;
            }
        }
        if (!words.empty() && words[0] == U"defer") words.erase(words.begin());
        if (!words.empty()) align = words[0];
        if (words.size() > 1) slice = words[1] == U"slice";
    }
    double sx = content.width / vb->width, sy = content.height / vb->height;
    if (align != U"none") sx = sy = slice ? std::max(sx, sy) : std::min(sx, sy);
    double tx = content.x - vb->x * sx, ty = content.y - vb->y * sy;
    if (align.find(U"xMid") != std::u32string::npos) tx += (content.width - vb->width * sx) / 2;
    if (align.find(U"xMax") != std::u32string::npos) tx += content.width - vb->width * sx;
    if (align.find(U"YMid") != std::u32string::npos) ty += (content.height - vb->height * sy) / 2;
    if (align.find(U"YMax") != std::u32string::npos) ty += content.height - vb->height * sy;
    return Matrix{sx, 0, 0, sy, tx, ty};
}

// A rect (section 10.2): a negative or missing size, or zero, draws
// nothing; rx and ry copy each other when one is given, each kept to half
// its side.
std::optional<SvgRect> svg_rect(const dom::Element& rect, std::pair<double, double> viewport) {
    auto [vw, vh] = viewport;
    double w = length(rect, U"width", vw).value_or(0), h = length(rect, U"height", vh).value_or(0);
    if (w <= 0 || h <= 0) return std::nullopt;
    auto rx = length(rect, U"rx", vw), ry = length(rect, U"ry", vh);
    if (rx && *rx < 0) rx.reset();
    if (ry && *ry < 0) ry.reset();
    if (!rx) rx = ry;
    if (!ry) ry = rx;
    return SvgRect{length(rect, U"x", vw).value_or(0), length(rect, U"y", vh).value_or(0), w, h,
                   std::min(rx.value_or(0), w / 2), std::min(ry.value_or(0), h / 2)};
}

SvgLine svg_line(const dom::Element& line, std::pair<double, double> viewport) {
    auto [vw, vh] = viewport;
    return {length(line, U"x1", vw).value_or(0), length(line, U"y1", vh).value_or(0),
            length(line, U"x2", vw).value_or(0), length(line, U"y2", vh).value_or(0)};
}

// A percentage is of the viewport's diagonal over the square root of 2
// (section 8.9's normalised diagonal).
double svg_stroke_width(const css::ComputedStyle& s, std::pair<double, double> viewport) {
    double diagonal = std::sqrt((viewport.first * viewport.first + viewport.second * viewport.second) / 2);
    const auto& v = s.stroke_width;
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* c = std::get_if<css::Calc>(&v)) return c->resolve(diagonal);
    return std::get<css::Percent>(v).v * diagonal / 100;
}

}  // namespace layout
