// CSS Flexible Box Layout 1, section 9's layout algorithm, in its order
// and with its names, for left-to-right horizontal text.

#include <algorithm>
#include <cmath>
#include <limits>

#include "layout/internal.h"

namespace layout::internal {

namespace {

using css::Alignment;
using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

struct Item {
    BlockBox* box;
    const css::ComputedStyle* style;
    // Margins on the main and cross axes, start then end; nullopt for auto.
    std::optional<double> main_margin[2], cross_margin[2];
    double frame_main = 0, frame_cross = 0;  // borders and padding
    double flex_base = 0, hypothetical = 0, target = 0;
    double min_main = 0, max_main = kInfinity;
    bool frozen = false;
    double cross = 0;         // its border-box cross size
    double baseline = 0;      // from the outer cross-start edge
    double main_position = 0, cross_position = 0;  // of the margin box, in the line

    double outer_main(double main) const { return main + main_margin[0].value_or(0) + main_margin[1].value_or(0); }
    double outer_cross() const { return cross + cross_margin[0].value_or(0) + cross_margin[1].value_or(0); }
};

struct FlexLine {
    std::vector<Item*> items;
    double cross = 0;
    double max_baseline = 0;  // the largest distance from a cross-start edge to a baseline
    double position = 0;
};

Alignment self_alignment(const Item& item, const css::ComputedStyle& container) {
    Alignment a = item.style->align_self == Alignment::Auto ? container.align_items : item.style->align_self;
    // normal behaves as stretch for flex items.
    return a == Alignment::Normal ? Alignment::Stretch : a;
}

class FlexLayout {
public:
    FlexLayout(BlockBox& container, double width, std::optional<double> height)
        : c_(container), s_(*container.style), width_(width), height_(height) {
        using D = css::FlexDirection;
        row_ = s_.flex_direction == D::Row || s_.flex_direction == D::RowReverse;
        reverse_main_ = s_.flex_direction == D::RowReverse || s_.flex_direction == D::ColumnReverse;
        main_available_ = row_ ? std::optional<double>(width_) : height_;
        cross_definite_ = row_ ? height_ : std::optional<double>(width_);
        auto gap = [&](const std::optional<css::LengthPercentage>& g, std::optional<double> basis) {
            if (!g) return 0.0;
            if (css::needs_basis(*g) && !basis) return 0.0;
            return resolve(*g, basis.value_or(0));
        };
        main_gap_ = gap(row_ ? s_.column_gap : s_.row_gap, main_available_);
        cross_gap_ = gap(row_ ? s_.row_gap : s_.column_gap, cross_definite_);
    }

    double run() {
        // 9.1: the items, in order-modified document order.
        for (auto& child : c_.children)
            if (!child->is_out_of_flow()) items_.push_back(make_item(*child));
        std::stable_sort(items_.begin(), items_.end(),
                         [](const Item& a, const Item& b) { return a.style->order < b.style->order; });

        // 9.2: flex base sizes and hypothetical main sizes.
        for (Item& item : items_) base_size(item);

        // 9.3: lines, then flexible lengths.
        collect_lines();
        double container_main = main_available_.value_or(0);
        if (!main_available_) {
            // An auto height for a column container: its max-content
            // size, the longest line.
            for (const FlexLine& line : lines_) container_main = std::max(container_main, line_hypothetical(line));
        }
        for (FlexLine& line : lines_) resolve_flexible_lengths(line, container_main);

        // 9.4: cross sizes.
        for (Item& item : items_) hypothetical_cross(item);
        for (FlexLine& line : lines_) line_cross_size(line);
        stretch_lines();
        for (FlexLine& line : lines_)
            for (Item* item : line.items) stretch_item(*item, line);

        // 9.5 and 9.6: alignment.
        for (FlexLine& line : lines_) align_main(line, container_main);
        double container_cross = container_cross_size();
        align_lines(container_cross);
        for (FlexLine& line : lines_)
            for (Item* item : line.items) align_cross(*item, line);

        place(container_main, container_cross);
        return row_ ? container_cross : container_main;
    }

