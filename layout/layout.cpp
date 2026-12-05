// Normal flow with the box model: CSS 2.1 sections 8.3.1 (collapsing
// margins), 9.4 (normal flow), 10.3 and 10.6 (widths and heights) and
// 10.8 (line heights), and CSS Text 3 section 4 (white space). Boxes are
// laid out relative to their parent's border box, then moved to page
// coordinates at the end.

#include "layout/layout.h"
#include "layout/internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>

#include "fonts/font_faces.h"
#include "forms/elements.h"
#include "platform/platform.h"

namespace layout {

namespace internal {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;

paint::FontId font_of(const css::ComputedStyle& s) { return fonts::font_of(s); }

double resolve(const css::LengthPercentage& v, double basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* c = std::get_if<css::Calc>(&v)) return c->resolve(basis);
    return std::get<css::Percent>(v).v * basis / 100;
}

// nullopt for auto, or a percentage of an unknown size.
std::optional<double> resolve(const css::LengthPercentageAuto& v, std::optional<double> basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* p = std::get_if<css::Percent>(&v); p && basis) return p->v * *basis / 100;
    if (auto* c = std::get_if<css::Calc>(&v); c && basis) return c->resolve(*basis);
    return std::nullopt;
}

std::optional<double> resolve(const css::MaxSize& v, std::optional<double> basis) {
    if (auto* px = std::get_if<css::Px>(&v)) return px->v;
    if (auto* p = std::get_if<css::Percent>(&v); p && basis) return p->v * *basis / 100;
    if (auto* c = std::get_if<css::Calc>(&v); c && basis) return c->resolve(*basis);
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
// Each knows where it is in its run's text, for placing a caret.
struct Word {
    std::u32string text;
    const TextRun* run;
    size_t start;
};
struct Space {
    const TextRun* run;
    bool preserved;  // white-space: pre or pre-wrap; never removed
    bool breaks;     // a line may break after it
    size_t offset;
};
struct Tab {
    const TextRun* run;
    size_t offset;
};
struct ForcedBreak {
    const css::ComputedStyle* style;
    size_t offset;  // of the newline, or 0 for a <br>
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
struct OutOfFlowAtom {
    BlockBox* box;
};
using Atom = std::variant<Word, Space, Tab, ForcedBreak, EdgeStart, EdgeEnd, AtomicAtom, OutOfFlowAtom>;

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
                    atoms.push_back(ForcedBreak{run->style, i});
                    after_collapsible = ws == W::PreLine;
                } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
                    if (collapse_spaces) {
                        if (!after_collapsible) atoms.push_back(Space{run, false, ws != W::Nowrap, i});
                        after_collapsible = true;
                    } else if (c == '\t') {
                        atoms.push_back(Tab{run, i});
                        after_collapsible = false;
                    } else {
                        atoms.push_back(Space{run, true, ws == W::PreWrap, i});
                        after_collapsible = false;
                    }
                } else {
                    if (auto* word = atoms.empty() ? nullptr : std::get_if<Word>(&atoms.back()); word && word->run == run)
                        word->text += c;
                    else
                        atoms.push_back(Word{std::u32string(1, c), run, i});
                    after_collapsible = false;
                }
            }
        } else if (auto* br = std::get_if<LineBreak>(&item)) {
            atoms.push_back(ForcedBreak{br->style, 0});
            after_collapsible = true;
        } else if (auto* start = std::get_if<InlineStart>(&item)) {
            atoms.push_back(EdgeStart{start->box, start->edge});
        } else if (auto* end = std::get_if<InlineEnd>(&item)) {
            atoms.push_back(EdgeEnd{end->box, end->edge});
        } else if (auto* oof = std::get_if<OutOfFlow>(&item)) {
            atoms.push_back(OutOfFlowAtom{oof->box});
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

// letter-spacing goes after each character, as Chrome adds it.
double word_width(const Word& w) {
    return platform::text_width(font_of(*w.run->style), w.text) + w.run->style->letter_spacing * w.text.size();
}
double space_width(const css::ComputedStyle& s) { return platform::text_width(font_of(s), U" ") + s.letter_spacing; }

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
                    const auto& forced = std::get<ForcedBreak>(a);
                    finish_line(true, forced.style);
                    offset_ = forced.offset + 1;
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
        line_.text_start = offset_;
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
        offset_ = s.offset + 1;
        if (s.preserved) {
            add_text(U" ", s.run, s.offset);
            return;
        }
        // A collapsible space at a line's start goes; one at its end
        // waits, and goes if the line breaks after it.
        if (has_content_) {
            pending_space_ = s.run;
            pending_space_width_ = space_width(*s.run->style);
            pending_space_offset_ = s.offset;
        }
    }

    void flush_pending_space() {
        if (!pending_space_) return;
        const TextRun* run = pending_space_;
        pending_space_ = nullptr;
        add_text(U" ", run, pending_space_offset_);
    }

    void place_atom(const Atom& a) {
        if (auto* word = std::get_if<Word>(&a)) {
            flush_pending_space();
            add_text(word->text, word->run, word->start);
            offset_ = word->start + word->text.size();
        } else if (auto* s = std::get_if<Space>(&a)) {
            place_space(*s);
        } else if (auto* tab = std::get_if<Tab>(&a)) {
            offset_ = tab->offset + 1;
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
        } else if (auto* oof = std::get_if<OutOfFlowAtom>(&a)) {
            // After a space waiting to be placed, which stays unless
            // the line breaks there.
            out_of_flow_.push_back({oof->box, x_ + (pending_space_ ? pending_space_width_ : 0)});
        } else if (auto* at = std::get_if<AtomicAtom>(&a)) {
            flush_pending_space();
            BlockBox& atomic = *at->box;
            double width = atomic_margin_width(atomic);
            atomic.x = content_left_ + x_ + atomic.margin[kLeft];
            line_.atomics.push_back(&atomic);
            // Its baseline is its last line's; with none, or if it's a
            // scroll container, its bottom margin edge (CSS 2.1 section
            // 10.8.1). One that only clips keeps its text's.
            using O = css::Overflow;
            auto scrolls = [](O o) { return o == O::Hidden || o == O::Scroll || o == O::Auto; };
            std::optional<double> own = scrolls(atomic.style->overflow_x) || scrolls(atomic.style->overflow_y)
                                            ? std::nullopt
                                            : last_baseline(atomic);
            double baseline = own.value_or(atomic.height + atomic.margin[kBottom]);
            atomic_baselines_.push_back({&atomic, baseline});
            include_metrics({baseline + atomic.margin[kTop], atomic.height + atomic.margin[kBottom] - baseline});
            x_ += width;
            has_content_ = true;
        }
    }

    void add_text(const std::u32string& text, const TextRun* run, size_t start) {
        paint::FontId font = font_of(*run->style);
        double w = platform::text_width(font, text) + run->style->letter_spacing * text.size();
        auto& fragments = line_.fragments;
        if (!fragments.empty() && fragments.back().run == run && fragments.back().x + fragments.back().width == x_ &&
            fragments.back().start + fragments.back().text.size() == start) {
            fragments.back().text += text;
            fragments.back().width += w;
        } else {
            fragments.push_back({x_, w, text, font, run, start});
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
            for (auto [box, x] : out_of_flow_) {
                box->static_x = content_left_ + x;
                box->static_y = line_.top;
            }
            out_of_flow_.clear();
            pieces_.erase(std::remove_if(pieces_.begin(), pieces_.end(),
                                         [&](const Piece& p) { return p.line == static_cast<int>(lines_count()); }),
                          pieces_.end());
            atomic_baselines_.clear();
            return;
        }
        if (forced) include_metrics(line_metrics(*forced));
        line_.text_end = offset_;
        line_.height = above_ + below_;
        line_.baseline = line_.top + above_;

        // text-align: the room left on the line goes before the content,
        // or between words for justify (but not on a block's last line).
        // A line too long for its box is start-aligned, overflowing at the
        // end (CSS Text 3 section 6.1).
        double free = std::max(0.0, width_ - x_);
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
        // An absolutely positioned box that was block-level goes below a
        // line with something on it, as Blink places it; one that was
        // inline goes where it is on the line.
        for (auto [box, x] : out_of_flow_) {
            if (was_block_level(*box) && !empty) {
                box->static_x = content_left_;
                box->static_y = line_.top + line_.height;
            } else {
                box->static_x = content_x + shift + x;
                box->static_y = line_.top;
            }
        }
        out_of_flow_.clear();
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
    size_t pending_space_offset_ = 0;
    size_t offset_ = 0;  // how far into the text the lines have got
    Line line_;
    std::vector<OpenBox> open_;
    std::vector<Piece> pieces_;
    std::vector<std::pair<BlockBox*, double>> atomic_baselines_;
    std::vector<std::pair<BlockBox*, double>> out_of_flow_;  // on this line, at these x
    std::set<BlockBox*> laid_out_;

    static bool was_block_level(const BlockBox& box) {
        auto d = box.style->original_display;
        return d == css::Display::Block || d == css::Display::ListItem || d == css::Display::Flex ||
               d == css::Display::Grid || d == css::Display::FlowRoot || d == css::Display::Table;
    }

public:
    static std::optional<double> last_baseline(const BlockBox& box) {
        // An inline table's baseline is its first row's.
        if (box.table_part<BlockBox::TableWrapper>()) return box.own_baseline;
        if (!box.lines.empty()) return box.lines.back().baseline;
        if (box.own_baseline && box.children.empty()) return box.own_baseline;
        for (auto it = box.children.rbegin(); it != box.children.rend(); ++it)
            if (!(*it)->is_out_of_flow())
                if (auto b = last_baseline(**it)) return *b + (*it)->y;
        return std::nullopt;
    }
};

