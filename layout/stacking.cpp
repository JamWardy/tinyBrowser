// Stacking contexts and the layers in them (CSS 2.1 section 9.9.1 and
// Appendix E, CSS Positioned Layout 3 section 2.2), which paint and hit
// testing both go by.

#include <algorithm>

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
        if (!fixed && (p->style->position != css::Position::Static || !p->parent)) return p;
    return nullptr;
}

bool creates_stacking_context(const BlockBox& box) {
    const auto& s = *box.style;
    if (!box.parent || box.in_top_layer()) return true;
    // CSS Color 4's opacity.
    if (s.opacity < 1) return true;
    switch (s.position) {
    case css::Position::Fixed:
    case css::Position::Sticky: return true;
    case css::Position::Relative:
    case css::Position::Absolute: return s.z_index.has_value();
    case css::Position::Static: return s.z_index && in_flex_or_grid(box);
    }
    return false;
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
