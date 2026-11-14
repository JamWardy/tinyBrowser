// Normal flow with the box model: CSS 2.1 sections 8.3.1 (collapsing
// margins), 9.4 (normal flow), 10.3 and 10.6 (widths and heights) and
// 10.8 (line heights), and CSS Text 3 section 4 (white space). Boxes are
// laid out relative to their parent's border box, then moved to page
// coordinates at the end.

#include "layout/layout.h"
#include "layout/internal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

#include "platform/platform.h"

namespace layout {

namespace internal {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;

paint::FontId font_of(const css::ComputedStyle& s) {
    return platform::font_for(s.font_family, s.font_size, s.font_weight, s.italic);
}

double resolve(const css::LengthPercentage& v, double basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    return std::get<css::Percent>(v).v * basis / 100;
}

// nullopt for auto, or a percentage of an unknown size.
std::optional<double> resolve(const css::LengthPercentageAuto& v, std::optional<double> basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* p = std::get_if<css::Percent>(&v); p && basis) return p->v * *basis / 100;
    return std::nullopt;
}

std::optional<double> resolve(const css::MaxSize& v, std::optional<double> basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* p = std::get_if<css::Percent>(&v); p && basis) return p->v * *basis / 100;
    return std::nullopt;
}

// The used line height, and the font's ascent and descent, for CSS 2.1
// section 10.8.1: the line height is centred on the glyphs, half the
// leading above and half below.
struct LineMetrics {
    double above, below;  // from the baseline, leading included
};
LineMetrics line_metrics(const css::ComputedStyle& s) {
    const auto& m = platform::font_metrics(font_of(s));
    double height;
    if (std::holds_alternative<css::LineHeightNormal>(s.line_height))
        height = m.ascent + m.descent + m.line_gap;
    else if (auto* n = std::get_if<double>(&s.line_height))
        height = *n * s.font_size;
    else
        height = std::get<css::Px>(s.line_height).v;
    double half_leading = (height - (m.ascent + m.descent)) / 2;
    return {m.ascent + half_leading, m.descent + half_leading};
}


// ---- Inline content ------------------------------------------------------

// Whitespace processing's first phase turns inline content into atoms:
// words, collapsible spaces (where lines may break), preserved spaces,
// tabs, forced breaks, inline boxes' edges and atomic inlines.
struct Word {
    std::u32string text;
    const TextRun* run;
};
struct Space {
    const TextRun* run;
    bool preserved;  // white-space: pre or pre-wrap; never removed
    bool breaks;     // a line may break after it
};
struct Tab {
    const TextRun* run;
};
struct ForcedBreak {
    const css::ComputedStyle* style;
};
struct EdgeStart {
    InlineBox* box;
    bool edge;
};
struct EdgeEnd {
    InlineBox* box;
    bool edge;
};
struct AtomicAtom {
    BlockBox* box;
    bool breaks;  // a line may break around it
};
using Atom = std::variant<Word, Space, Tab, ForcedBreak, EdgeStart, EdgeEnd, AtomicAtom>;

bool wraps(css::WhiteSpace w) { return w == css::WhiteSpace::Normal || w == css::WhiteSpace::PreWrap || w == css::WhiteSpace::PreLine; }