// ---- Form controls -----------------------------------------------------------

std::optional<long> positive_integer_attribute(const dom::Element& e, std::u32string_view name) {
    auto v = e.attribute(name);
    if (!v) return std::nullopt;
    size_t i = 0;
    while (i < v->size() && ((*v)[i] == ' ' || (*v)[i] == '\t' || (*v)[i] == '\n' || (*v)[i] == '\f' || (*v)[i] == '\r'))
        i++;
    if (i < v->size() && (*v)[i] == '+') i++;
    long n = 0;
    size_t start = i;
    while (i < v->size() && (*v)[i] >= '0' && (*v)[i] <= '9' && n < 1'000'000) n = n * 10 + ((*v)[i++] - '0');
    if (i == start || n == 0) return std::nullopt;
    return n;
}

// Blink's average and maximum character widths for sizing text
// controls (its layout_text_control::GetAvgCharWidth, and on macOS its
// SimpleFontData: the width of "x", and the ascent). Fonts whose
// average width Blink doesn't trust use the width of "0" and no
// maximum.
struct CharWidths {
    double average, maximum;
};
CharWidths char_widths(const css::ComputedStyle& s) {
    static const char32_t* const kInvalid[] = {
        U"American Typewriter", U"Arial Hebrew", U"Chalkboard", U"Cochin", U"Corsiva Hebrew", U"Courier",
        U"Euphemia UCAS", U"Geneva", U"Gill Sans", U"Hei", U"Helvetica", U"Hoefler Text", U"InaiMathi", U"Kai",
        U"Lucida Grande", U"Marker Felt", U"Monaco", U"Mshtakan", U"New Peninim MT", U"Osaka", U"Raanana",
        U"STHeiti", U"Symbol", U"Times", U"Apple Braille", U"Apple LiGothic", U"Apple LiSung", U"Apple Symbols",
        U"AppleGothic", U"AppleMyungjo"};
    paint::FontId font = font_of(s);
    std::u32string family = s.font_family.empty() ? U"serif" : s.font_family[0].name;
    if (!s.font_family.empty() && s.font_family[0].generic) {
        // The generic families as tinybrowser maps them.
        if (family == U"serif") family = U"Times";
        else if (family == U"sans-serif") family = U"Helvetica";
        else if (family == U"monospace") family = U"Menlo";
    }
    for (const char32_t* name : kInvalid)
        if (family == name) return {platform::text_width(font, U"0"), 0};
    double x = platform::text_width(font, U"x");
    return {std::max(x, std::round(x)), platform::font_metrics(font).ascent};
}