    Intrinsic intrinsic() {
        Intrinsic result{0, 0};
        bool wrap = s_.flex_wrap != css::FlexWrap::Nowrap;
        int count = 0;
        for (auto& child : c_.children) {
            if (child->is_out_of_flow()) continue;
            Intrinsic in = intrinsic_widths(*child);
            double margins = 0;
            for (int side : {kLeft, kRight})
                if (auto* px = std::get_if<css::Px>(&child->style->margin[side])) margins += px->v;
            if (row_) {
                result.max += in.max + margins;
                result.min = wrap ? std::max(result.min, in.min + margins) : result.min + in.min + margins;
            } else {
                result.max = std::max(result.max, in.max + margins);
                result.min = std::max(result.min, in.min + margins);
            }
            count++;
        }
        if (row_ && count > 1) {
            double gap = s_.column_gap && std::holds_alternative<css::Px>(*s_.column_gap)
                             ? std::get<css::Px>(*s_.column_gap).v : 0;
            result.max += gap * (count - 1);
            if (!wrap) result.min += gap * (count - 1);
        }
        return result;
    }

private:
    Item make_item(BlockBox& box) {
        Item item;
        item.box = &box;
        item.style = box.style;
        set_edges(box, width_);
        const auto& s = *box.style;
        // Percentages of margins are of the container's width, both axes.
        auto margin = [&](int side) { return resolve(s.margin[side], width_); };
        int main_start = row_ ? kLeft : kTop, main_end = row_ ? kRight : kBottom;
        int cross_start = row_ ? kTop : kLeft, cross_end = row_ ? kBottom : kRight;
        item.main_margin[0] = margin(main_start);
        item.main_margin[1] = margin(main_end);
        item.cross_margin[0] = margin(cross_start);
        item.cross_margin[1] = margin(cross_end);
        item.frame_main = box.border[main_start] + box.padding[main_start] + box.border[main_end] + box.padding[main_end];
        item.frame_cross =
            box.border[cross_start] + box.padding[cross_start] + box.border[cross_end] + box.padding[cross_end];
        return item;
    }

    // A size property as a border-box size, if it's definite.
    std::optional<double> border_box(const Item& item, const css::LengthPercentageAuto& v, std::optional<double> basis,
                                     double frame) {
        auto size = resolve(v, basis);
        if (!size) return std::nullopt;
        return item.style->box_sizing == css::BoxSizing::BorderBox ? *size : *size + frame;
    }

    // The item's max-content main size: its widest for a row, its
    // height at its cross size for a column.
    double content_main_size(Item& item) {
        if (row_) return intrinsic_widths(*item.box).max;
        SizeOverride size{column_item_width(item), std::nullopt};
        layout_block(*item.box, width_, std::nullopt, true, &size);
        return item.box->height;
    }

    double min_content_main_size(Item& item) {
        if (row_) return intrinsic_widths(*item.box, false).min;
        return content_main_size(item);
    }

    // A column item's width: stretched to the container, or fit to its
    // content, unless it has one.
    double column_item_width(const Item& item) {
        if (auto w = border_box(item, item.style->width, width_, item.frame_cross)) return *w;
        double available = width_ - item.cross_margin[0].value_or(0) - item.cross_margin[1].value_or(0);
        bool auto_margin = !item.cross_margin[0] || !item.cross_margin[1];
        if (self_alignment(item, s_) == Alignment::Stretch && !auto_margin) return std::max(0.0, available);
        Intrinsic in = intrinsic_widths(*item.box);
        return std::min(std::max(in.min, available), in.max);
    }

    void base_size(Item& item) {
        const auto& s = *item.style;
        const css::LengthPercentageAuto& main_size = row_ ? s.width : s.height;
        std::optional<double> base;
        if (auto* px = std::get_if<css::Px>(&s.flex_basis)) {
            base = s.box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + item.frame_main;
        } else if (css::needs_basis(s.flex_basis) && main_available_) {
            double v = std::holds_alternative<css::Calc>(s.flex_basis)
                           ? std::get<css::Calc>(s.flex_basis).resolve(*main_available_)
                           : std::get<css::Percent>(s.flex_basis).v * *main_available_ / 100;
            base = s.box_sizing == css::BoxSizing::BorderBox ? v : v + item.frame_main;
        } else if (std::holds_alternative<css::Auto>(s.flex_basis)) {
            // flex-basis: auto takes the main size property's value.
            base = border_box(item, main_size, main_available_, item.frame_main);
        }
        item.flex_base = base ? *base : content_main_size(item);

        // The used min and max main sizes; an auto minimum is the
        // content-based minimum size (section 4.5).
        const css::LengthPercentageAuto& min = row_ ? s.min_width : s.min_height;
        const css::MaxSize& max = row_ ? s.max_width : s.max_height;
        if (auto m = resolve(max, main_available_))
            item.max_main = s.box_sizing == css::BoxSizing::BorderBox ? *m : *m + item.frame_main;
        if (std::holds_alternative<css::Auto>(min)) {
            double content = min_content_main_size(item);
            if (auto specified = border_box(item, main_size, main_available_, item.frame_main))
                content = std::min(content, *specified);
            item.min_main = std::min(content, item.max_main);
        } else if (auto m = border_box(item, min, main_available_, item.frame_main)) {
            item.min_main = *m;
        }
        item.hypothetical = std::max(item.frame_main, std::clamp(item.flex_base, item.min_main,
                                                                 std::max(item.min_main, item.max_main)));
    }