std::vector<Atom> make_atoms(const std::vector<InlineItem>& content) {
    using W = css::WhiteSpace;
    std::vector<Atom> atoms;
    bool after_collapsible = true;  // spaces at the start go, as at a line's start
    for (const InlineItem& item : content) {
        if (auto* run = std::get_if<TextRun>(&item)) {
            W ws = run->style->white_space;
            bool collapse_spaces = ws == W::Normal || ws == W::Nowrap || ws == W::PreLine;
            bool keep_newlines = ws == W::Pre || ws == W::PreWrap || ws == W::PreLine;
            for (size_t i = 0; i < run->text.size(); i++) {
                char32_t c = run->text[i];
                if (c == '\n' && keep_newlines) {
                    // Spaces before a kept newline go too, in pre-line.
                    if (ws == W::PreLine)
                        while (!atoms.empty() && std::holds_alternative<Space>(atoms.back())) atoms.pop_back();
                    atoms.push_back(ForcedBreak{run->style});
                    after_collapsible = ws == W::PreLine;
                } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
                    if (collapse_spaces) {
                        if (!after_collapsible) atoms.push_back(Space{run, false, ws != W::Nowrap});
                        after_collapsible = true;
                    } else if (c == '\t') {
                        atoms.push_back(Tab{run});
                        after_collapsible = false;
                    } else {
                        atoms.push_back(Space{run, true, ws == W::PreWrap});
                        after_collapsible = false;
                    }
                } else {
                    if (auto* word = atoms.empty() ? nullptr : std::get_if<Word>(&atoms.back()); word && word->run == run)
                        word->text += c;
                    else
                        atoms.push_back(Word{std::u32string(1, c), run});
                    after_collapsible = false;
                }
            }
        } else if (auto* br = std::get_if<LineBreak>(&item)) {
            atoms.push_back(ForcedBreak{br->style});
            after_collapsible = true;
        } else if (auto* start = std::get_if<InlineStart>(&item)) {
            atoms.push_back(EdgeStart{start->box, start->edge});
        } else if (auto* end = std::get_if<InlineEnd>(&item)) {
            atoms.push_back(EdgeEnd{end->box, end->edge});
        } else {
            BlockBox* box = std::get<Atomic>(item).box;
            atoms.push_back(AtomicAtom{box, true});
            after_collapsible = false;
        }
    }
    return atoms;
}

// An inline box's start or end edge: its margin, border and padding on
// that side, in pixels; percentages are of the containing block's width.
double inline_edge(const InlineBox& box, int side, double cb_width) {
    const auto& s = *box.style;
    double margin = resolve(s.margin[side], cb_width).value_or(0);
    return margin + s.border_width[side] + resolve(s.padding[side], cb_width);
}

double word_width(const Word& w) { return platform::text_width(font_of(*w.run->style), w.text); }
double space_width(const css::ComputedStyle& s) { return platform::text_width(font_of(s), U" "); }

class LineBuilder {
public:
    LineBuilder(BlockBox& box, double width)
        : box_(box), width_(width), content_left_(box.border[kLeft] + box.padding[kLeft]) {}

    // Lays the atoms out in lines, from the top of the box's content.
    double place(const std::vector<Atom>& atoms) {
        start_line();
        size_t i = 0;
        while (i < atoms.size()) {
            // The atoms up to the next place a line may break.
            size_t end = i;
            while (end < atoms.size()) {
                const Atom& a = atoms[end];
                if (std::holds_alternative<ForcedBreak>(a)) break;
                if (auto* s = std::get_if<Space>(&a); s && s->breaks) break;
                if (auto* at = std::get_if<AtomicAtom>(&a); at && end > i) break;
                end++;
                if (auto* at = std::get_if<AtomicAtom>(&a); at && at->breaks) break;
            }
            if (end == i) {
                const Atom& a = atoms[i];
                if (auto* s = std::get_if<Space>(&a)) {
                    place_space(*s);
                } else {
                    finish_line(true, std::get<ForcedBreak>(a).style);
                    start_line();
                }
                i++;
                continue;
            }
            double width = segment_width(atoms, i, end);
            bool can_wrap = segment_wraps(atoms, i, end);
            double pending = pending_space_ ? pending_space_width_ : 0;
            if (can_wrap && has_content_ && x_ + pending + width > width_ + 0.01) {
                finish_line(false, nullptr);
                start_line();
            }
            for (size_t k = i; k < end; k++) place_atom(atoms[k]);
            i = end;
        }
        finish_line(true, nullptr);
        return y_;
    }

private:
    double segment_width(const std::vector<Atom>& atoms, size_t begin, size_t end) {
        double w = 0;
        for (size_t k = begin; k < end; k++) {
            const Atom& a = atoms[k];
            if (auto* word = std::get_if<Word>(&a)) w += word_width(*word);
            else if (auto* s = std::get_if<Space>(&a)) w += space_width(*s->run->style);
            else if (auto* e = std::get_if<EdgeStart>(&a)) w += e->edge ? inline_edge(*e->box, kLeft, width_) : 0;
            else if (auto* e = std::get_if<EdgeEnd>(&a)) w += e->edge ? inline_edge(*e->box, kRight, width_) : 0;
            else if (auto* at = std::get_if<AtomicAtom>(&a)) w += atomic_margin_width(*at->box);
        }
        return w;
    }

