// Positioning, after normal flow (CSS Positioned Layout 3): relative and
// sticky offsets, and absolutely positioned boxes laid out against their
// containing blocks. Boxes are visited in tree order, so a containing
// block is placed before anything in it.

#include <algorithm>
#include <unordered_map>

#include "layout/internal.h"
#include "layout/layout.h"

namespace layout {

namespace internal {

namespace {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;

paint::Rect padding_box(const BlockBox& box) {
    paint::Rect r = page_rect(box);
    return {r.x + box.border[kLeft], r.y + box.border[kTop], r.width - box.border[kLeft] - box.border[kRight],
            r.height - box.border[kTop] - box.border[kBottom]};
}

paint::Rect content_box(const BlockBox& box) {
    paint::Rect r = padding_box(box);
    return {r.x + box.padding[kLeft], r.y + box.padding[kTop], r.width - box.padding[kLeft] - box.padding[kRight],
            r.height - box.padding[kTop] - box.padding[kBottom]};
}

paint::Rect unite(paint::Rect a, paint::Rect b) {
    double x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    double x1 = std::max(a.x + a.width, b.x + b.width), y1 = std::max(a.y + a.height, b.y + b.height);
    return {x0, y0, x1 - x0, y1 - y0};
}

// A scroll container: overflow other than visible or clip.
bool scrolls(const css::ComputedStyle& s) {
    auto is = [](css::Overflow o) { return o != css::Overflow::Visible && o != css::Overflow::Clip; };
    return is(s.overflow_x) || is(s.overflow_y);
}

class Positioner {
public:
    Positioner(double viewport_width, double viewport_height) : vw_(viewport_width), vh_(viewport_height) {}

    void visit(BlockBox& box) {
        if (box.is_out_of_flow()) place(box);
        offset(box);
        if (box.element && box.pseudo == BlockBox::Pseudo::None) blocks_[box.element] = &box;
        if (!box.inline_pieces.empty()) {
            paint::Rect at = page_rect(box);
            for (const InlinePiece& piece : box.inline_pieces) {
                const auto& b = piece.box->style->border_width;
                paint::Rect r{at.x + piece.rect.x + (piece.start_edge ? b[kLeft] : 0), at.y + piece.rect.y + b[kTop],
                              piece.rect.width - (piece.start_edge ? b[kLeft] : 0) - (piece.end_edge ? b[kRight] : 0),
                              piece.rect.height - b[kTop] - b[kBottom]};
                auto [it, added] = inlines_.try_emplace(piece.box->element, Inline{piece.box->style, r});
                if (!added) it->second.padding_box = unite(it->second.padding_box, r);
            }
        }
        for (auto& child : box.children) visit(*child);
        for (auto& item : box.inline_content) {
            if (auto* atomic = std::get_if<Atomic>(&item)) visit(*atomic->box);
            if (auto* oof = std::get_if<OutOfFlow>(&item)) visit(*oof->box);
        }
    }

private:
    // A relatively positioned box moved by its insets, the start ones
    // winning (section 3.3); a sticky one by as much as keeps it in its
    // scrollport (section 3.4).
    void offset(BlockBox& box) {
        box.offset_x = box.offset_y = 0;
        box.sticky.reset();
        const auto& s = *box.style;
        if (s.position == css::Position::Relative) {
            double cb_width = box.parent ? box.parent->content_width() : vw_;
            double cb_height = box.parent ? content_box(*box.parent).height : vh_;
            auto left = resolve(s.inset[kLeft], cb_width), right = resolve(s.inset[kRight], cb_width);
            auto top = resolve(s.inset[kTop], cb_height), bottom = resolve(s.inset[kBottom], cb_height);
            box.offset_x = left ? *left : right ? -*right : 0;
            box.offset_y = top ? *top : bottom ? -*bottom : 0;
        } else if (s.position == css::Position::Sticky) {
            stick(box);
        }
    }

