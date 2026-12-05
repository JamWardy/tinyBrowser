// Finding what's where on a laid-out page: the node under a point, and
// a text control's caret and selection.

#include <algorithm>
#include <cmath>

#include "layout/internal.h"
#include "layout/layout.h"
#include "platform/platform.h"

namespace layout {

namespace {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;

bool inside(double x, double y, double left, double top, double width, double height) {
    return x >= left && x < left + width && y >= top && y < top + height;
}

bool in_clip(const std::vector<paint::Rect>& clips, double x, double y) {
    for (const paint::Rect& r : clips)
        if (!inside(x, y, r.x, r.y, r.width, r.height)) return false;
    return true;
}

// The svg shape at a point, the last drawn first, by SVG 2's
// visiblePainted (section 15.6): a rect's inside where it's filled, a
// rect's or line's stroke where it's stroked.
const dom::Node* hit_svg(const BlockBox& box, double ax, double ay, double x, double y) {
    paint::Rect content{ax + box.border[kLeft] + box.padding[kLeft], ay + box.border[kTop] + box.padding[kTop],
                        box.content_width(),
                        box.height - box.border[kTop] - box.padding[kTop] - box.border[kBottom] - box.padding[kBottom]};
    if (!inside(x, y, content.x, content.y, content.width, content.height)) return nullptr;
    auto m = svg_transform(*box.element, content);
    auto inv = m ? inverse(*m) : std::nullopt;
    if (!inv) return nullptr;
    double ux = (*inv)[0] * x + (*inv)[2] * y + (*inv)[4], uy = (*inv)[1] * x + (*inv)[3] * y + (*inv)[5];
    auto viewport = svg_viewport(*box.element, content);
    for (auto it = box.svg_shapes.rbegin(); it != box.svg_shapes.rend(); ++it) {
        const auto& s = *it->style;
        if (s.pointer_events == css::PointerEvents::None) continue;
        double half = s.stroke ? svg_stroke_width(s, viewport) / 2 : 0;
        if (it->element->local_name() == U"rect") {
            auto r = svg_rect(*it->element, viewport);
            if (!r) continue;
            bool in = ux >= r->x && ux < r->x + r->width && uy >= r->y && uy < r->y + r->height;
            bool on_stroke = half > 0 && ux >= r->x - half && ux < r->x + r->width + half && uy >= r->y - half &&
                             uy < r->y + r->height + half &&
                             !(ux >= r->x + half && ux < r->x + r->width - half && uy >= r->y + half &&
                               uy < r->y + r->height - half);
            if ((in && s.fill) || on_stroke) return it->element;
        } else if (half > 0) {
            auto l = svg_line(*it->element, viewport);
            double dx = l.x2 - l.x1, dy = l.y2 - l.y1, length2 = dx * dx + dy * dy;
            double t = length2 > 0 ? std::clamp(((ux - l.x1) * dx + (uy - l.y1) * dy) / length2, 0.0, 1.0) : 0;
            double px = l.x1 + t * dx - ux, py = l.y1 + t * dy - uy;
            if (px * px + py * py <= half * half) return it->element;
        }
    }
    return nullptr;
}

// What's in flow in a box, front first, the layers in it left to their
// stacking context; at is its border box's top left.
const dom::Node* hit_flow(const BlockBox& box, double ax, double ay, double x, double y, bool own) {
    // A box that clips hides what's outside its padding box.
    // pointer-events: none takes a box, or text, out of hit testing, but
    // not what's in it.
    bool hit_self = own && box.element && box.style->pointer_events == css::PointerEvents::Auto;
    if (clips(box) && !inside(x, y, ax + box.border[kLeft], ay + box.border[kTop],
                              box.width - box.border[kLeft] - box.border[kRight],
                              box.height - box.border[kTop] - box.border[kBottom]))
        return hit_self && inside(x, y, ax, ay, box.width, box.height) ? box.element : nullptr;
    // Later boxes are drawn over earlier ones, so they're tried first.
    for (auto it = box.children.rbegin(); it != box.children.rend(); ++it) {
        if (is_layer(**it)) continue;
        if (const dom::Node* n = hit_flow(**it, ax + (*it)->x, ay + (*it)->y, x, y, true)) return n;
    }
    for (const Line& line : box.lines) {
        for (const BlockBox* atomic : line.atomics)
            if (!is_layer(*atomic))
                if (const dom::Node* n = hit_flow(*atomic, ax + atomic->x, ay + atomic->y, x, y, true)) return n;
        if (y < ay + line.top || y >= ay + line.top + line.height) continue;
        for (const TextFragment& f : line.fragments)
            if (x >= ax + f.x && x < ax + f.x + f.width && f.run->node &&
                f.run->style->pointer_events == css::PointerEvents::Auto)
                return f.run->node;
    }
    if (!box.svg_shapes.empty())
        if (const dom::Node* n = hit_svg(box, ax, ay, x, y)) return n;
    if (hit_self && inside(x, y, ax, ay, box.width, box.height)) return box.element;
    return nullptr;
}

struct View {
    double scroll, height;
};

const dom::Node* hit_context(const BlockBox& root, double x, double y, double shift, const View& view);

const dom::Node* hit_layer(const BlockBox& layer, const BlockBox& context, double x, double y, double shift,
                           const View& view) {
    if (!in_clip(layer_clips(layer, context), x, y)) return nullptr;
    if (creates_stacking_context(layer)) return hit_context(layer, x, y, shift, view);
    paint::Rect at = page_rect(layer);
    return hit_flow(layer, at.x, at.y, x, y, true);
}

// A stacking context, in the reverse of its painting order, its point
// moved as the window moves a fixed or sticky one.
const dom::Node* hit_context(const BlockBox& root, double x, double y, double shift, const View& view) {
    bool fixed = root.parent && root.style->position == css::Position::Fixed;
    for (const BlockBox* p = root.parent; p && fixed; p = p->parent) fixed = !is_transformed(*p);
    if (fixed) {
        double dy = view.scroll - shift;
        y -= dy;
        shift += dy;
    } else if (root.sticky) {
        double start = view.scroll - shift;
        double dy = root.sticky->offset(start, start + view.height);
        y -= dy;
        shift += dy;
    }
    // A transform's inverse takes the point into the box's own space,
    // and its clip-path then must hold it.
    if (auto m = transform_of(root)) {
        auto inv = inverse(*m);
        if (!inv) return nullptr;
        double tx = (*inv)[0] * x + (*inv)[2] * y + (*inv)[4], ty = (*inv)[1] * x + (*inv)[3] * y + (*inv)[5];
        x = tx;
        y = ty;
    }
    if (auto clip = clip_path_of(root); clip && !inside(x, y, clip->first.x, clip->first.y, clip->first.width,
                                                          clip->first.height))
        return nullptr;
    std::vector<const BlockBox*> layers = layers_of(root);
    auto first_level = std::find_if(layers.begin(), layers.end(), [](const BlockBox* b) { return stack_level(*b) >= 0; });
    for (auto it = layers.end(); it != first_level;)
        if (const dom::Node* n = hit_layer(**--it, root, x, y, shift, view)) return n;
    paint::Rect at = page_rect(root);
    if (const dom::Node* n = hit_flow(root, at.x, at.y, x, y, false)) return n;
    for (auto it = first_level; it != layers.begin();)
        if (const dom::Node* n = hit_layer(**--it, root, x, y, shift, view)) return n;
    if (root.element && root.style->pointer_events == css::PointerEvents::Auto &&
        inside(x, y, at.x, at.y, at.width, at.height))
        return root.element;
    return nullptr;
}

// From the box's border box.
double content_left(const BlockBox& box) { return box.border[kLeft] + box.padding[kLeft]; }

double prefix_width(const TextFragment& f, size_t count) {
    return platform::text_width(f.font, std::u32string_view(f.text).substr(0, count)) +
           f.run->style->letter_spacing * std::min(count, f.text.size());
}

// The x of an offset on a line.
double x_of(const BlockBox& editor, const Line& line, size_t offset) {
    if (line.fragments.empty()) return content_left(editor);
    for (const TextFragment& f : line.fragments)
        if (offset >= f.start && offset <= f.start + f.text.size()) return f.x + prefix_width(f, offset - f.start);
    if (offset < line.fragments.front().start) return line.fragments.front().x;
    const TextFragment& last = line.fragments.back();
    return last.x + last.width;
}

}  // namespace

const dom::Node* node_at(const BlockBox& root, double x, double y, double scroll_y, double viewport_height) {
    View view{scroll_y, viewport_height};
    // The top layer first, topmost first. A modal dialog makes all but
    // itself inert, so nothing under its ::backdrop is hit (HTML 6.3).
    const dom::Element* blocking = root.element ? root.element->document().blocking_dialog() : nullptr;
    for (auto it = root.children.rbegin(); it != root.children.rend(); ++it) {
        const BlockBox& b = **it;
        if (!b.in_top_layer()) continue;
        if (const dom::Node* n = hit_context(b, x, y, 0, view)) return n;
        if (b.pseudo == BlockBox::Pseudo::Backdrop && b.element == blocking) return nullptr;
    }
    if (blocking) return nullptr;
    return hit_context(root, x, y, 0, view);
}

const BlockBox* box_for(const BlockBox& box, const dom::Element& element) {
    if (box.element == &element && box.pseudo == BlockBox::Pseudo::None) return &box;
    const BlockBox* found = nullptr;
    for_each_child(box, [&](const BlockBox& child) {
        if (!found) found = box_for(child, element);
    });
    return found;
}

namespace {

// The editor functions work relative to the editor's border box, and
// take and give page coordinates.
CaretRect caret_in(const BlockBox& editor, size_t offset) {
    double height = internal::line_height_of(*editor.style);
    if (editor.lines.empty()) return {content_left(editor), editor.border[kTop] + editor.padding[kTop], height};
    // The last line starting at or before it: after a wrap, the caret
    // goes at the start of the next line.
    const Line* line = &editor.lines.front();
    for (const Line& l : editor.lines)
        if (l.text_start <= offset) line = &l;
    // Past the last line's end, after a final newline: a line of its own.
    if (offset > line->text_end) return {content_left(editor), line->top + line->height, height};
    return {x_of(editor, *line, offset), line->top, line->height};
}

}  // namespace

CaretRect caret_rect(const BlockBox& editor, size_t offset) {
    paint::Rect at = page_rect(editor);
    CaretRect c = caret_in(editor, offset);
    return {at.x + c.x, at.y + c.y, c.height};
}

size_t offset_at(const BlockBox& editor, double x, double y) {
    if (editor.lines.empty()) return 0;
    paint::Rect at = page_rect(editor);
    x -= at.x;
    y -= at.y;
    const Line* line = &editor.lines.back();
    for (const Line& l : editor.lines)
        if (y < l.top + l.height) {
            line = &l;
            break;
        }
    size_t best = line->text_start;
    double best_distance = std::fabs(x - x_of(editor, *line, best));
    for (const TextFragment& f : line->fragments) {
        for (size_t k = 0; k <= f.text.size(); k++) {
            double d = std::fabs(x - (f.x + prefix_width(f, k)));
            if (d < best_distance) {
                best_distance = d;
                best = f.start + k;
            }
        }
    }
    return best;
}

std::vector<paint::Rect> selection_rects(const BlockBox& editor, size_t start, size_t end) {
    paint::Rect at = page_rect(editor);
    std::vector<paint::Rect> rects;
    for (const Line& line : editor.lines) {
        size_t a = std::max(start, line.text_start), b = std::min(end, line.text_end);
        if (a >= b) continue;
        double x0 = x_of(editor, line, a), x1 = x_of(editor, line, b);
        rects.push_back({at.x + x0, at.y + line.top, x1 - x0, line.height});
    }
    return rects;
}

}  // namespace layout