    bool segment_wraps(const std::vector<Atom>& atoms, size_t begin, size_t end) {
        for (size_t k = begin; k < end; k++) {
            if (auto* word = std::get_if<Word>(&atoms[k])) return wraps(word->run->style->white_space);
            if (std::holds_alternative<AtomicAtom>(atoms[k])) return wraps(box_.style->white_space);
        }
        return wraps(box_.style->white_space);
    }

    double atomic_margin_width(BlockBox& atomic) {
        if (!laid_out_.count(&atomic)) {
            layout_block(atomic, width_, std::nullopt, true);
            laid_out_.insert(&atomic);
        }
        return atomic.margin[kLeft] + atomic.width + atomic.margin[kRight];
    }

    void start_line() {
        line_ = Line{};
        line_.top = y_;
        x_ = 0;
        has_content_ = false;
        pending_space_ = nullptr;
        // Inline boxes still open carry on from the line before.
        for (auto& open : open_) {
            open.x = 0;
            open.starts_here = false;
        }
        // The strut: every line is at least as tall as the block's own
        // font and line height make it.
        LineMetrics strut = line_metrics(*box_.style);
        above_ = strut.above;
        below_ = strut.below;
    }

    void place_space(const Space& s) {
        if (s.preserved) {
            add_text(U" ", s.run);
            return;
        }
        // A collapsible space at a line's start goes; one at its end
        // waits, and goes if the line breaks after it.
        if (has_content_) {
            pending_space_ = s.run;
            pending_space_width_ = space_width(*s.run->style);
        }
    }

    void flush_pending_space() {
        if (!pending_space_) return;
        const TextRun* run = pending_space_;
        pending_space_ = nullptr;
        add_text(U" ", run);
    }

    void place_atom(const Atom& a) {
        if (auto* word = std::get_if<Word>(&a)) {
            flush_pending_space();
            add_text(word->text, word->run);
        } else if (auto* s = std::get_if<Space>(&a)) {
            place_space(*s);
        } else if (auto* tab = std::get_if<Tab>(&a)) {
            // To the next tab stop, eight spaces apart, or the one after
            // if that's under half a space away.
            double space = space_width(*tab->run->style);
            double stop = space * 8;
            double next = (std::floor(x_ / stop) + 1) * stop;
            if (next - x_ < space / 2) next += stop;
            x_ = next;
            has_content_ = true;
        } else if (auto* e = std::get_if<EdgeStart>(&a)) {
            flush_pending_space();
            double edge = e->edge ? inline_edge(*e->box, kLeft, width_) : 0;
            double margin = e->edge ? resolve(e->box->style->margin[kLeft], width_).value_or(0) : 0;
            open_.push_back({e->box, x_ + margin, e->edge, true});
            x_ += edge;
            include_metrics(line_metrics(*e->box->style));
            if (edge > 0) has_content_ = true;
        } else if (auto* e = std::get_if<EdgeEnd>(&a)) {
            double edge = e->edge ? inline_edge(*e->box, kRight, width_) : 0;
            double margin = e->edge ? resolve(e->box->style->margin[kRight], width_).value_or(0) : 0;
            x_ += edge;
            for (auto it = open_.rbegin(); it != open_.rend(); ++it) {
                if (it->box != e->box) continue;
                pieces_.push_back({it->box, it->x, x_ - margin, it->starts_here && it->edge, e->edge,
                                   static_cast<int>(lines_count())});
                open_.erase(std::next(it).base());
                break;
            }
            if (edge > 0) has_content_ = true;
        } else if (auto* at = std::get_if<AtomicAtom>(&a)) {
            flush_pending_space();
            BlockBox& atomic = *at->box;
            double width = atomic_margin_width(atomic);
            atomic.x = content_left_ + x_ + atomic.margin[kLeft];
            line_.atomics.push_back(&atomic);
            // Its baseline is its last line's; with none, its bottom
            // margin edge (CSS 2.1 section 10.8.1).
            double baseline = last_baseline(atomic).value_or(atomic.height + atomic.margin[kBottom]);
            atomic_baselines_.push_back({&atomic, baseline});
            include_metrics({baseline + atomic.margin[kTop], atomic.height + atomic.margin[kBottom] - baseline});
            x_ += width;
            has_content_ = true;
        }
    }

