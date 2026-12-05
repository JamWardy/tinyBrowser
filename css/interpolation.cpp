#include "css/interpolation.h"

#include <cmath>
#include <functional>
#include <numeric>
#include <unordered_map>

namespace css {

namespace {

double lerp(double a, double b, double t) { return a + (b - a) * t; }

// In sRGB, premultiplied.
Rgba blend(const Rgba& a, const Rgba& b, double t) {
    double alpha = std::clamp(lerp(a.a, b.a, t), 0.0, 1.0);
    if (alpha == 0) return {0, 0, 0, 0};
    auto channel = [&](uint8_t x, uint8_t y) {
        double v = lerp(x * a.a, y * b.a, t) / alpha;
        return static_cast<uint8_t>(std::clamp(std::round(v), 0.0, 255.0));
    };
    return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b), alpha};
}

std::shared_ptr<const CalcNode> node_of(const LengthPercentage& v) {
    if (auto* px = std::get_if<Px>(&v)) return std::make_shared<CalcNode>(CalcNode::Op::Value, px->v);
    if (auto* p = std::get_if<Percent>(&v)) return std::make_shared<CalcNode>(CalcNode::Op::Value, 0, p->v);
    return std::get<Calc>(v).node;
}

// Lengths stay lengths and percentages percentages; a mix, or a
// calc(), is a calc() of both.
LengthPercentage blend(const LengthPercentage& a, const LengthPercentage& b, double t, bool non_negative) {
    auto* pa = std::get_if<Px>(&a);
    auto* pb = std::get_if<Px>(&b);
    if (pa && pb) {
        double v = lerp(pa->v, pb->v, t);
        return Px{non_negative ? std::max(0.0, v) : v};
    }
    auto* qa = std::get_if<Percent>(&a);
    auto* qb = std::get_if<Percent>(&b);
    if (qa && qb) {
        double v = lerp(qa->v, qb->v, t);
        return Percent{non_negative ? std::max(0.0, v) : v};
    }
    using Op = CalcNode::Op;
    auto scaled = [](std::shared_ptr<const CalcNode> n, double k) {
        if (n->op == Op::Value) return CalcNode(Op::Value, n->px * k, n->percent * k);
        return CalcNode(Op::Product, 0, 0, {*n, CalcNode(Op::Value, k)});
    };
    CalcNode x = scaled(node_of(a), 1 - t), y = scaled(node_of(b), t);
    if (x.op == Op::Value && y.op == Op::Value)
        return Calc{std::make_shared<CalcNode>(Op::Value, x.px + y.px, x.percent + y.percent), non_negative};
    return Calc{std::make_shared<CalcNode>(Op::Sum, 0, 0, std::vector<CalcNode>{x, y}), non_negative};
}

template <typename V>
std::optional<V> blend_lp_or(const V& a, const V& b, double t, bool non_negative) {
    auto lp = [](const V& v) -> std::optional<LengthPercentage> {
        if (auto* px = std::get_if<Px>(&v)) return *px;
        if (auto* p = std::get_if<Percent>(&v)) return *p;
        if (auto* c = std::get_if<Calc>(&v)) return *c;
        return std::nullopt;
    };
    auto x = lp(a), y = lp(b);
    if (!x || !y) return std::nullopt;
    LengthPercentage r = blend(*x, *y, t, non_negative);
    if (auto* px = std::get_if<Px>(&r)) return V{*px};
    if (auto* p = std::get_if<Percent>(&r)) return V{*p};
    return V{std::get<Calc>(r)};
}

// ---- Transforms (CSS Transforms 1 section 9 and 10) ----

using Matrix = std::array<double, 6>;

Matrix multiply(const Matrix& a, const Matrix& b) {
    return {a[0] * b[0] + a[2] * b[1],        a[1] * b[0] + a[3] * b[1],
            a[0] * b[2] + a[2] * b[3],        a[1] * b[2] + a[3] * b[3],
            a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]};
}

double radians(double degrees) { return degrees * M_PI / 180; }