// The number of characters Blink sizes a number field for when it has
// min and max: the most digits before and after the point among min,
// max and step (its NumberInputType::GetSizeWithDecoration).
std::optional<long> number_field_size(const forms::InputElement& input) {
    auto step = input.attribute(U"step");
    if (step) {
        std::u32string lower;
        for (char32_t c : *step) lower += c >= 'A' && c <= 'Z' ? c + 0x20 : c;
        if (lower == U"any") return std::nullopt;
    }
    auto min = input.attribute(U"min"), max = input.attribute(U"max");
    if (!min || !max || !forms::parse_number(*min) || !forms::parse_number(*max)) return std::nullopt;
    std::u32string step_text = step && forms::parse_number(*step) ? *step : U"1";
    long before = 0, after = 0;
    for (const std::u32string& text : {*min, *max, step_text}) {
        double v = *forms::parse_number(text);
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "%.15g", std::fabs(v));
        std::string digits = buffer;
        size_t point = digits.find('.');
        long b = static_cast<long>(point == std::string::npos ? digits.size() : point) + (v < 0 ? 1 : 0);
        long a = point == std::string::npos ? 0 : static_cast<long>(digits.size() - point - 1);
        before = std::max(before, b);
        after = std::max(after, a);
    }
    return before + after + (after ? 1 : 0);
}