    void add_text(const std::u32string& text, const TextRun* run) {
        paint::FontId font = font_of(*run->style);
        double w = platform::text_width(font, text);
        auto& fragments = line_.fragments;
        if (!fragments.empty() && fragments.back().run == run && fragments.back().x + fragments.back().width == x_) {
            fragments.back().text += text;
            fragments.back().width += w;
        } else {
            fragments.push_back({x_, w, text, font, run});
        }
        include_metrics(line_metrics(*run->style));
        x_ += w;
        has_content_ = true;
    }

    void include_metrics(LineMetrics m) {
        above_ = std::max(above_, m.above);
        below_ = std::max(below_, m.below);
    }

    // A line with nothing on it takes no height (CSS 2.1 section 9.4.2),
    // unless a forced break ends it.
    void finish_line(bool last, const css::ComputedStyle* forced) {
        pending_space_ = nullptr;
        // Inline boxes still open end their piece on this line.
        for (auto& open : open_)
            pieces_.push_back({open.box, open.x, x_, open.starts_here && open.edge, false,
                               static_cast<int>(lines_count())});

        bool empty = !has_content_ && line_.fragments.empty() && line_.atomics.empty();
        if (empty && !forced) {
            pieces_.erase(std::remove_if(pieces_.begin(), pieces_.end(),
                                         [&](const Piece& p) { return p.line == static_cast<int>(lines_count()); }),
                          pieces_.end());
            atomic_baselines_.clear();
            return;
        }
        if (forced) include_metrics(line_metrics(*forced));
        line_.height = above_ + below_;
        line_.baseline = line_.top + above_;

        // text-align: the room left on the line goes before the content,
        // or between words for justify (but not on a block's last line).
        double free = width_ - x_;
        double shift = 0;
        using A = css::TextAlign;
        A align = box_.style->text_align;
        if (align == A::Right || align == A::End) shift = free;
        else if (align == A::Center) shift = free / 2;
        double content_x = content_left_;
        double gap_extra = 0;
        if (align == A::Justify && !last && free > 0) {
            int spaces = 0;
            for (const auto& f : line_.fragments)
                for (char32_t c : f.text) spaces += c == ' ';
            if (spaces) gap_extra = free / spaces;
        }
        double added = 0;
        for (auto& f : line_.fragments) {
            f.x += content_x + shift + added;
            if (gap_extra > 0) {
                int spaces = 0;
                for (char32_t c : f.text) spaces += c == ' ';
                f.width += spaces * gap_extra;
                added += spaces * gap_extra;
            }
        }
        for (BlockBox* atomic : line_.atomics) atomic->x += shift;
        for (auto& [atomic, baseline] : atomic_baselines_) atomic->y = line_.baseline - baseline;
        atomic_baselines_.clear();
        for (auto& p : pieces_) {
            if (p.line != static_cast<int>(lines_count())) continue;
            const auto& s = *p.box->style;
            const auto& m = platform::font_metrics(font_of(s));
            double top = line_.baseline - m.ascent - resolve(s.padding[kTop], width_) - s.border_width[kTop];
            double bottom = line_.baseline + m.descent + resolve(s.padding[kBottom], width_) + s.border_width[kBottom];
            box_.inline_pieces.push_back({p.box, {content_x + shift + p.left, top, p.right - p.left, bottom - top},
                                          p.start, p.end});
        }
        y_ += line_.height;
        box_.lines.push_back(std::move(line_));
    }

    size_t lines_count() const { return box_.lines.size(); }

    struct OpenBox {
        InlineBox* box;
        double x;
        bool edge;
        bool starts_here;
    };
    struct Piece {
        InlineBox* box;
        double left, right;
        bool start, end;
        int line;
    };