// A function's matrix; none if it translates by a percentage, which
// needs the box.
std::optional<Matrix> matrix_of(const TransformFunction& f) {
    using K = TransformFunction::Kind;
    const auto& v = f.values;
    switch (f.kind) {
    case K::Matrix: return Matrix{v[0], v[1], v[2], v[3], v[4], v[5]};
    case K::Translate: {
        auto* x = std::get_if<Px>(&f.x);
        auto* y = std::get_if<Px>(&f.y);
        if (!x || !y) return std::nullopt;
        return Matrix{1, 0, 0, 1, x->v, y->v};
    }
    case K::Scale: return Matrix{v[0], 0, 0, v[1], 0, 0};
    case K::Rotate: {
        double a = radians(v[0]);
        return Matrix{std::cos(a), std::sin(a), -std::sin(a), std::cos(a), 0, 0};
    }
    case K::Skew: return Matrix{1, std::tan(radians(v[1])), std::tan(radians(v[0])), 1, 0, 0};
    }
    return std::nullopt;
}

// CSS Transforms 1 section 11.2's decomposition: translation, scale,
// angle in degrees, and what's left of the matrix.
struct Decomposed {
    double tx, ty, sx, sy, angle, m11, m12, m21, m22;
};

Decomposed decompose(const Matrix& m) {
    Decomposed d{m[4], m[5], 0, 0, 0, 0, 0, 0, 0};
    double r0x = m[0], r0y = m[1], r1x = m[2], r1y = m[3];
    d.sx = std::sqrt(r0x * r0x + r0y * r0y);
    d.sy = std::sqrt(r1x * r1x + r1y * r1y);
    // A flip is a negative scale.
    if (r0x * r1y - r0y * r1x < 0) {
        if (r0x < r1y) d.sx = -d.sx;
        else d.sy = -d.sy;
    }
    if (d.sx) r0x /= d.sx, r0y /= d.sx;
    if (d.sy) r1x /= d.sy, r1y /= d.sy;
    double angle = std::atan2(r0y, r0x);
    if (angle) {
        // What's left once the rotation is taken out.
        double sn = -r0y, cs = r0x;
        double m11 = r0x, m12 = r0y, m21 = r1x, m22 = r1y;
        r0x = cs * m11 + sn * m21;
        r0y = cs * m12 + sn * m22;
        r1x = -sn * m11 + cs * m21;
        r1y = -sn * m12 + cs * m22;
    }
    d.m11 = r0x, d.m12 = r0y, d.m21 = r1x, d.m22 = r1y;
    d.angle = angle * 180 / M_PI;
    return d;
}

// Section 11.2.3: the rows are the scale times the rotation times
// what's left; the translation is the decomposition's, so recomposing
// gives back the matrix decomposed.
Matrix recompose(const Decomposed& d) {
    double a = radians(d.angle), c = std::cos(a), s = std::sin(a);
    double r00 = c * d.m11 + s * d.m21, r01 = c * d.m12 + s * d.m22;
    double r10 = -s * d.m11 + c * d.m21, r11 = -s * d.m12 + c * d.m22;
    return {d.sx * r00, d.sx * r01, d.sy * r10, d.sy * r11, d.tx, d.ty};
}

Matrix blend_matrices(const Matrix& a, const Matrix& b, double t) {
    Decomposed x = decompose(a), y = decompose(b);
    // Flipped both ways is turned half way round instead.
    if ((x.sx < 0 && y.sy < 0) || (x.sy < 0 && y.sx < 0)) {
        x.sx = -x.sx, x.sy = -x.sy;
        x.angle += x.angle < 0 ? 180 : -180;
    }
    // Not the long way round.
    if (!x.angle) x.angle = 360;
    if (!y.angle) y.angle = 360;
    if (std::abs(x.angle - y.angle) > 180) {
        if (x.angle > y.angle) x.angle -= 360;
        else y.angle -= 360;
    }
    Decomposed r{lerp(x.tx, y.tx, t),       lerp(x.ty, y.ty, t),   lerp(x.sx, y.sx, t),
                 lerp(x.sy, y.sy, t),       lerp(x.angle, y.angle, t), lerp(x.m11, y.m11, t),
                 lerp(x.m12, y.m12, t),     lerp(x.m21, y.m21, t), lerp(x.m22, y.m22, t)};
    return recompose(r);
}