const BlockBox* child_for(const BlockBox& box, const dom::Element* element) {
    for (const auto& child : box.children)
        if (child->element == element) return child.get();
    return nullptr;
}

double line_height_of(const css::ComputedStyle& s) {
    LineMetrics m = line_metrics(s);
    return m.above + m.below;
}

// A control's content-box size where its width or height is auto, as
// Blink's DefaultIntrinsicContentInlineSize and BlockSize give it.
struct ControlSize {
    std::optional<double> width, height;
};
ControlSize control_size(const BlockBox& box) {
    const dom::Element* e = box.element;
    if (!e || box.pseudo != BlockBox::Pseudo::None) return {};
    const auto& s = *box.style;
    if (auto* input = dynamic_cast<const forms::InputElement*>(e)) {
        using T = forms::InputType;
        if (input->type() == T::Checkbox || input->type() == T::Radio) return {13, 13};
        if (!input->is_text_field()) return {};
        long size = positive_integer_attribute(*input, U"size").value_or(20);
        if (input->type() == T::Number)
            if (auto n = number_field_size(*input)) size = *n;
        CharWidths w = char_widths(s);
        double width = w.average * size;
        if (w.maximum > w.average) width += w.maximum - w.average;
        const BlockBox* editor = child_for(box, input->inner_editor());
        return {std::ceil(width), line_height_of(editor ? *editor->style : s)};
    }
    if (auto* textarea = dynamic_cast<const forms::TextAreaElement*>(e)) {
        long cols = positive_integer_attribute(*textarea, U"cols").value_or(20);
        long rows = positive_integer_attribute(*textarea, U"rows").value_or(2);
        const BlockBox* editor = child_for(box, textarea->inner_editor());
        return {std::ceil(char_widths(s).average * cols), line_height_of(editor ? *editor->style : s) * rows};
    }
    if (auto* select = dynamic_cast<const forms::SelectElement*>(e)) {
        paint::FontId font = font_of(s);
        double widest = 0;
        for (const forms::OptionElement* option : select->options())
            widest = std::max(widest, platform::text_width(font, option->label()));
        const auto& m = platform::font_metrics(font);
        return {std::ceil(widest) + 4 + 1 + 15, m.ascent + m.descent + 2};
    }
    return {};
}

// Form controls in normal flow take their own width, not their
// containing block's, as Chrome's do.
bool is_control(const BlockBox& box) {
    return box.pseudo == BlockBox::Pseudo::None && dynamic_cast<const forms::Control*>(box.element) != nullptr;
}

// Moves a block's contents down, for align-content.
void shift_contents(BlockBox& box, double dy) {
    for (auto& child : box.children) {
        child->y += dy;
        child->static_y += dy;
    }
    for (auto& item : box.inline_content)
        if (auto* oof = std::get_if<OutOfFlow>(&item)) oof->box->static_y += dy;
    for (auto& line : box.lines) {
        line.top += dy;
        line.baseline += dy;
        for (BlockBox* atomic : line.atomics) atomic->y += dy;
    }
    for (auto& piece : box.inline_pieces) piece.rect.y += dy;
}

