// Stacking contexts and the layers in them (CSS 2.1 section 9.9.1 and
// Appendix E, CSS Positioned Layout 3 section 2.2), which paint and hit
// testing both go by.

#include <algorithm>
#include <cmath>

#include "layout/internal.h"
#include "layout/layout.h"

namespace layout {

namespace {

bool in_flex_or_grid(const BlockBox& box) {
    return box.parent && (internal::is_flex_container(*box.parent) || internal::is_grid_container(*box.parent)) &&
           !box.is_out_of_flow();
}


bool is_ancestor(const BlockBox& a, const BlockBox& b) {
    for (const BlockBox* p = b.parent; p; p = p->parent)
        if (p == &a) return true;
    return false;
}


Matrix multiply(const Matrix& a, const Matrix& b) {
    return {a[0] * b[0] + a[2] * b[1],        a[1] * b[0] + a[3] * b[1],
            a[0] * b[2] + a[2] * b[3],        a[1] * b[2] + a[3] * b[3],
            a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]};
}

double radians(double degrees) { return degrees * M_PI / 180; }

void collect(const BlockBox& box, std::vector<const BlockBox*>& layers) {
    for_each_child(box, [&](const BlockBox& child) {
        // The top layer is painted after the root's stacking context.
        if (child.in_top_layer()) return;
        if (is_layer(child)) {
            layers.push_back(&child);
            // A positioned box with z-index auto paints as if it made a
            // stacking context, but what's positioned in it, and the
            // stacking contexts in it, belong to the one it's in.
            if (creates_stacking_context(child)) return;
        }
        collect(child, layers);
    });
}

}  // namespace

bool clips(const BlockBox& box) {
    return box.style->overflow_x != css::Overflow::Visible || box.style->overflow_y != css::Overflow::Visible;
}

const BlockBox* containing_box(const BlockBox& box) {
    bool fixed = box.style->position == css::Position::Fixed;
    if (!fixed && box.style->position != css::Position::Absolute) return box.parent;
    for (const BlockBox* p = box.parent; p; p = p->parent)
        if (is_transformed(*p) || (!fixed && (p->style->position != css::Position::Static || !p->parent))) return p;
    return nullptr;
}

bool creates_stacking_context(const BlockBox& box) {
    const auto& s = *box.style;
    if (!box.parent || box.in_top_layer()) return true;
    // CSS Color 4's opacity, CSS Transforms 1's transform and CSS Masking
    // 1's clip-path.
    if (s.opacity < 1 || is_transformed(box) || s.clip_path) return true;
    switch (s.position) {
    case css::Position::Fixed:
    case css::Position::Sticky: return true;
    case css::Position::Relative:
    case css::Position::Absolute: return s.z_index.has_value();
    case css::Position::Static: return s.z_index && in_flex_or_grid(box);
    }
    return false;
}

std::optional<Matrix> transform_of(const BlockBox& box) {
    const auto& s = *box.style;
    if (s.transform.empty()) return std::nullopt;
    paint::Rect r = page_rect(box);
    auto lp = [](const css::LengthPercentage& v, double basis) {
        if (auto* px = std::get_if<css::Px>(&v)) return px->v;
        if (auto* c = std::get_if<css::Calc>(&v)) return c->resolve(basis);
        return std::get<css::Percent>(v).v * basis / 100;
    };
    double ox = r.x + lp(s.transform_origin[0], r.width), oy = r.y + lp(s.transform_origin[1], r.height);
    Matrix m{1, 0, 0, 1, ox, oy};
    using K = css::TransformFunction::Kind;
    for (const auto& f : s.transform) {
        Matrix step{1, 0, 0, 1, 0, 0};
        const auto& v = f.values;
        switch (f.kind) {
        case K::Matrix: step = {v[0], v[1], v[2], v[3], v[4], v[5]}; break;
        case K::Translate: step = {1, 0, 0, 1, lp(f.x, r.width), lp(f.y, r.height)}; break;
        case K::Scale: step = {v[0], 0, 0, v[1], 0, 0}; break;
        case K::Rotate: {
            double a = radians(v[0]);
            step = {std::cos(a), std::sin(a), -std::sin(a), std::cos(a), 0, 0};
            break;
        }
        case K::Skew: step = {1, std::tan(radians(v[1])), std::tan(radians(v[0])), 1, 0, 0}; break;
        }
        m = multiply(m, step);
    }
    return multiply(m, Matrix{1, 0, 0, 1, -ox, -oy});
}

std::optional<Matrix> inverse(const Matrix& m) {
    double det = m[0] * m[3] - m[1] * m[2];
    if (det == 0) return std::nullopt;
    return Matrix{m[3] / det,  -m[1] / det, -m[2] / det, m[0] / det, (m[2] * m[5] - m[3] * m[4]) / det,
                  (m[1] * m[4] - m[0] * m[5]) / det};
}

std::optional<std::pair<paint::Rect, paint::Radii>> clip_path_of(const BlockBox& box) {
    const auto& clip = box.style->clip_path;
    if (!clip) return std::nullopt;
    paint::Rect r = page_rect(box);
    auto lp = [](const css::LengthPercentage& v, double basis) {
        if (auto* px = std::get_if<css::Px>(&v)) return px->v;
        if (auto* c = std::get_if<css::Calc>(&v)) return c->resolve(basis);
        return std::get<css::Percent>(v).v * basis / 100;
    };
    // Its insets are of the border box, the reference box; insets past
    // it leave nothing.
    double top = lp(clip->inset[css::kTop], r.height), bottom = lp(clip->inset[css::kBottom], r.height);
    double left = lp(clip->inset[css::kLeft], r.width), right = lp(clip->inset[css::kRight], r.width);
    paint::Rect rect{r.x + left, r.y + top, std::max(0.0, r.width - left - right), std::max(0.0, r.height - top - bottom)};
    paint::Radii radii;
    for (int i = 0; i < 4; i++) radii[i] = lp(clip->radii[i], std::min(rect.width, rect.height));
    return std::pair{rect, radii};
}

bool is_layer(const BlockBox& box) {
    return box.parent && (box.style->position != css::Position::Static || creates_stacking_context(box));
}

int stack_level(const BlockBox& box) {
    if (box.style->position == css::Position::Static && !in_flex_or_grid(box)) return 0;
    return box.style->z_index.value_or(0);
}

bool paints_atomically(const BlockBox& box) {
    return internal::is_atomic_inline(box) || in_flex_or_grid(box);
}

std::vector<const BlockBox*> layers_of(const BlockBox& context) {
    std::vector<const BlockBox*> layers;
    collect(context, layers);
    std::stable_sort(layers.begin(), layers.end(),
                     [](const BlockBox* a, const BlockBox* b) { return stack_level(*a) < stack_level(*b); });
    return layers;
}

std::vector<paint::Rect> layer_clips(const BlockBox& layer, const BlockBox& context) {
    // The boxes that clip it are those that clip and are on its chain of
    // containing blocks, up to the context (CSS 2.1 section 11.1.1).
    std::vector<paint::Rect> rects;
    for (const BlockBox* b = containing_box(layer); b; b = containing_box(*b)) {
        if (b != &context && !is_ancestor(context, *b)) break;
        if (clips(*b)) {
            paint::Rect r = page_rect(*b);
            rects.push_back({r.x + b->border[css::kLeft], r.y + b->border[css::kTop],
                             r.width - b->border[css::kLeft] - b->border[css::kRight],
                             r.height - b->border[css::kTop] - b->border[css::kBottom]});
        }
        if (b == &context) break;
    }
    std::reverse(rects.begin(), rects.end());
    return rects;
}

}  // namespace layout
