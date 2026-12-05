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

bool clips(const BlockBox& box) {
    return box.style->overflow_x != css::Overflow::Visible || box.style->overflow_y != css::Overflow::Visible;
}

bool inside(double x, double y, double left, double top, double width, double height) {
    return x >= left && x < left + width && y >= top && y < top + height;
}

// at is the box's border box's top left on the page.
const dom::Node* hit(const BlockBox& box, double ax, double ay, double x, double y) {
    // A box that clips hides what's outside its padding box.
    if (clips(box) &&
        !inside(x, y, ax + box.border[kLeft], ay + box.border[kTop],
                box.width - box.border[kLeft] - box.border[kRight], box.height - box.border[kTop] - box.border[kBottom]))
        return box.element && inside(x, y, ax, ay, box.width, box.height) ? box.element : nullptr;
    // Later boxes are drawn over earlier ones, so they're tried first.
    for (auto it = box.children.rbegin(); it != box.children.rend(); ++it)
        if (const dom::Node* n = hit(**it, ax + (*it)->x, ay + (*it)->y, x, y)) return n;
    for (const Line& line : box.lines) {
        for (const BlockBox* atomic : line.atomics)
            if (const dom::Node* n = hit(*atomic, ax + atomic->x, ay + atomic->y, x, y)) return n;
        if (y < ay + line.top || y >= ay + line.top + line.height) continue;
        for (const TextFragment& f : line.fragments)
            if (x >= ax + f.x && x < ax + f.x + f.width && f.run->node) return f.run->node;
    }
    if (box.element && inside(x, y, ax, ay, box.width, box.height)) return box.element;
    return nullptr;
}

double content_left(const BlockBox& box) { return box.border[kLeft] + box.padding[kLeft]; }

double prefix_width(const TextFragment& f, size_t count) {
    return platform::text_width(f.font, std::u32string_view(f.text).substr(0, count));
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

const dom::Node* node_at(const BlockBox& root, double x, double y) { return hit(root, root.x, root.y, x, y); }

const BlockBox* box_for(const BlockBox& box, const dom::Element& element) {
    if (box.element == &element) return &box;
    for (const auto& child : box.children)
        if (const BlockBox* b = box_for(*child, element)) return b;
    for (const Line& line : box.lines)
        for (const BlockBox* atomic : line.atomics)
            if (const BlockBox* b = box_for(*atomic, element)) return b;
    return nullptr;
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
