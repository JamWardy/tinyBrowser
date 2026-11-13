// Normal flow, as CSS 2.1 section 9.4 has it, without margins, borders
// or padding until there's CSS; whitespace and line breaking as CSS
// Text 3 section 4 has them.

#include "layout/layout.h"

#include <cmath>

#include "platform/platform.h"

namespace layout {

namespace {

bool is_whitespace(char32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Inline content after whitespace processing's first phase: words,
// collapsed spaces where a line may break, and the rest.
struct Word {
    std::u32string text;
    const dom::Element* link;
    bool preserved;  // from white-space: pre, so never wrapped
};
struct Space {
    const dom::Element* link;
};
struct Tab {};
struct ForcedBreak {};
using Atom = std::variant<Word, Space, Tab, ForcedBreak>;

// Phase I: in normal text, each run of whitespace (newlines included)
// becomes one space, even across text runs; preserved text keeps its
// spaces, and its newlines become forced breaks.
std::vector<Atom> collapse(const std::vector<InlineItem>& content) {
    std::vector<Atom> atoms;
    bool after_space = false;
    auto add_char = [&](char32_t c, const TextRun& run) {
        if (auto* word = atoms.empty() ? nullptr : std::get_if<Word>(&atoms.back());
            word && word->link == run.link && word->preserved == run.preserve_whitespace)
            word->text += c;
        else
            atoms.push_back(Word{std::u32string(1, c), run.link, run.preserve_whitespace});
    };
    for (const InlineItem& item : content) {
        if (std::holds_alternative<LineBreak>(item)) {
            atoms.push_back(ForcedBreak{});
            after_space = false;
            continue;
        }
        const TextRun& run = std::get<TextRun>(item);
        for (char32_t c : run.text) {
            if (run.preserve_whitespace) {
                if (c == '\n')
                    atoms.push_back(ForcedBreak{});
                else if (c == '\t')
                    atoms.push_back(Tab{});
                else
                    add_char(c, run);
                after_space = false;
            } else if (is_whitespace(c)) {
                if (!after_space) atoms.push_back(Space{run.link});
                after_space = true;
            } else {
                add_char(c, run);
                after_space = false;
            }
        }
    }
    return atoms;
}

class LineBuilder {
public:
    LineBuilder(BlockBox& box) : box_(box) {
        const auto& m = platform::font_metrics();
        line_height_ = m.ascent + m.descent + m.line_gap;
        // Half the line gap goes above the text, half below (the
        // half-leading of CSS 2.1 section 10.8.1).
        baseline_offset_ = m.line_gap / 2 + m.ascent;
        space_width_ = platform::text_width(U" ");
        top_ = box.y;
    }

    void place(const std::vector<Atom>& atoms) {
        for (size_t i = 0; i < atoms.size();) {
            const Atom& atom = atoms[i];
            if (auto* space = std::get_if<Space>(&atom)) {
                // Phase II: a space at the start of a line goes.
                if (has_content_) pending_space_ = space;
                i++;
            } else if (std::holds_alternative<ForcedBreak>(atom)) {
                finish_line(true);
                i++;
            } else {
                // Words and tabs with no space between can't be split.
                size_t end = i;
                while (end < atoms.size() &&
                       (std::holds_alternative<Word>(atoms[end]) || std::holds_alternative<Tab>(atoms[end])))
                    end++;
                place_unbreakable(atoms, i, end);
                i = end;
            }
        }
        finish_line(false);
    }

private:
    void place_unbreakable(const std::vector<Atom>& atoms, size_t begin, size_t end) {
        double width = 0;
        bool wraps = true;
        for (size_t i = begin; i < end; i++) {
            if (auto* word = std::get_if<Word>(&atoms[i])) {
                width += platform::text_width(word->text);
                wraps = wraps && !word->preserved;
            } else {
                wraps = false;
            }
        }
        double space = pending_space_ ? space_width_ : 0;
        // Phase II: a space at the end of a line goes, so a line breaks
        // before the word, not the space.
        if (wraps && has_content_ && x_ + space + width > box_.width) finish_line(false);
        if (pending_space_ && has_content_) add_fragment(U" ", pending_space_->link, space_width_);
        pending_space_ = nullptr;

        for (size_t i = begin; i < end; i++) {
            if (auto* word = std::get_if<Word>(&atoms[i])) {
                add_fragment(word->text, word->link, platform::text_width(word->text));
            } else {
                // A tab moves to the next tab stop, eight spaces apart,
                // or the one after if that's under half a space away.
                double stop = space_width_ * 8;
                double next = (std::floor(x_ / stop) + 1) * stop;
                if (next - x_ < space_width_ / 2) next += stop;
                x_ = next;
                has_content_ = true;
            }
        }
    }

    void add_fragment(const std::u32string& text, const dom::Element* link, double width) {
        auto& fragments = line_.fragments;
        // Touching text in the same link draws as one piece.
        if (!fragments.empty() && fragments.back().link == link &&
            fragments.back().x + fragments.back().width == box_.x + x_) {
            fragments.back().text += text;
            fragments.back().width += width;
        } else {
            fragments.push_back({box_.x + x_, width, text, link});
        }
        x_ += width;
        has_content_ = true;
    }

    // A line with nothing on it takes no height, unless a forced break
    // ended it, as CSS 2.1 section 9.4.2 says of empty line boxes.
    void finish_line(bool forced) {
        line_.top = top_;
        line_.height = has_content_ || forced ? line_height_ : 0;
        line_.baseline = top_ + baseline_offset_;
        top_ += line_.height;
        if (line_.height > 0) box_.lines.push_back(std::move(line_));
        line_ = Line{};
        x_ = 0;
        has_content_ = false;
        pending_space_ = nullptr;
    }

    BlockBox& box_;
    double line_height_, baseline_offset_, space_width_;
    double top_;
    double x_ = 0;
    bool has_content_ = false;
    const Space* pending_space_ = nullptr;
    Line line_;

public:
    double bottom() const { return top_; }
};

void layout_block(BlockBox& box, double x, double y, double width) {
    box.x = x;
    box.y = y;
    box.width = width;
    box.lines.clear();
    if (!box.children.empty()) {
        double bottom = y;
        for (auto& child : box.children) {
            layout_block(*child, x, bottom, width);
            bottom += child->height;
        }
        box.height = bottom - y;
        return;
    }
    LineBuilder lines(box);
    lines.place(collapse(box.inline_content));
    box.height = lines.bottom() - y;
}

}  // namespace

void layout_tree(BlockBox& root, double width) { layout_block(root, 0, 0, width); }

const dom::Element* link_at(const BlockBox& box, double x, double y) {
    if (y < box.y || y >= box.y + box.height) return nullptr;
    for (const auto& child : box.children)
        if (const dom::Element* link = link_at(*child, x, y)) return link;
    for (const Line& line : box.lines) {
        if (y < line.top || y >= line.top + line.height) continue;
        for (const TextFragment& fragment : line.fragments)
            if (x >= fragment.x && x < fragment.x + fragment.width) return fragment.link;
    }
    return nullptr;
}

}  // namespace layout