    double line_hypothetical(const FlexLine& line) {
        double sum = 0;
        for (const Item* item : line.items) sum += item->outer_main(item->hypothetical);
        return sum + main_gap_ * std::max(0.0, static_cast<double>(line.items.size()) - 1);
    }

    void collect_lines() {
        bool single = s_.flex_wrap == css::FlexWrap::Nowrap || !main_available_;
        FlexLine line;
        double used = 0;
        for (Item& item : items_) {
            double outer = item.outer_main(item.hypothetical);
            double with_gap = line.items.empty() ? outer : used + main_gap_ + outer;
            if (!single && !line.items.empty() && with_gap > *main_available_ + 0.01) {
                lines_.push_back(std::move(line));
                line = FlexLine{};
                with_gap = outer;
            }
            line.items.push_back(&item);
            used = with_gap;
        }
        if (!line.items.empty() || lines_.empty()) lines_.push_back(std::move(line));
    }

    // 9.7, with its freezing loop.
    void resolve_flexible_lengths(FlexLine& line, double container_main) {
        double gaps = main_gap_ * std::max(0.0, static_cast<double>(line.items.size()) - 1);
        double hypothetical_sum = gaps;
        for (Item* item : line.items) hypothetical_sum += item->outer_main(item->hypothetical);
        bool grow = hypothetical_sum < container_main;
        auto factor = [&](const Item& item) { return grow ? item.style->flex_grow : item.style->flex_shrink; };

        for (Item* item : line.items) {
            item->target = item->flex_base;
            item->frozen = false;
            if (factor(*item) == 0 || (grow && item->flex_base > item->hypothetical) ||
                (!grow && item->flex_base < item->hypothetical)) {
                item->frozen = true;
                item->target = item->hypothetical;
            }
        }
        auto free_space = [&] {
            double used = gaps;
            for (Item* item : line.items) used += item->outer_main(item->frozen ? item->target : item->flex_base);
            return container_main - used;
        };
        double initial_free = free_space();
        for (;;) {
            bool any_unfrozen = std::any_of(line.items.begin(), line.items.end(), [](Item* i) { return !i->frozen; });
            if (!any_unfrozen) break;
            double remaining = free_space();
            double factors = 0;
            for (Item* item : line.items)
                if (!item->frozen) factors += factor(*item);
            if (factors < 1 && std::abs(initial_free * factors) < std::abs(remaining)) remaining = initial_free * factors;
            if (remaining != 0) {
                if (grow) {
                    for (Item* item : line.items)
                        if (!item->frozen && factors > 0)
                            item->target = item->flex_base + remaining * factor(*item) / factors;
                } else {
                    double scaled_sum = 0;
                    for (Item* item : line.items)
                        if (!item->frozen) scaled_sum += factor(*item) * (item->flex_base - item->frame_main);
                    for (Item* item : line.items) {
                        if (item->frozen || scaled_sum <= 0) continue;
                        double scaled = factor(*item) * (item->flex_base - item->frame_main);
                        item->target = item->flex_base - std::abs(remaining) * scaled / scaled_sum;
                    }
                }
            }
            // Fix min and max violations, then freeze the over-flexed.
            double total_violation = 0;
            std::vector<double> violation(line.items.size(), 0);
            for (size_t i = 0; i < line.items.size(); i++) {
                Item* item = line.items[i];
                if (item->frozen) continue;
                double clamped = std::max({item->frame_main, item->min_main,
                                           std::min(item->target, item->max_main)});
                violation[i] = clamped - item->target;
                total_violation += violation[i];
                item->target = clamped;
            }
            for (size_t i = 0; i < line.items.size(); i++) {
                Item* item = line.items[i];
                if (item->frozen) continue;
                if (total_violation == 0 || (total_violation > 0 && violation[i] > 0) ||
                    (total_violation < 0 && violation[i] < 0))
                    item->frozen = true;
            }
        }
    }