// A function that leaves things where they are, of the same kind.
TransformFunction identity(const TransformFunction& f) {
    using K = TransformFunction::Kind;
    TransformFunction i{f.kind, {}, Px{0}, Px{0}};
    if (f.kind == K::Matrix) i.values = {1, 0, 0, 1, 0, 0};
    if (f.kind == K::Scale) i.values = {1, 1};
    return i;
}

// Section 9: none against a list is that list's identities, a shorter
// list padded with them; functions of the same kind go pair by pair,
// and from the first that differ, the rest as matrices (section 11).
std::optional<std::vector<TransformFunction>> blend(std::vector<TransformFunction> a, std::vector<TransformFunction> b,
                                                    double t) {
    using K = TransformFunction::Kind;
    for (size_t i = a.size(); i < b.size(); i++) a.push_back(identity(b[i]));
    for (size_t i = b.size(); i < a.size(); i++) b.push_back(identity(a[i]));
    std::vector<TransformFunction> out;
    size_t i = 0;
    for (; i < a.size() && a[i].kind == b[i].kind && a[i].kind != K::Matrix; i++) {
        TransformFunction f{a[i].kind, {}, Px{0}, Px{0}};
        for (int k = 0; k < 6; k++) f.values[k] = lerp(a[i].values[k], b[i].values[k], t);
        f.x = blend(a[i].x, b[i].x, t, false);
        f.y = blend(a[i].y, b[i].y, t, false);
        out.push_back(f);
    }
    if (i == a.size()) return out;
    auto rest = [i](const std::vector<TransformFunction>& list) -> std::optional<Matrix> {
        Matrix m{1, 0, 0, 1, 0, 0};
        for (size_t k = i; k < list.size(); k++) {
            auto step = matrix_of(list[k]);
            if (!step) return std::nullopt;
            m = multiply(m, *step);
        }
        return m;
    };
    // shortcut: a percentage translation among the functions that don't
    // match makes the whole discrete, as its matrix needs the box.
    auto x = rest(a), y = rest(b);
    if (!x || !y) return std::nullopt;
    Matrix m = blend_matrices(*x, *y, t);
    out.push_back({K::Matrix, {m[0], m[1], m[2], m[3], m[4], m[5]}, Px{0}, Px{0}});
    return out;
}

// ---- Lists of layers ----

// Repeated to their lowest common multiple.
template <typename T, typename F>
std::optional<std::vector<T>> blend_lists(const std::vector<T>& a, const std::vector<T>& b, F item) {
    if (a.empty() || b.empty()) return std::nullopt;
    size_t n = std::lcm(a.size(), b.size());
    std::vector<T> out;
    for (size_t i = 0; i < n; i++) {
        auto r = item(a[i % a.size()], b[i % b.size()]);
        if (!r) return std::nullopt;
        out.push_back(*r);
    }
    return out;
}

// From the right or bottom, an offset is 100% less it from the left or
// top.
LengthPercentage from_start(const LengthPercentage& v, bool from_end) {
    if (!from_end) return v;
    using Op = CalcNode::Op;
    return Calc{std::make_shared<CalcNode>(Op::Sum, 0, 0,
                                           std::vector<CalcNode>{CalcNode(Op::Value, 0, 100),
                                                                 CalcNode(Op::Product, 0, 0, {*node_of(v), CalcNode(Op::Value, -1)})}),
                false};
}

std::optional<BackgroundPosition> blend(const BackgroundPosition& a, const BackgroundPosition& b, double t) {
    if (a.from_right == b.from_right && a.from_bottom == b.from_bottom)
        return BackgroundPosition{blend(a.x, b.x, t, false), blend(a.y, b.y, t, false), a.from_right, a.from_bottom};
    return BackgroundPosition{blend(from_start(a.x, a.from_right), from_start(b.x, b.from_right), t, false),
                              blend(from_start(a.y, a.from_bottom), from_start(b.y, b.from_bottom), t, false)};
}