    BlockBox& box_;
    double width_;
    double content_left_;
    double y_ = 0;
    double x_ = 0;
    double above_ = 0, below_ = 0;
    bool has_content_ = false;
    const TextRun* pending_space_ = nullptr;
    double pending_space_width_ = 0;
    Line line_;
    std::vector<OpenBox> open_;
    std::vector<Piece> pieces_;
    std::vector<std::pair<BlockBox*, double>> atomic_baselines_;
    std::set<BlockBox*> laid_out_;

public:
    static std::optional<double> last_baseline(const BlockBox& box) {
        // An inline table's baseline is its first row's.
        if (box.table_role == BlockBox::TableRole::Wrapper) return box.own_baseline;
        if (!box.lines.empty()) return box.lines.back().baseline;
        for (auto it = box.children.rbegin(); it != box.children.rend(); ++it)
            if (auto b = last_baseline(**it)) return *b + (*it)->y;
        return std::nullopt;
    }
};

// ---- Blocks ----------------------------------------------------------------

std::optional<double> first_baseline(const BlockBox& box) {
    if (box.own_baseline) return box.own_baseline;
    if (!box.lines.empty()) return box.lines.front().baseline;
    for (const auto& child : box.children)
        if (auto b = first_baseline(*child)) return *b + child->y;
    return std::nullopt;
}

void set_edges(BlockBox& box, double cb_width) {
    const auto& s = *box.style;
    for (int side = 0; side < 4; side++) {
        box.border[side] = s.border_width[side];
        // Percentages for padding and margins, even vertical ones, are of
        // the containing block's width.
        box.padding[side] = resolve(s.padding[side], cb_width);
    }
}

// CSS 2.1 section 10.3.3: margins, borders, padding and width add up to
// the containing block's width.
void solve_width(BlockBox& box, double cb_width, std::optional<double> forced_width) {
    const auto& s = *box.style;
    double frame = box.border[kLeft] + box.padding[kLeft] + box.border[kRight] + box.padding[kRight];
    auto margin_left = resolve(s.margin[kLeft], cb_width);
    auto margin_right = resolve(s.margin[kRight], cb_width);

    auto content_from = [&](double specified) {
        return s.box_sizing == css::BoxSizing::BorderBox ? std::max(0.0, specified - frame) : specified;
    };
    std::optional<double> width = forced_width ? forced_width : resolve(s.width, cb_width);
    if (width && !forced_width) width = content_from(*width);

    auto solve = [&](std::optional<double> content) {
        double ml = margin_left.value_or(0), mr = margin_right.value_or(0);
        if (!content) {
            double w = std::max(0.0, cb_width - ml - mr - frame);
            return std::make_tuple(w, ml, cb_width - ml - frame - w);
        }
        double rest = cb_width - *content - frame;
        if (!margin_left && !margin_right) {
            // Centred, unless there isn't room, when the left margin is 0.
            ml = std::max(0.0, rest / 2);
            return std::make_tuple(*content, ml, rest - ml);
        }
        if (!margin_left) return std::make_tuple(*content, rest - mr, mr);
        // Over-constrained: the right margin gives way, left to right.
        return std::make_tuple(*content, ml, rest - ml);
    };
    auto [w, ml, mr] = solve(width);
    // 10.4: max-width, then min-width, each solving again.
    if (auto max = resolve(s.max_width, cb_width); max && w > content_from(*max)) std::tie(w, ml, mr) = solve(content_from(*max));
    if (auto min = resolve(s.min_width, cb_width); min && w < content_from(*min)) std::tie(w, ml, mr) = solve(content_from(*min));
    box.width = w + frame;
    box.margin[kLeft] = ml;
    box.margin[kRight] = mr;
}

bool establishes_context(const BlockBox& box, bool new_context) {
    auto d = box.style->display;
    return new_context || d == css::Display::FlowRoot || d == css::Display::Flex || d == css::Display::Grid ||
           is_atomic_inline(box);
}

std::u32string marker_text(css::ListStyleType type, int n) {
    using L = css::ListStyleType;
    auto roman = [](int v, bool upper) {
        static const std::pair<int, const char*> numerals[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"},
                                                               {100, "c"},  {90, "xc"},  {50, "l"},  {40, "xl"},
                                                               {10, "x"},   {9, "ix"},   {5, "v"},   {4, "iv"},
                                                               {1, "i"}};
        std::u32string out;
        for (auto [value, text] : numerals)
            for (; v >= value; v -= value)
                for (const char* c = text; *c; c++) out += static_cast<char32_t>(upper ? *c - 32 : *c);
        return out;
    };
    auto alpha = [](int v, bool upper) {
        std::u32string out;
        for (; v > 0; v = (v - 1) / 26) out.insert(out.begin(), (upper ? U'A' : U'a') + (v - 1) % 26);
        return out;
    };
    std::u32string number;
    switch (type) {
    case L::None: return U"";
    // CSS Counter Styles' symbols, each followed by a space.
    case L::Disc: return U"• ";
    case L::Circle: return U"◦ ";
    case L::Square: return U"▪ ";
    case L::Decimal: number = std::u32string(); for (char c : std::to_string(n)) number += c; break;
    case L::LowerAlpha: number = alpha(n, false); break;
    case L::UpperAlpha: number = alpha(n, true); break;
    case L::LowerRoman: number = roman(n, false); break;
    case L::UpperRoman: number = roman(n, true); break;
    }
    return number + U". ";
}