    // Lays the item out at its used main size, its cross size auto.
    void hypothetical_cross(Item& item) {
        if (row_) {
            SizeOverride size{item.target, std::nullopt};
            layout_block(*item.box, width_, height_, true, &size);
            item.cross = item.box->height;
        } else {
            SizeOverride size{column_item_width(item), item.target};
            layout_block(*item.box, width_, std::nullopt, true, &size);
            item.cross = item.box->width;
        }
        // The baseline, from the outer cross-start edge; an item with no
        // line has one made from its border box's bottom.
        double baseline = first_baseline(*item.box).value_or(item.box->height);
        item.baseline = item.cross_margin[0].value_or(0) + (row_ ? baseline : item.box->height);
    }

    bool baseline_aligned(const Item& item) {
        return row_ && self_alignment(item, s_) == Alignment::Baseline && item.cross_margin[0] && item.cross_margin[1];
    }

    void line_cross_size(FlexLine& line) {
        if (s_.flex_wrap == css::FlexWrap::Nowrap && cross_definite_) {
            line.cross = *cross_definite_;
        } else {
            double above = 0, below = 0, largest = 0;
            for (Item* item : line.items) {
                if (baseline_aligned(*item)) {
                    above = std::max(above, item->baseline);
                    below = std::max(below, item->outer_cross() - item->baseline);
                } else {
                    largest = std::max(largest, item->outer_cross());
                }
            }
            line.cross = std::max({above + below, largest, 0.0});
            line.max_baseline = above;
        }
        if (line.max_baseline == 0)
            for (Item* item : line.items)
                if (baseline_aligned(*item)) line.max_baseline = std::max(line.max_baseline, item->baseline);
    }

    // align-content: stretch (or normal) shares out a definite cross size.
    void stretch_lines() {
        Alignment a = s_.align_content;
        if (!cross_definite_ || s_.flex_wrap == css::FlexWrap::Nowrap) return;
        if (a != Alignment::Stretch && a != Alignment::Normal) return;
        double used = cross_gap_ * std::max(0.0, static_cast<double>(lines_.size()) - 1);
        for (const FlexLine& line : lines_) used += line.cross;
        double extra = *cross_definite_ - used;
        if (extra > 0)
            for (FlexLine& line : lines_) line.cross += extra / lines_.size();
    }

    void stretch_item(Item& item, const FlexLine& line) {
        const css::LengthPercentageAuto& cross_size = row_ ? item.style->height : item.style->width;
        if (self_alignment(item, s_) != Alignment::Stretch || !std::holds_alternative<css::Auto>(cross_size) ||
            !item.cross_margin[0] || !item.cross_margin[1])
            return;
        double used = line.cross - item.cross_margin[0].value_or(0) - item.cross_margin[1].value_or(0);
        const css::LengthPercentageAuto& min = row_ ? item.style->min_height : item.style->min_width;
        const css::MaxSize& max = row_ ? item.style->max_height : item.style->max_width;
        if (auto m = resolve(max, cross_definite_)) used = std::min(used, *m);
        if (auto m = resolve(min, cross_definite_)) used = std::max(used, *m);
        used = std::max(used, item.frame_cross);
        if (std::abs(used - item.cross) < 0.01) return;
        item.cross = used;
        // Laid out again at that size, so its contents see it.
        SizeOverride size = row_ ? SizeOverride{item.target, used} : SizeOverride{used, item.target};
        layout_block(*item.box, width_, height_, true, &size);
    }

    // justify-content, after auto margins take any free space.
    void align_main(FlexLine& line, double container_main) {
        double used = main_gap_ * std::max(0.0, static_cast<double>(line.items.size()) - 1);
        int auto_margins = 0;
        for (Item* item : line.items) {
            used += item->outer_main(item->target);
            auto_margins += !item->main_margin[0] + !item->main_margin[1];
        }
        double free = container_main - used;
        if (free > 0 && auto_margins) {
            double each = free / auto_margins;
            for (Item* item : line.items)
                for (auto& m : item->main_margin)
                    if (!m) m = each;
            free = 0;
        }
        for (Item* item : line.items)
            for (auto& m : item->main_margin) m = m.value_or(0);

        Alignment j = s_.justify_content;
        double start = 0, between = main_gap_;
        size_t n = line.items.size();
        if (j == Alignment::FlexEnd || (j == Alignment::End || j == Alignment::Right)) {
            start = free;
        } else if (j == Alignment::Center) {
            start = free / 2;
        } else if (j == Alignment::SpaceBetween) {
            if (n > 1 && free > 0) between += free / (n - 1);
        } else if (j == Alignment::SpaceAround) {
            if (free > 0) {
                start = free / n / 2;
                between += free / n;
            } else {
                start = free / 2;
            }
        } else if (j == Alignment::SpaceEvenly) {
            if (free > 0) {
                start = free / (n + 1);
                between += free / (n + 1);
            } else {
                start = free / 2;
            }
        }
        // flex-start, start, left, normal and stretch all pack at the start.
        double position = start;
        for (Item* item : line.items) {
            item->main_position = position;
            position += item->outer_main(item->target) + between;
        }
    }

