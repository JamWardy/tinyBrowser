// Replaced elements, which here are img elements showing their image:
// CSS 2.1 sections 10.3.2, 10.4 and 10.6.2, with CSS Box Sizing 4's
// aspect-ratio.

#include <algorithm>
#include <limits>

#include "images/image_element.h"
#include "layout/internal.h"
#include "layout/layout.h"

namespace layout::internal {

namespace {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;

struct Natural {
    std::optional<double> width, height, ratio;
};

// Its natural size and ratio: the decoded image's, or 0 by 0 with no
// ratio while it loads, as Blink's LayoutImage has.
Natural natural_of(const BlockBox& box) {
    // An svg has no natural size here, its width and height attributes
    // being its CSS size; its viewBox gives its ratio.
    if (box.element && is_svg_root(*box.element)) return {std::nullopt, std::nullopt, svg_ratio(*box.element)};
    auto* image = dynamic_cast<const images::ImageElement*>(box.element);
    const images::Decoded* d = image ? image->decoded() : nullptr;
    if (!d) return {0.0, 0.0, std::nullopt};
    double w = d->image().width, h = d->image().height;
    return {w, h, h > 0 ? std::optional<double>(w / h) : std::nullopt};
}

// The ratio its sizes keep (Box Sizing 4 section 4.1): aspect-ratio's,
// unless it says auto and the image has one of its own.
std::optional<double> preferred_ratio(const css::ComputedStyle& s, const Natural& n) {
    if (s.aspect_ratio && !(s.aspect_ratio->natural_first && n.ratio)) return s.aspect_ratio->value;
    return n.ratio;
}

double frame_width(const BlockBox& box) {
    return box.border[kLeft] + box.padding[kLeft] + box.border[kRight] + box.padding[kRight];
}
double frame_height(const BlockBox& box) {
    return box.border[kTop] + box.padding[kTop] + box.border[kBottom] + box.padding[kBottom];
}

// The content-box size, from its width and height properties, the ratio
// and its natural size, then min and max.
// Without a containing block width, for intrinsic widths, percentages
// count as auto.
std::pair<double, double> used_size(const BlockBox& box, std::optional<double> cb_width, std::optional<double> cb_height,
                                    const SizeOverride* size) {
    const auto& s = *box.style;
    double fw = frame_width(box), fh = frame_height(box);
    bool border_box = s.box_sizing == css::BoxSizing::BorderBox;
    auto content_w = [&](double v) { return border_box ? std::max(0.0, v - fw) : v; };
    auto content_h = [&](double v) { return border_box ? std::max(0.0, v - fh) : v; };

    std::optional<double> w = resolve(s.width, cb_width), h = resolve(s.height, cb_height);
    if (w) w = content_w(*w);
    if (h) h = content_h(*h);
    if (size && size->width) w = std::max(0.0, *size->width - fw);
    if (size && size->ignore_height) h.reset();
    if (size && size->height) h = std::max(0.0, *size->height - fh);

    Natural n = natural_of(box);
    std::optional<double> ratio = preferred_ratio(s, n);
    // A ratio given as aspect-ratio alone holds between the box-sizing
    // boxes; with auto, or the image's own, between the content boxes.
    bool ratio_on_border_box = border_box && s.aspect_ratio && !s.aspect_ratio->natural_first && ratio;
    auto height_for = [&](double width) {
        if (!ratio_on_border_box) return width / *ratio;
        return std::max(0.0, (width + fw) / *ratio - fh);
    };
    auto width_for = [&](double height) {
        if (!ratio_on_border_box) return height * *ratio;
        return std::max(0.0, (height + fh) * *ratio - fw);
    };

    double min_w = resolve(s.min_width, cb_width).value_or(0), min_h = resolve(s.min_height, cb_height).value_or(0);
    std::optional<double> max_w = resolve(s.max_width, cb_width), max_h = resolve(s.max_height, cb_height);
    min_w = content_w(min_w);
    min_h = content_h(min_h);
    if (max_w) max_w = std::max(min_w, content_w(*max_w));
    if (max_h) max_h = std::max(min_h, content_h(*max_h));
    double big = std::numeric_limits<double>::infinity();
    double mw = max_w.value_or(big), mh = max_h.value_or(big);

    if (!w && !h) {
        double nw, nh;
        if (n.width && n.height && (*n.width > 0 || *n.height > 0 || !ratio)) {
            nw = *n.width;
            nh = *n.height;
            // aspect-ratio without auto overrides the image's own ratio.
            if (ratio && n.ratio != ratio) nh = height_for(nw);
        } else if (ratio) {
            // A ratio but no size: as wide as the containing block, as
            // CSS 2.1 suggests and Chrome does.
            nw = cb_width ? std::max(0.0, *cb_width - fw) : 300;
            nh = height_for(nw);
        } else {
            nw = 300;
            nh = 150;
        }
        if (!ratio || nw == 0 || nh == 0) return {std::clamp(nw, min_w, mw), std::clamp(nh, min_h, mh)};
        // Section 10.4's table: the constraints resolved keeping the
        // ratio where they allow.
        double rw = nw, rh = nh;
        if (nw > mw && nh > mh) {
            if (mw / nw <= mh / nh) rw = mw, rh = std::max(min_h, mw * nh / nw);
            else rw = std::max(min_w, mh * nw / nh), rh = mh;
        } else if (nw < min_w && nh < min_h) {
            if (min_w / nw <= min_h / nh) rw = std::min(mw, min_h * nw / nh), rh = min_h;
            else rw = min_w, rh = std::min(mh, min_w * nh / nw);
        } else if (nw < min_w && nh > mh) {
            rw = min_w, rh = mh;
        } else if (nw > mw && nh < min_h) {
            rw = mw, rh = min_h;
        } else if (nw > mw) {
            rw = mw, rh = std::max(mw * nh / nw, min_h);
        } else if (nw < min_w) {
            rw = min_w, rh = std::min(min_w * nh / nw, mh);
        } else if (nh > mh) {
            rw = std::max(mh * nw / nh, min_w), rh = mh;
        } else if (nh < min_h) {
            rw = std::min(min_h * nw / nh, mw), rh = min_h;
        }
        return {rw, rh};
    }
    if (w && !h) {
        double cw = std::clamp(*w, min_w, mw);
        double ch = ratio ? height_for(cw) : n.height && *n.height > 0 ? *n.height : 150;
        return {cw, std::clamp(ch, min_h, mh)};
    }
    if (h && !w) {
        double ch = std::clamp(*h, min_h, mh);
        double cw = ratio ? width_for(ch) : n.width && *n.width > 0 ? *n.width : 300;
        return {std::clamp(cw, min_w, mw), ch};
    }
    return {std::clamp(*w, min_w, mw), std::clamp(*h, min_h, mh)};
}

}  // namespace

bool is_replaced(const BlockBox& box) {
    if (box.element && box.pseudo == BlockBox::Pseudo::None && is_svg_root(*box.element)) return true;
    auto* image = dynamic_cast<const images::ImageElement*>(box.element);
    return image && image->potentially_available();
}

BlockResult layout_replaced(BlockBox& box, double cb_width, std::optional<double> cb_height, const SizeOverride* size) {
    const auto& s = *box.style;
    box.lines.clear();
    box.inline_pieces.clear();
    set_edges(box, cb_width);
    auto [w, h] = used_size(box, cb_width, cb_height, size);
    // Its margins as a block's are solved round its width; inline, auto
    // ones are 0 (CSS 2.1 sections 10.3.2 and 10.3.4).
    solve_width(box, cb_width, w);
    box.width = w + frame_width(box);
    if (s.display != css::Display::Block || size) {
        box.margin[kLeft] = resolve(s.margin[kLeft], cb_width).value_or(0);
        box.margin[kRight] = resolve(s.margin[kRight], cb_width).value_or(0);
    }
    box.height = h + frame_height(box);
    BlockResult result;
    box.margin[kTop] = resolve(s.margin[kTop], cb_width).value_or(0);
    box.margin[kBottom] = resolve(s.margin[kBottom], cb_width).value_or(0);
    result.top.add(box.margin[kTop]);
    result.bottom.add(box.margin[kBottom]);
    return result;
}

// Its border-box widths. A percentage width or max-width makes it
// compressible, its min-content 0, as CSS Sizing 3 section 5.2.2 says.
Intrinsic replaced_intrinsic_widths(const BlockBox& box, bool use_width) {
    BlockBox measured;
    css::ComputedStyle style = *box.style;
    if (!use_width) style.width = css::Auto{};
    measured.style = &style;
    measured.element = box.element;
    set_edges(measured, 0);
    double w = used_size(measured, std::nullopt, std::nullopt, nullptr).first + frame_width(measured);
    bool compressible = css::needs_basis(style.width) || css::needs_basis(style.max_width);
    return {compressible ? frame_width(measured) : w, w};
}

}  // namespace layout::internal