// Lays out a block's children, blocks or lines, from the top of its
// content box, collapsing margins as CSS 2.1 section 8.3.1 says.
// Returns the content height and the margins that collapse through its
// top and bottom.
struct ContentResult {
    double height;
    std::optional<CollapsedMargin> through_top;  // a first child's top margin, joined to the box's
    std::optional<CollapsedMargin> through_bottom;
    bool empty;
};

ContentResult layout_contents(BlockBox& box, std::optional<double> content_height, bool top_joins, bool bottom_joins) {
    double width = box.content_width();
    double cx = box.border[kLeft] + box.padding[kLeft];
    double cy = box.border[kTop] + box.padding[kTop];
    if (is_flex_container(box)) {
        double height = layout_flex(box, width, content_height);
        return {height, std::nullopt, std::nullopt, false};
    }
    if (is_grid_container(box)) {
        double height = layout_grid(box, width, content_height);
        return {height, std::nullopt, std::nullopt, false};
    }
    if (box.children.empty()) {
        std::vector<Atom> atoms = make_atoms(box.inline_content);
        double height = LineBuilder(box, width).place(atoms);
        for (auto& line : box.lines) {
            line.top += cy;
            line.baseline += cy;
            for (BlockBox* atomic : line.atomics) atomic->y += cy;
        }
        for (auto& piece : box.inline_pieces) piece.rect.y += cy;
        return {height, std::nullopt, std::nullopt, box.lines.empty()};
    }

    double y = 0;
    CollapsedMargin pending;
    std::optional<CollapsedMargin> through_top;
    bool first = true;
    for (auto& child : box.children) {
        BlockResult r = layout_block(*child, width, content_height, false);
        child->x = cx + child->margin[kLeft];
        if (first && top_joins) {
            // The child's top margin joins the parent's.
            CollapsedMargin joined = r.top;
            if (r.collapses_through) joined.add(r.bottom);
            through_top = through_top ? *through_top : CollapsedMargin{};
            through_top->add(joined);
            child->y = cy;
            if (r.collapses_through) continue;  // still at the top
            y = child->height;
            pending = r.bottom;
            first = false;
            continue;
        }
        pending.add(r.top);
        if (r.collapses_through) {
            pending.add(r.bottom);
            child->y = cy + y + pending.value();
            first = false;
            continue;
        }
        child->y = cy + y + pending.value();
        y += pending.value() + child->height;
        pending = r.bottom;
        first = false;
    }
    if (first) return {0, through_top, through_top, true};
    if (bottom_joins) return {y, through_top, pending, false};
    return {y + pending.value(), through_top, std::nullopt, false};
}