// Sizes, axis by axis, where both give one; cover, contain and auto
// only swap.
std::optional<BackgroundSize> blend(const BackgroundSize& a, const BackgroundSize& b, double t) {
    if (a.kind != BackgroundSize::Kind::Size || b.kind != BackgroundSize::Kind::Size) return std::nullopt;
    BackgroundSize out;
    for (int i = 0; i < 2; i++) {
        if (a.size[i].has_value() != b.size[i].has_value()) return std::nullopt;
        if (a.size[i]) out.size[i] = blend(*a.size[i], *b.size[i], t, true);
    }
    return out;
}

// The shorter list gains transparent shadows of no size; inset and
// outset don't mix.
std::optional<std::vector<Shadow>> blend(std::vector<Shadow> a, std::vector<Shadow> b, double t) {
    auto pad = [](std::vector<Shadow>& shorter, const std::vector<Shadow>& longer) {
        for (size_t i = shorter.size(); i < longer.size(); i++)
            shorter.push_back({0, 0, 0, 0, {0, 0, 0, 0}, longer[i].inset});
    };
    pad(a, b);
    pad(b, a);
    std::vector<Shadow> out;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].inset != b[i].inset) return std::nullopt;
        out.push_back({lerp(a[i].x, b[i].x, t), lerp(a[i].y, b[i].y, t), std::max(0.0, lerp(a[i].blur, b[i].blur, t)),
                       lerp(a[i].spread, b[i].spread, t), blend(a[i].colour, b[i].colour, t), a[i].inset});
    }
    return out;
}

// ---- The properties ----

using Interpolate = std::function<bool(const ComputedStyle&, const ComputedStyle&, double, ComputedStyle&)>;

template <typename Field>
Interpolate number(Field field, double min = -INFINITY, double max = INFINITY) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        field(out) = std::clamp(lerp(field(a), field(b), t), min, max);
        return true;
    };
}
template <typename Field>
Interpolate integer(Field field, double min = -INFINITY, double max = INFINITY) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        field(out) = static_cast<int>(std::round(std::clamp(lerp(field(a), field(b), t), min, max)));
        return true;
    };
}
template <typename Field>
Interpolate colour(Field field) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        field(out) = blend(field(a), field(b), t);
        return true;
    };
}
// An optional value: none, or auto, only swaps.
template <typename Field, typename Blend>
Interpolate optional(Field field, Blend blend_value) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        const auto &x = field(a), &y = field(b);
        if (!x || !y) return false;
        field(out) = blend_value(*x, *y, t);
        return true;
    };
}
template <typename Field>
Interpolate lp(Field field, bool non_negative) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        field(out) = blend(field(a), field(b), t, non_negative);
        return true;
    };
}
// A length-percentage among keywords, which only swap.
template <typename Field>
Interpolate lp_or(Field field, bool non_negative) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        auto r = blend_lp_or(field(a), field(b), t, non_negative);
        if (!r) return false;
        field(out) = *r;
        return true;
    };
}
template <typename Field, typename Blend>
Interpolate maybe(Field field, Blend blend_value) {
    return [=](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
        auto r = blend_value(field(a), field(b), t);
        if (!r) return false;
        field(out) = *r;
        return true;
    };
}

#define FIELD(expr) [](auto& s) -> auto& { return s.expr; }