    void stick(BlockBox& box) {
        const auto& s = *box.style;
        paint::Rect at = page_rect(box);
        paint::Rect cb = box.parent ? content_box(*box.parent) : paint::Rect{0, 0, vw_, vh_};
        const BlockBox* scroller = box.parent;
        while (scroller && !scrolls(*scroller->style)) scroller = scroller->parent;
        paint::Rect view = scroller ? padding_box(*scroller) : paint::Rect{0, 0, vw_, vh_};
        // Its insets are of its scrollport's size.
        auto axis = [&](double start, double end, int start_side, int end_side, double cb_start, double cb_end,
                        double view_size) {
            if (std::holds_alternative<css::Auto>(s.inset[start_side]) &&
                std::holds_alternative<css::Auto>(s.inset[end_side]))
                return std::optional<paint::Sticky>();
            return std::optional<paint::Sticky>(paint::Sticky{
                start, end, resolve(s.inset[start_side], view_size), resolve(s.inset[end_side], view_size),
                cb_start - (start - box.margin[start_side]), cb_end - (end + box.margin[end_side])});
        };
        // The window only scrolls up and down; any other scrollport, here,
        // is never scrolled, so its offsets are known now.
        if (auto x = axis(at.x, at.x + at.width, kLeft, kRight, cb.x, cb.x + cb.width, view.width))
            box.offset_x = x->offset(view.x, view.x + view.width);
        if (auto y = axis(at.y, at.y + at.height, kTop, kBottom, cb.y, cb.y + cb.height, view.height)) {
            if (scroller) box.offset_y = y->offset(view.y, view.y + view.height);
            else box.sticky = y;
        }
    }

    // Its containing block's padding box (section 2.1): the viewport for a
    // fixed box; for an absolute one, the nearest positioned ancestor's,
    // which for an inline element is round all its pieces, else the
    // initial containing block.
    paint::Rect containing_block(const BlockBox& box) {
        paint::Rect viewport{0, 0, vw_, vh_};
        // In the top layer, an absolute box's is the initial containing
        // block (CSS Positioned Layout 4 section 3.1).
        if (box.in_top_layer()) return viewport;
        // A transformed ancestor is the containing block of either (CSS
        // Transforms 1 section 6).
        bool fixed = box.style->position == css::Position::Fixed;
        for (const dom::Node* n = box.element->flat_parent(); n; n = n->flat_parent()) {
            const dom::Element* e = n->as_element();
            if (!e) continue;
            if (auto it = blocks_.find(e); it != blocks_.end()) {
                if (is_transformed(*it->second) || (!fixed && it->second->style->position != css::Position::Static))
                    return padding_box(*it->second);
                if (fixed) continue;
            } else if (auto in = inlines_.find(e); !fixed && in != inlines_.end()) {
                if (in->second.style->position != css::Position::Static) return in->second.padding_box;
            }
        }
        return viewport;
    }