BlockResult layout_block(BlockBox& box, double cb_width, std::optional<double> cb_height, bool new_context,
                         const SizeOverride* size) {
    if (box.table_role == BlockBox::TableRole::Wrapper) return layout_table(box, cb_width, cb_height, size);
    const auto& s = *box.style;
    box.lines.clear();
    box.inline_pieces.clear();
    set_edges(box, cb_width);

    if (size && size->width) {
        // A flex item, its width given: margins are as specified, auto
        // ones resolved by flex layout, not here.
        double frame = box.border[kLeft] + box.padding[kLeft] + box.border[kRight] + box.padding[kRight];
        solve_width(box, cb_width, std::max(0.0, *size->width - frame));
        box.margin[kLeft] = resolve(s.margin[kLeft], cb_width).value_or(0);
        box.margin[kRight] = resolve(s.margin[kRight], cb_width).value_or(0);
    } else if (new_context && is_atomic_inline(box) &&
        std::holds_alternative<css::Auto>(s.width)) {
        // Shrink-to-fit (CSS 2.1 section 10.3.9).
        double frame = box.border[kLeft] + box.padding[kLeft] + box.border[kRight] + box.padding[kRight];
        double margins = resolve(s.margin[kLeft], cb_width).value_or(0) + resolve(s.margin[kRight], cb_width).value_or(0);
        Intrinsic in = intrinsic_widths(box);
        double available = cb_width - margins;
        double border_box = std::min(std::max(in.min, available), in.max);
        solve_width(box, cb_width, std::max(0.0, border_box - frame));
    } else {
        solve_width(box, cb_width, std::nullopt);
    }
    if (is_atomic_inline(box)) {
        // An inline-level box's margins are what they say, auto being 0
        // (CSS 2.1 section 10.3.9), not solved against its line.
        box.margin[kLeft] = resolve(s.margin[kLeft], cb_width).value_or(0);
        box.margin[kRight] = resolve(s.margin[kRight], cb_width).value_or(0);
    }

    double frame_top = box.border[kTop] + box.padding[kTop], frame_bottom = box.border[kBottom] + box.padding[kBottom];
    double frame_v = frame_top + frame_bottom;
    auto content_of = [&](double specified) {
        return s.box_sizing == css::BoxSizing::BorderBox ? std::max(0.0, specified - frame_v) : specified;
    };
    std::optional<double> height = size && size->ignore_height ? std::nullopt : resolve(s.height, cb_height);
    if (height) height = content_of(*height);
    if (size && size->height) height = std::max(0.0, *size->height - frame_v);

    bool context = establishes_context(box, new_context);
    bool top_joins = !context && frame_top == 0;
    bool bottom_joins = !context && frame_bottom == 0 && !height;
    ContentResult content = layout_contents(box, height, top_joins, bottom_joins);

    double h = height ? *height : content.height;
    if (size && size->height) h = *height;
    else if (auto max = resolve(s.max_height, cb_height); max && h > content_of(*max)) h = content_of(*max);
    if (auto min = resolve(s.min_height, cb_height); min && h < content_of(*min)) h = content_of(*min);
    box.height = h + frame_v;

    BlockResult result;
    auto own_top = resolve(s.margin[kTop], cb_width).value_or(0);
    auto own_bottom = resolve(s.margin[kBottom], cb_width).value_or(0);
    result.top.add(own_top);
    result.bottom.add(own_bottom);
    if (content.through_top) result.top.add(*content.through_top);
    if (content.through_bottom) result.bottom.add(*content.through_bottom);
    box.margin[kTop] = own_top;
    box.margin[kBottom] = own_bottom;
    result.collapses_through = !context && content.empty && box.height == 0 && h == 0;

    // A list item's marker sits outside, ending where its content
    // starts, on its first line's baseline.
    box.marker.reset();
    if (s.display == css::Display::ListItem && s.list_style_type != css::ListStyleType::None) {
        Marker m;
        m.text = marker_text(s.list_style_type, box.list_ordinal);
        m.font = font_of(s);
        m.colour = s.color;
        double width = platform::text_width(m.font, m.text);
        m.x = box.border[kLeft] + box.padding[kLeft] - width;
        m.baseline = first_baseline(box).value_or(frame_top + platform::font_metrics(m.font).ascent);
        box.marker = m;
    }
    return result;
}

// ---- Intrinsic widths --------------------------------------------------------