const std::unordered_map<std::u32string, Interpolate>& interpolators() {
    static const auto map = [] {
        std::unordered_map<std::u32string, Interpolate> m;
        static const char32_t* const sides[] = {U"top", U"right", U"bottom", U"left"};
        static const char32_t* const corners[] = {U"top-left", U"top-right", U"bottom-right", U"bottom-left"};
        for (int i = 0; i < 4; i++) {
            std::u32string side = sides[i];
            m[side] = lp_or([i](auto& s) -> auto& { return s.inset[i]; }, false);
            m[U"margin-" + side] = lp_or([i](auto& s) -> auto& { return s.margin[i]; }, false);
            m[U"padding-" + side] = lp([i](auto& s) -> auto& { return s.padding[i]; }, true);
            m[U"border-" + side + U"-width"] = number([i](auto& s) -> auto& { return s.border_width[i]; }, 0);
            m[U"border-" + side + U"-color"] = colour([i](auto& s) -> auto& { return s.border_color[i]; });
            m[U"border-" + std::u32string(corners[i]) + U"-radius"] =
                lp([i](auto& s) -> auto& { return s.border_radius[i]; }, true);
        }
        m[U"color"] = colour(FIELD(color));
        m[U"background-color"] = colour(FIELD(background_color));
        m[U"outline-color"] = colour(FIELD(outline_color));
        m[U"text-decoration-color"] = colour(FIELD(text_decoration_color));
        m[U"accent-color"] = optional(FIELD(accent_color), [](const Rgba& a, const Rgba& b, double t) { return blend(a, b, t); });
        m[U"fill"] = optional(FIELD(fill), [](const Rgba& a, const Rgba& b, double t) { return blend(a, b, t); });
        m[U"stroke"] = optional(FIELD(stroke), [](const Rgba& a, const Rgba& b, double t) { return blend(a, b, t); });

        m[U"opacity"] = number(FIELD(opacity), 0, 1);
        m[U"fill-opacity"] = number(FIELD(fill_opacity), 0, 1);
        m[U"stroke-opacity"] = number(FIELD(stroke_opacity), 0, 1);
        m[U"flex-grow"] = number(FIELD(flex_grow), 0);
        m[U"flex-shrink"] = number(FIELD(flex_shrink), 0);
        m[U"font-size"] = number(FIELD(font_size), 0);
        m[U"letter-spacing"] = number(FIELD(letter_spacing));
        m[U"outline-width"] = number(FIELD(outline_width), 0);
        m[U"outline-offset"] = number(FIELD(outline_offset));
        m[U"font-weight"] = integer(FIELD(font_weight), 1, 1000);
        m[U"order"] = integer(FIELD(order));
        m[U"z-index"] = optional(FIELD(z_index), [](int a, int b, double t) { return static_cast<int>(std::round(lerp(a, b, t))); });
        m[U"text-underline-offset"] = optional(FIELD(text_underline_offset), lerp);
        m[U"border-spacing"] = [](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
            out.border_spacing_horizontal = std::max(0.0, lerp(a.border_spacing_horizontal, b.border_spacing_horizontal, t));
            out.border_spacing_vertical = std::max(0.0, lerp(a.border_spacing_vertical, b.border_spacing_vertical, t));
            return true;
        };
        // A number with a number, a length with a length; normal swaps.
        m[U"line-height"] = maybe(FIELD(line_height), [](const LineHeight& a, const LineHeight& b, double t) -> std::optional<LineHeight> {
            if (auto *x = std::get_if<double>(&a), *y = std::get_if<double>(&b); x && y) return std::max(0.0, lerp(*x, *y, t));
            if (auto *x = std::get_if<Px>(&a), *y = std::get_if<Px>(&b); x && y) return Px{std::max(0.0, lerp(x->v, y->v, t))};
            return std::nullopt;
        });

        for (auto [name, field] : {std::pair{U"width", &ComputedStyle::width}, {U"height", &ComputedStyle::height},
                                   {U"min-width", &ComputedStyle::min_width}, {U"min-height", &ComputedStyle::min_height}})
            m[name] = lp_or([field](auto& s) -> auto& { return s.*field; }, true);
        m[U"max-width"] = lp_or(FIELD(max_width), true);
        m[U"max-height"] = lp_or(FIELD(max_height), true);
        m[U"flex-basis"] = lp_or(FIELD(flex_basis), true);
        m[U"stroke-width"] = lp(FIELD(stroke_width), true);
        m[U"row-gap"] = optional(FIELD(row_gap), [](const LengthPercentage& a, const LengthPercentage& b, double t) { return blend(a, b, t, true); });
        m[U"column-gap"] = optional(FIELD(column_gap), [](const LengthPercentage& a, const LengthPercentage& b, double t) { return blend(a, b, t, true); });
        m[U"transform-origin"] = [](const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
            for (int i = 0; i < 2; i++) out.transform_origin[i] = blend(a.transform_origin[i], b.transform_origin[i], t, false);
            return true;
        };

        m[U"transform"] = maybe(FIELD(transform), [](const auto& a, const auto& b, double t) { return blend(a, b, t); });
        m[U"box-shadow"] = maybe(FIELD(box_shadow), [](const auto& a, const auto& b, double t) { return blend(a, b, t); });
        m[U"background-position"] = maybe(FIELD(background_position), [](const auto& a, const auto& b, double t) {
            return blend_lists(a, b, [t](const BackgroundPosition& x, const BackgroundPosition& y) { return blend(x, y, t); });
        });
        m[U"background-size"] = maybe(FIELD(background_size), [](const auto& a, const auto& b, double t) {
            return blend_lists(a, b, [t](const BackgroundSize& x, const BackgroundSize& y) { return blend(x, y, t); });
        });
        return m;
    }();
    return map;
}