// ---- Blocks ----------------------------------------------------------------

std::optional<double> first_baseline(const BlockBox& box) {
    if (box.own_baseline) return box.own_baseline;
    if (!box.lines.empty()) return box.lines.front().baseline;
    for (const auto& child : box.children)
        if (!child->is_out_of_flow())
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
    // min-content, max-content and fit-content give border boxes.
    double available = cb_width - margin_left.value_or(0) - margin_right.value_or(0);
    auto keyword = [&](const auto& v) -> std::optional<double> {
        auto w = intrinsic_width(box, v, available);
        if (w) return std::max(0.0, *w - frame);
        return std::nullopt;
    };
    std::optional<double> width = forced_width ? forced_width : resolve(s.width, cb_width);
    if (width && !forced_width) width = content_from(*width);
    if (!forced_width && !width) width = keyword(s.width);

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
    auto max = resolve(s.max_width, cb_width);
    if (max) max = content_from(*max);
    else max = keyword(s.max_width);
    if (max && w > *max) std::tie(w, ml, mr) = solve(*max);
    auto min = resolve(s.min_width, cb_width);
    if (min) min = content_from(*min);
    else min = keyword(s.min_width);
    if (min && w < *min) std::tie(w, ml, mr) = solve(*min);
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
    // An absolutely positioned child of a flex or grid container starts at
    // its content box's corner.
    if (is_flex_container(box) || is_grid_container(box))
        for (auto& child : box.children)
            if (child->is_out_of_flow()) {
                child->static_x = cx;
                child->static_y = cy;
            }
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
        for (auto& item : box.inline_content)
            if (auto* oof = std::get_if<OutOfFlow>(&item)) oof->box->static_y += cy;
        return {height, std::nullopt, std::nullopt, box.lines.empty()};
    }

    double y = 0;
    CollapsedMargin pending;
    std::optional<CollapsedMargin> through_top;
    bool first = true;
    for (auto& child : box.children) {
        if (child->is_out_of_flow()) {
            // Where its top margin edge would be, its own margins not
            // collapsing with the others'.
            child->static_x = cx;
            child->static_y = cy + y + (first && top_joins ? 0 : pending.value());
            continue;
        }
        BlockResult r = layout_block(*child, width, content_height, false);
        child->x = cx + child->margin[kLeft];
        // A text control's placeholder takes no room: it lies over the
        // inner editor, as Blink lays it out.
        if (child->element && child->element->shadow_pseudo() == U"placeholder") {
            child->y = cy + child->margin[kTop];
            continue;
        }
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

namespace {

LayoutCache& cache_of(const BlockBox& box) {
    if (!box.layout_cache) box.layout_cache = std::make_shared<LayoutCache>();
    return *box.layout_cache;
}

// A table moves its cells' contents after laying them out, so a cell's
// fields aren't its layout's result.
bool cacheable(const BlockBox& box) { return !box.table_part<BlockBox::TableCell>(); }
// A table sets its parts' fields itself, so only its current result is
// good.
bool restorable(const BlockBox& box) { return !box.table_part<BlockBox::TableWrapper>(); }

BlockResult lay_out(BlockBox& box, double cb_width, std::optional<double> cb_height, bool new_context,
                    const SizeOverride* size);

BlockResult layout_for(BlockBox& box, const LayoutKey& key) {
    return layout_block(box, key.cb_width, key.cb_height, key.new_context, key.size ? &*key.size : nullptr);
}

// The boxes a box places: its children, the atomic inlines on its
// lines, and the absolutely positioned boxes in its inline content.
template <typename F>
void each_placed(BlockBox& box, F f) {
    for (auto& child : box.children) f(*child);
    for (auto& line : box.lines)
        for (BlockBox* atomic : line.atomics) f(*atomic);
    for (auto& item : box.inline_content)
        if (auto* oof = std::get_if<OutOfFlow>(&item)) f(*oof->box);
}

void store(BlockBox& box, const LayoutKey& key, const BlockResult& result) {
    LayoutEntry e{key, result, box.width, box.height, box.margin, box.border, box.padding, box.lines,
                  box.inline_pieces, box.marker, box.own_baseline, {}};
    bool complete = true;
    each_placed(box, [&](BlockBox& b) {
        // An absolutely positioned box is laid out after, by positioning;
        // only its static position is this box's.
        if (b.is_out_of_flow()) {
            e.placed.push_back({&b, b.static_x, b.static_y, std::nullopt});
            return;
        }
        std::optional<LayoutKey> k = b.layout_cache ? b.layout_cache->current : std::nullopt;
        complete = complete && k;
        e.placed.push_back({&b, b.x, b.y, k});
    });
    if (!complete) return;
    auto& entries = cache_of(box).entries;
    std::erase_if(entries, [&](const LayoutEntry& old) { return old.key == key; });
    entries.insert(entries.begin(), std::move(e));
    if (entries.size() > 4) entries.pop_back();
}

// Puts an earlier result back: the box's own fields, where it placed
// each box, and each of those put back to its own inputs then.
void restore(BlockBox& box, const LayoutEntry& e) {
    box.width = e.width;
    box.height = e.height;
    box.margin = e.margin;
    box.border = e.border;
    box.padding = e.padding;
    box.lines = e.lines;
    box.inline_pieces = e.inline_pieces;
    box.marker = e.marker;
    box.own_baseline = e.own_baseline;
    for (const Placement& p : e.placed) {
        if (p.box->is_out_of_flow()) {
            p.box->static_x = p.x;
            p.box->static_y = p.y;
            continue;
        }
        p.box->x = p.x;
        p.box->y = p.y;
        if (cache_of(*p.box).current != p.key) layout_for(*p.box, *p.key);
    }
}

}  // namespace

BlockResult layout_block(BlockBox& box, double cb_width, std::optional<double> cb_height, bool new_context,
                         const SizeOverride* size) {
    if (!cacheable(box)) return lay_out(box, cb_width, cb_height, new_context, size);
    LayoutKey key{cb_width, cb_height, new_context, size ? std::optional<SizeOverride>(*size) : std::nullopt};
    LayoutCache& cache = cache_of(box);
    if (cache.current == key) return cache.current_result;
    for (const LayoutEntry& e : cache.entries)
        if (e.key == key) {
            BlockResult result = e.result;
            restore(box, e);
            cache.current = key;
            cache.current_result = result;
            return result;
        }
    // Laid out afresh, its fields mean nothing until it's done.
    cache.current.reset();
    BlockResult result = lay_out(box, cb_width, cb_height, new_context, size);
    cache.current = key;
    cache.current_result = result;
    if (restorable(box)) store(box, key, result);
    return result;
}

namespace {

BlockResult lay_out(BlockBox& box, double cb_width, std::optional<double> cb_height, bool new_context,
                    const SizeOverride* size) {
    if (box.table_part<BlockBox::TableWrapper>()) return layout_table(box, cb_width, cb_height, size);
    if (is_replaced(box)) return layout_replaced(box, cb_width, cb_height, size);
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
    } else if (((new_context && is_atomic_inline(box)) || is_control(box)) &&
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

    // A text control's inner editor is scrolled by its scroll offsets,
    // and is always at least a line tall, with a line more after a final
    // newline, as the placeholder break Blink adds gives it.
    std::optional<double> natural = control_size(box).height;
    if (box.element && box.element->shadow_pseudo() == U"-internal-inner-editor")
        if (auto* control = dynamic_cast<const forms::TextControl*>(box.element->shadow_host())) {
            for (auto& line : box.lines) {
                line.top -= control->scroll_y;
                line.baseline -= control->scroll_y;
                for (auto& f : line.fragments) f.x -= control->scroll_x;
            }
            double line = line_height_of(s);
            bool final_newline = !control->text().empty() && control->text().back() == '\n';
            natural = std::max(line, content.height + (final_newline ? line : 0));
            // Empty, its baseline is still its one line's.
            box.own_baseline.reset();
            if (box.lines.empty()) box.own_baseline = box.border[kTop] + box.padding[kTop] + line_metrics(s).above;
        }

    double h = height ? *height : natural ? *natural : content.height;
    // aspect-ratio with an auto height: the height from the width, kept
    // from going below the content's while min-height is auto and it
    // doesn't scroll (CSS Box Sizing 4 sections 4.1 and 4.3).
    if (!height && s.aspect_ratio) {
        const css::PreferredRatio& r = *s.aspect_ratio;
        double from_ratio = s.box_sizing == css::BoxSizing::BorderBox && !r.natural_first
                                ? std::max(0.0, box.width / r.value - frame_v)
                                : box.content_width() / r.value;
        bool automatic_minimum = std::holds_alternative<css::Auto>(s.min_height) &&
                                 s.overflow_x == css::Overflow::Visible && s.overflow_y == css::Overflow::Visible;
        h = automatic_minimum ? std::max(from_ratio, content.height) : from_ratio;
    }
    if (size && size->height) h = *height;
    else if (auto max = resolve(s.max_height, cb_height); max && h > content_of(*max)) h = content_of(*max);
    if (auto min = resolve(s.min_height, cb_height); min && h < content_of(*min)) h = content_of(*min);
    box.height = h + frame_v;
    // align-content on a block container (CSS Box Alignment 3).
    if (s.align_content == css::Alignment::Center && !is_flex_container(box) && !is_grid_container(box) &&
        h > content.height)
        shift_contents(box, (h - content.height) / 2);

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

}  // namespace

// ---- Intrinsic widths --------------------------------------------------------

namespace {
Intrinsic measure_intrinsic(const BlockBox& box, bool use_width);
}

Intrinsic intrinsic_widths(const BlockBox& box, bool use_width) {
    auto& kept = cache_of(box).intrinsic[use_width];
    if (!kept) {
        Intrinsic in = measure_intrinsic(box, use_width);
        // width: min-content or max-content contributes that size alone.
        const auto& s = *box.style;
        if (use_width && std::holds_alternative<css::MinContent>(s.width)) in.max = in.min;
        if (use_width && std::holds_alternative<css::MaxContent>(s.width)) in.min = in.max;
        // Its contributions keep to its min-width and max-width, as
        // Blink's min-content and max-content contributions do.
        if (use_width && !is_replaced(box) && !box.table_part<BlockBox::TableWrapper>()) {
            double frame = s.border_width[kLeft] + s.border_width[kRight];
            for (int side : {kLeft, kRight})
                if (auto* px = std::get_if<css::Px>(&s.padding[side])) frame += px->v;
            auto border_box = [&](double v) { return s.box_sizing == css::BoxSizing::BorderBox ? v : v + frame; };
            if (auto* max = std::get_if<css::Px>(&s.max_width)) {
                in.min = std::min(in.min, border_box(max->v));
                in.max = std::min(in.max, border_box(max->v));
            }
            if (auto* min = std::get_if<css::Px>(&s.min_width)) {
                in.min = std::max(in.min, border_box(min->v));
                in.max = std::max(in.max, border_box(min->v));
            }
        }
        kept = {in.min, in.max};
    }
    return {kept->first, kept->second};
}

namespace {

Intrinsic measure_intrinsic(const BlockBox& box, bool use_width) {
    if (box.table_part<BlockBox::TableWrapper>()) return table_intrinsic_widths(box);
    if (is_replaced(box)) return replaced_intrinsic_widths(box, use_width);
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
    if (auto natural = control_size(box).width) return {*natural + frame, *natural + frame};
    Intrinsic result{0, 0};
    if (!box.children.empty()) {
        for (const auto& child : box.children) {
            if (child->is_out_of_flow()) continue;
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
                line += c.max;
                // A line may break around it only where the block's
                // white-space lets it wrap.
                if (!wraps(box.style->white_space)) {
                    piece += c.min;
                    continue;
                }
                result.min = std::max({result.min, piece, c.min});
                piece = 0;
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

}  // namespace

}  // namespace internal

using namespace internal;

void layout_tree(BlockBox& root, double viewport_width, double viewport_height) {
    layout_block(root, viewport_width, viewport_height, true);
    root.x = root.margin[kLeft];
    root.y = root.margin[kTop];
    position_boxes(root, viewport_width, viewport_height);
}

}  // namespace layout