    // Section 4's layout with normal self-alignment, which is CSS 2.1
    // sections 10.3.7 and 10.6.4: the containing block less the insets,
    // an auto inset taking the static position, or 0 opposite another
    // auto one; the box sized and placed in what's left.
    void place(BlockBox& box) {
        const auto& s = *box.style;
        paint::Rect cb = containing_block(box);
        paint::Rect parent = box.parent ? page_rect(*box.parent) : paint::Rect{0, 0, 0, 0};
        double cbx = cb.x - parent.x, cby = cb.y - parent.y;
        auto left = resolve(s.inset[kLeft], cb.width), right = resolve(s.inset[kRight], cb.width);
        auto top = resolve(s.inset[kTop], cb.height), bottom = resolve(s.inset[kBottom], cb.height);
        // In the top layer, its static position is the containing block's
        // corner.
        double static_left = box.in_top_layer() ? 0 : box.static_x - cbx;
        double static_top = box.in_top_layer() ? 0 : box.static_y - cby;
        auto ml = resolve(s.margin[kLeft], cb.width), mr = resolve(s.margin[kRight], cb.width);
        auto mt = resolve(s.margin[kTop], cb.width), mb = resolve(s.margin[kBottom], cb.width);

        set_edges(box, cb.width);
        double frame_h = box.border[kLeft] + box.padding[kLeft] + box.border[kRight] + box.padding[kRight];
        double frame_v = box.border[kTop] + box.padding[kTop] + box.border[kBottom] + box.padding[kBottom];
        bool border_box = s.box_sizing == css::BoxSizing::BorderBox;
        // Replaced elements and tables size themselves; others are
        // stretched between two insets, else fit their content
        // (section 4.1).
        bool sized_by_self = is_replaced(box) || box.table_part<BlockBox::TableWrapper>();

        SizeOverride size;
        if (!sized_by_self) {
            double available = cb.width - (left ? *left : right ? 0 : static_left) - right.value_or(0) -
                               ml.value_or(0) - mr.value_or(0);
            if (auto w = resolve(s.width, cb.width)) {
                size.width = border_box ? *w : *w + frame_h;
            } else if (auto w = intrinsic_width(box, s.width, available)) {
                size.width = *w;
            } else if (left && right) {
                size.width = cb.width - *left - *right - ml.value_or(0) - mr.value_or(0);
            } else {
                Intrinsic in = intrinsic_widths(box);
                size.width = std::min(std::max(in.min, available), in.max);
            }
            size.width = std::max(0.0, *size.width);
            if (std::holds_alternative<css::Auto>(s.height) && top && bottom) {
                double h = cb.height - *top - *bottom - mt.value_or(0) - mb.value_or(0);
                auto content = [&](double v) { return border_box ? v : v + frame_v; };
                if (auto max = resolve(s.max_height, cb.height)) h = std::min(h, content(*max));
                if (auto min = resolve(s.min_height, cb.height)) h = std::max(h, content(*min));
                size.height = std::max(frame_v, h);
            }
        }
        layout_block(box, cb.width, cb.height, true, sized_by_self ? nullptr : &size);

        // Auto margins share what's left between two insets, the start
        // one taking none if that's negative across the line (section
        // 4.2); otherwise they're 0.
        auto margins = [](std::optional<double> start, std::optional<double> end, std::optional<double> inset_start,
                          std::optional<double> inset_end, double cb_size, double size, bool inline_axis) {
            if (!inset_start || !inset_end) return std::pair{start.value_or(0), end.value_or(0)};
            double rest = cb_size - *inset_start - *inset_end - size;
            if (!start && !end) {
                if (rest < 0 && inline_axis) return std::pair{0.0, rest};
                return std::pair{rest / 2, rest / 2};
            }
            if (!start) return std::pair{rest - *end, *end};
            if (!end) return std::pair{*start, rest - *start};
            return std::pair{*start, *end};
        };
        std::tie(box.margin[kLeft], box.margin[kRight]) = margins(ml, mr, left, right, cb.width, box.width, true);
        std::tie(box.margin[kTop], box.margin[kBottom]) = margins(mt, mb, top, bottom, cb.height, box.height, false);

        // The start inset wins when both are given.
        box.x = left    ? cbx + *left + box.margin[kLeft]
                : right ? cbx + cb.width - *right - box.margin[kRight] - box.width
                        : cbx + static_left + box.margin[kLeft];
        box.y = top      ? cby + *top + box.margin[kTop]
                : bottom ? cby + cb.height - *bottom - box.margin[kBottom] - box.height
                         : cby + static_top + box.margin[kTop];
    }

    struct Inline {
        const css::ComputedStyle* style;
        paint::Rect padding_box;  // round its pieces so far
    };

    double vw_, vh_;
    std::unordered_map<const dom::Element*, BlockBox*> blocks_;
    std::unordered_map<const dom::Element*, Inline> inlines_;
};

}  // namespace

void position_boxes(BlockBox& root, double viewport_width, double viewport_height) {
    Positioner(viewport_width, viewport_height).visit(root);
}

}  // namespace internal

double document_height(const BlockBox& root) {
    double bottom = root.y + root.height + root.margin[css::kBottom];
    // What overflows a box that clips can't be scrolled to, nor can a
    // fixed box, which stays in the window.
    auto walk = [&](auto& self, const BlockBox& box, double y) -> void {
        if (box.style->position == css::Position::Fixed) return;
        double top = y + box.y + box.offset_y;
        bottom = std::max(bottom, top + box.height);
        if (box.style->overflow_x != css::Overflow::Visible || box.style->overflow_y != css::Overflow::Visible) return;
        for (const auto& child : box.children) self(self, *child, top);
        for (const auto& item : box.inline_content) {
            if (auto* atomic = std::get_if<Atomic>(&item)) self(self, *atomic->box, top);
            if (auto* oof = std::get_if<OutOfFlow>(&item)) self(self, *oof->box, top);
        }
    };
    walk(walk, root, 0);
    return bottom;
}

}  // namespace layout