#undef FIELD

const std::vector<const Interpolate*>& by_id() {
    static const auto table = [] {
        std::vector<const Interpolate*> out(property_count(), nullptr);
        for (const auto& [name, f] : interpolators())
            for (PropertyId id : longhands_of(name))
                if (longhands_of(name).size() == 1) out[id] = &f;
        return out;
    }();
    return table;
}

}  // namespace

bool interpolate(PropertyId id, const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
    const Interpolate* f = by_id()[id];
    return f && (*f)(a, b, t, out);
}

bool interpolable(PropertyId id) { return by_id()[id] != nullptr; }

bool transitionable(PropertyId id, const ComputedStyle& a, const ComputedStyle& b) {
    ComputedStyle scratch;
    return interpolate(id, a, b, 0.5, scratch);
}

bool property_equal(PropertyId id, const ComputedStyle& a, const ComputedStyle& b) {
    ComputedStyle x, y;
    copy_property(id, x, a);
    copy_property(id, y, b);
    return x == y;
}

// ---- Easing (CSS Easing 1) ----

double EasingFunction::operator()(double t) const {
    if (kind == Kind::Steps) {
        // Section 4.1's steps, without the before flag.
        double step = std::floor(t * steps);
        if (position == StepPosition::JumpStart || position == StepPosition::JumpBoth) step += 1;
        if (t >= 0 && step < 0) step = 0;
        int jumps = position == StepPosition::JumpBoth ? steps + 1 : position == StepPosition::JumpNone ? steps - 1 : steps;
        if (t <= 1 && step > jumps) step = jumps;
        return step / jumps;
    }
    // The curve's y where its x is t: x(s) solved for s by Newton's
    // method, then by bisection.
    if (t <= 0 || t >= 1) return t;
    auto bez = [](double p1, double p2, double s) { return ((1 + 3 * p1 - 3 * p2) * s + (3 * p2 - 6 * p1)) * s * s + 3 * p1 * s; };
    auto dx = [&](double s) { return (3 * (1 + 3 * x1 - 3 * x2) * s + 2 * (3 * x2 - 6 * x1)) * s + 3 * x1; };
    double s = t;
    for (int i = 0; i < 8; i++) {
        double err = bez(x1, x2, s) - t;
        if (std::abs(err) < 1e-7) return bez(y1, y2, s);
        double d = dx(s);
        if (std::abs(d) < 1e-6) break;
        s -= err / d;
    }
    double lo = 0, hi = 1;
    s = t;
    while (lo < hi && hi - lo > 1e-7) {
        double x = bez(x1, x2, s);
        if (std::abs(x - t) < 1e-7) break;
        (t > x ? lo : hi) = s;
        s = (lo + hi) / 2;
    }
    return bez(y1, y2, s);
}

}  // namespace css