    double container_cross_size() {
        if (cross_definite_) return *cross_definite_;
        double sum = cross_gap_ * std::max(0.0, static_cast<double>(lines_.size()) - 1);
        for (const FlexLine& line : lines_) sum += line.cross;
        return sum;
    }

    void align_lines(double container_cross) {
        double used = cross_gap_ * std::max(0.0, static_cast<double>(lines_.size()) - 1);
        for (const FlexLine& line : lines_) used += line.cross;
        double free = container_cross - used;
        Alignment a = s_.align_content;
        size_t n = lines_.size();
        double start = 0, between = cross_gap_;
        if (a == Alignment::FlexEnd || a == Alignment::End) start = free;
        else if (a == Alignment::Center) start = free / 2;
        else if (a == Alignment::SpaceBetween && n > 1 && free > 0) between += free / (n - 1);
        else if (a == Alignment::SpaceAround && free > 0) { start = free / n / 2; between += free / n; }
        else if (a == Alignment::SpaceEvenly && free > 0) { start = free / (n + 1); between += free / (n + 1); }
        double position = start;
        for (FlexLine& line : lines_) {
            line.position = position;
            position += line.cross + between;
        }
    }

    void align_cross(Item& item, const FlexLine& line) {
        double outer = item.outer_cross();
        double free = line.cross - outer;
        if (!item.cross_margin[0] || !item.cross_margin[1]) {
            // Auto margins in the cross axis take the free space.
            double margins = (!item.cross_margin[0]) + (!item.cross_margin[1]);
            double each = std::max(0.0, free) / margins;
            if (!item.cross_margin[0]) item.cross_margin[0] = each;
            if (!item.cross_margin[1]) item.cross_margin[1] = each;
            item.cross_position = 0;
            return;
        }
        switch (self_alignment(item, s_)) {
        case Alignment::FlexEnd:
        case Alignment::End: item.cross_position = free; break;
        case Alignment::Center: item.cross_position = free / 2; break;
        case Alignment::Baseline:
            item.cross_position = baseline_aligned(item) ? line.max_baseline - item.baseline : 0;
            break;
        default: item.cross_position = 0;  // flex-start, start, stretch
        }
    }

    void place(double container_main, double container_cross) {
        double cx = c_.border[kLeft] + c_.padding[kLeft];
        double cy = c_.border[kTop] + c_.padding[kTop];
        bool reverse_cross = s_.flex_wrap == css::FlexWrap::WrapReverse;
        for (FlexLine& line : lines_) {
            for (Item* item : line.items) {
                double main_size = row_ ? item->box->width : item->box->height;
                double cross_size = row_ ? item->box->height : item->box->width;
                double main = item->main_position + *item->main_margin[0];
                if (reverse_main_) main = container_main - main - main_size;
                double cross = line.position + item->cross_position + item->cross_margin[0].value_or(0);
                if (reverse_cross) cross = container_cross - cross - cross_size;
                item->box->x = cx + (row_ ? main : cross);
                item->box->y = cy + (row_ ? cross : main);
                // Keep the used margins, for anything that reads them.
                int main_start = row_ ? kLeft : kTop, main_end = row_ ? kRight : kBottom;
                int cross_start = row_ ? kTop : kLeft, cross_end = row_ ? kBottom : kRight;
                item->box->margin[main_start] = *item->main_margin[0];
                item->box->margin[main_end] = *item->main_margin[1];
                item->box->margin[cross_start] = item->cross_margin[0].value_or(0);
                item->box->margin[cross_end] = item->cross_margin[1].value_or(0);
            }
        }
    }

    BlockBox& c_;
    const css::ComputedStyle& s_;
    double width_;
    std::optional<double> height_;
    bool row_ = true, reverse_main_ = false;
    std::optional<double> main_available_, cross_definite_;
    double main_gap_ = 0, cross_gap_ = 0;
    std::vector<Item> items_;
    std::vector<FlexLine> lines_;
};

}  // namespace

double layout_flex(BlockBox& container, double content_width, std::optional<double> content_height) {
    return FlexLayout(container, content_width, content_height).run();
}

Intrinsic flex_intrinsic_widths(const BlockBox& container) {
    return FlexLayout(const_cast<BlockBox&>(container), 0, std::nullopt).intrinsic();
}

}  // namespace layout::internal