Intrinsic intrinsic_widths(const BlockBox& box, bool use_width) {
    if (box.table_role == BlockBox::TableRole::Wrapper) return table_intrinsic_widths(box);
    const auto& s = *box.style;
    if (is_flex_container(box) || is_grid_container(box)) {
        Intrinsic content = is_flex_container(box) ? flex_intrinsic_widths(box) : grid_intrinsic_widths(box);
        double frame = s.border_width[kLeft] + s.border_width[kRight];
        for (int side : {kLeft, kRight})
            if (auto* px = std::get_if<css::Px>(&s.padding[side])) frame += px->v;
        if (auto* px = use_width ? std::get_if<css::Px>(&s.width) : nullptr; px) {
            double w = s.box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + frame;
            return {w, w};
        }
        return {content.min + frame, content.max + frame};
    }
    double frame = s.border_width[kLeft] + s.border_width[kRight];
    for (int side : {kLeft, kRight})
        if (auto* px = std::get_if<css::Px>(&s.padding[side])) frame += px->v;
    if (auto* px = use_width ? std::get_if<css::Px>(&s.width) : nullptr) {
        double w = s.box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + frame;
        return {w, w};
    }
    Intrinsic result{0, 0};
    if (!box.children.empty()) {
        for (const auto& child : box.children) {
            Intrinsic c = intrinsic_widths(*child);
            double margins = 0;
            for (int side : {kLeft, kRight})
                if (auto* px = std::get_if<css::Px>(&child->style->margin[side])) margins += px->v;
            result.min = std::max(result.min, c.min + margins);
            result.max = std::max(result.max, c.max + margins);
        }
    } else {
        // The longest unbreakable piece, and the widest line with no
        // wrapping.
        double line = 0, piece = 0;
        for (const Atom& a : make_atoms(box.inline_content)) {
            double w = 0;
            bool breaks_after = false, forced = false;
            if (auto* word = std::get_if<Word>(&a)) w = word_width(*word);
            else if (auto* sp = std::get_if<Space>(&a)) { w = space_width(*sp->run->style); breaks_after = sp->breaks; }
            else if (auto* tab = std::get_if<Tab>(&a)) w = space_width(*tab->run->style) * 8;
            else if (std::holds_alternative<ForcedBreak>(a)) forced = true;
            else if (auto* e = std::get_if<EdgeStart>(&a)) w = e->edge ? inline_edge(*e->box, kLeft, 0) : 0;
            else if (auto* e = std::get_if<EdgeEnd>(&a)) w = e->edge ? inline_edge(*e->box, kRight, 0) : 0;
            else if (auto* at = std::get_if<AtomicAtom>(&a)) {
                Intrinsic c = intrinsic_widths(*at->box);
                result.min = std::max(result.min, piece);
                piece = 0;
                w = c.max;
                result.min = std::max(result.min, c.min);
                line += w;
                continue;
            }
            if (forced) {
                result.max = std::max(result.max, line);
                result.min = std::max(result.min, piece);
                line = piece = 0;
                continue;
            }
            line += w;
            if (breaks_after) {
                result.min = std::max(result.min, piece);
                piece = 0;
            } else {
                piece += w;
            }
        }
        result.max = std::max(result.max, line);
        result.min = std::max(result.min, piece);
    }
    return {result.min + frame, result.max + frame};
}

// ---- Moving to page coordinates ---------------------------------------------

void to_page(BlockBox& box, double parent_x, double parent_y) {
    box.x += parent_x;
    box.y += parent_y;
    for (auto& line : box.lines) {
        line.top += box.y;
        line.baseline += box.y;
        for (auto& f : line.fragments) f.x += box.x;
        for (BlockBox* atomic : line.atomics) to_page(*atomic, box.x, box.y);
    }
    for (auto& piece : box.inline_pieces) {
        piece.rect.x += box.x;
        piece.rect.y += box.y;
    }
    if (box.marker) {
        box.marker->x += box.x;
        box.marker->baseline += box.y;
    }
    for (auto& child : box.children) to_page(*child, box.x, box.y);
    for (auto& column : box.table_columns) to_page(*column, box.x, box.y);
}

}  // namespace internal

using namespace internal;

void layout_tree(BlockBox& root, double viewport_width, double viewport_height) {
    layout_block(root, viewport_width, viewport_height, true);
    root.x = root.margin[kLeft];
    root.y = root.margin[kTop];
    to_page(root, 0, 0);
}

const dom::Element* link_at(const BlockBox& box, double x, double y) {
    for (const auto& child : box.children)
        if (const dom::Element* link = link_at(*child, x, y)) return link;
    for (const Line& line : box.lines) {
        for (const BlockBox* atomic : line.atomics)
            if (const dom::Element* link = link_at(*atomic, x, y)) return link;
        if (y < line.top || y >= line.top + line.height) continue;
        for (const TextFragment& f : line.fragments)
            if (x >= f.x && x < f.x + f.width) return f.run->link;
    }
    return nullptr;
}

}  // namespace layout
