// CSS Tables 3 layout, with its names: the grid from the HTML spec's
// "forming a table" algorithm (section 3.3), track merging (3.3.2),
// collapsed borders (3.7), column measures (3.8), width (3.9) and height
// (3.10) distribution, and positions (3.11). For left-to-right
// horizontal text.

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

#include "layout/internal.h"

namespace layout::internal {

namespace {

using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// ---- Attributes of HTML table elements ---------------------------------

// The HTML rules for parsing non-negative integers.
std::optional<long> attribute_integer(const dom::Element* e, std::u32string_view name) {
    if (!e) return std::nullopt;
    auto v = e->attribute(name);
    if (!v) return std::nullopt;
    size_t i = 0;
    while (i < v->size() && ((*v)[i] == ' ' || (*v)[i] == '\t' || (*v)[i] == '\n' || (*v)[i] == '\f' || (*v)[i] == '\r'))
        i++;
    if (i < v->size() && (*v)[i] == '+') i++;
    if (i == v->size() || (*v)[i] < '0' || (*v)[i] > '9') return std::nullopt;
    long n = 0;
    while (i < v->size() && (*v)[i] >= '0' && (*v)[i] <= '9' && n < 1'000'000) n = n * 10 + ((*v)[i++] - '0');
    return n;
}

// A box's span attribute, used only where its element is the HTML element
// for its display type (section 3.3.1).
long span_of(const BlockBox& box, std::u32string_view element_name, std::u32string_view attribute, long fallback,
             long most) {
    if (!box.element || !box.element->is_html(element_name)) return fallback;
    auto n = attribute_integer(box.element, attribute);
    if (!n || *n == 0) return fallback;
    return std::min(*n, most);
}

bool is_cell_element(const BlockBox& b) {
    return b.element && (b.element->is_html(U"td") || b.element->is_html(U"th"));
}

// ---- Borders ---------------------------------------------------------------

struct Border {
    double width;
    css::BorderStyle style;
    css::Rgba colour;
};

int style_rank(css::BorderStyle s) {
    using B = css::BorderStyle;
    switch (s) {
    case B::Double: return 8;
    case B::Solid: return 7;
    case B::Dashed: return 6;
    case B::Dotted: return 5;
    case B::Ridge: return 4;
    case B::Outset: return 3;
    case B::Groove: return 2;
    case B::Inset: return 1;
    default: return 0;
    }
}

// Section 3.7.1.3: hidden first, then the widest, then by style.
bool more_specific(const Border& a, const Border& b) {
    bool ah = a.style == css::BorderStyle::Hidden, bh = b.style == css::BorderStyle::Hidden;
    if (ah != bh) return ah;
    if (a.width != b.width) return a.width > b.width;
    return style_rank(a.style) > style_rank(b.style);
}

Border border_of(const css::ComputedStyle& s, int side) {
    return {s.border_width[side], s.border_style[side], s.border_color[side]};
}

// ---- The table -------------------------------------------------------------

struct Cell {
    BlockBox* box;
    BlockBox* parent_row;    // the row box it's a child of
    BlockBox* parent_group;  // and that row's group, if any
    int row, column, rowspan, colspan;
    // Measures, outer widths with the cell's offsets.
    double min = 0, max = 0, percent = 0;
    bool fixed_width = false;  // a width that's a length, not auto or a percentage
    double height = 0, baseline = 0;
};

struct Column {
    BlockBox* box = nullptr;
    BlockBox* group = nullptr;
    double min = 0, max = 0, percent = 0;
    bool constrained = false;
    bool has_originating_cell = false;
    double width = 0, x = 0;
};

struct Row {
    BlockBox* box = nullptr;
    BlockBox* group = nullptr;
    double height = 0, baseline = 0, y = 0;
    bool has_baseline = false;
    std::optional<double> specified;  // a length height on the row or its one-row cells
    std::optional<double> percent;
};

class Table {
public:
    explicit Table(BlockBox& wrapper)
        : wrapper_(wrapper), grid_(*wrapper.children.back()), s_(*grid_.style) {
        collapsed_ = s_.border_collapse == css::BorderCollapse::Collapse;
        h_spacing_ = collapsed_ ? 0 : s_.border_spacing_horizontal;
        v_spacing_ = collapsed_ ? 0 : s_.border_spacing_vertical;
        fixed_mode_ = s_.table_layout == css::TableLayout::Fixed && !std::holds_alternative<css::Auto>(s_.width);
        form_grid();
        merge_tracks();
        if (collapsed_) collapse_borders();
    }

    Intrinsic intrinsic() {
        set_edges(grid_, 0);
        measure_columns(std::nullopt);
        double offsets = horizontal_offsets(), spacing = total_spacing();
        double grid_min = spacing + offsets, grid_max = spacing + offsets;
        for (const Column& c : columns_) {
            grid_min += c.min;
            grid_max += c.max;
        }
        double caption_min = caption_min_width();
        double min = std::max(grid_min, caption_min);
        if (auto* px = std::get_if<css::Px>(&s_.min_width)) min = std::max(min, px->v);
        if (auto* px = std::get_if<css::Px>(&s_.width)) {
            double w = std::max(width_property(px->v), min);
            return {w, w};
        }
        return {min, std::max(grid_max, min)};
    }

    BlockResult layout(double cb_width, std::optional<double> cb_height, const SizeOverride* size) {
        set_edges(grid_, cb_width);
        const auto& ws = *wrapper_.style;
        double margins = resolve(ws.margin[kLeft], cb_width).value_or(0) + resolve(ws.margin[kRight], cb_width).value_or(0);

        // 3.9.1: the table's width.
        std::optional<double> specified;
        if (size && size->width) specified = *size->width;
        else if (auto w = resolve(s_.width, cb_width)) specified = width_property(*w);
        measure_columns(specified);
        double offsets = horizontal_offsets(), spacing = total_spacing();
        double grid_min = spacing + offsets, grid_max = spacing + offsets;
        for (const Column& c : columns_) {
            grid_min += c.min;
            grid_max += c.max;
        }
        double used_min = std::max(grid_min, caption_min_width());
        if (auto min = resolve(s_.min_width, cb_width)) used_min = std::max(used_min, *min);
        double width = specified ? std::max(*specified, used_min)
                                 : std::max(std::min(grid_max, cb_width - margins), used_min);
        if (columns_.empty()) width = std::max(used_min, specified.value_or(0));
        double assignable = std::max(0.0, width - spacing - offsets);

        // 3.9.3: the columns' widths.
        if (fixed_mode_) distribute_fixed(assignable);
        else distribute_auto(assignable);
        double x = grid_.border[kLeft] + grid_.padding[kLeft] + h_spacing_;
        for (Column& c : columns_) {
            c.x = x;
            x += c.width + h_spacing_;
        }

        // 3.10: the rows' heights.
        lay_out_rows();
        std::optional<double> table_height;
        if (size && size->height) table_height = *size->height;
        else if (auto h = resolve(s_.height, cb_height)) table_height = height_property(*h);
        double frame_v = vertical_offsets();
        double rows_height = v_spacing_ * (rows_.size() + 1) + frame_v;
        for (const Row& r : rows_) rows_height += r.height;
        if (rows_.empty()) rows_height = frame_v;
        if (table_height && *table_height > rows_height) distribute_height(*table_height - frame_v - v_spacing_ * (rows_.size() + 1));
        double y = grid_.border[kTop] + grid_.padding[kTop] + v_spacing_;
        for (Row& r : rows_) {
            r.y = y;
            y += r.height + v_spacing_;
        }
        // y is now past the last row and the spacing after it.
        double grid_height = rows_.empty() ? frame_v : y + grid_.border[kBottom] + grid_.padding[kBottom];
        grid_height = std::max(grid_height, table_height.value_or(0));

        place_cells();
        place_tracks(width);

        // 3.11: captions above and below the grid, inside the wrapper.
        double top = 0;
        for (auto& child : wrapper_.children) {
            if (!child->table_part<BlockBox::TableCaption>() || child->style->caption_side != css::CaptionSide::Top)
                continue;
            top += place_caption(*child, width, top);
        }
        grid_.x = 0;
        grid_.y = top;
        grid_.width = width;
        grid_.height = grid_height;
        double bottom = top + grid_height;
        for (auto& child : wrapper_.children)
            if (child->table_part<BlockBox::TableCaption>() && child->style->caption_side == css::CaptionSide::Bottom)
                bottom += place_caption(*child, width, bottom);

        // The wrapper: as wide as the grid, its margins solved as a
        // block's (so auto margins centre it).
        wrapper_.border = {};
        wrapper_.padding = {};
        solve_width(wrapper_, cb_width, width);
        if (wrapper_.style->display == css::Display::InlineBlock || (size && size->width)) {
            wrapper_.margin[kLeft] = resolve(ws.margin[kLeft], cb_width).value_or(0);
            wrapper_.margin[kRight] = resolve(ws.margin[kRight], cb_width).value_or(0);
        }
        wrapper_.height = bottom;
        // A table's baseline is its first row's.
        wrapper_.own_baseline.reset();
        if (!rows_.empty()) wrapper_.own_baseline = top + rows_[0].y + rows_[0].baseline;

        BlockResult result;
        wrapper_.margin[kTop] = resolve(ws.margin[kTop], cb_width).value_or(0);
        wrapper_.margin[kBottom] = resolve(ws.margin[kBottom], cb_width).value_or(0);
        result.top.add(wrapper_.margin[kTop]);
        result.bottom.add(wrapper_.margin[kBottom]);
        return result;
    }

private:
    // ---- The grid (3.3) ----

    void form_grid() {
        // Columns from columns and column groups.
        for (auto& b : grid_.table_part<BlockBox::TableGrid>()->columns) {
            if (b->table_part<BlockBox::TableColumnGroup>()) {
                if (!b->children.empty()) {
                    for (auto& col : b->children) {
                        long span = span_of(*col, U"col", U"span", 1, 1000);
                        for (long i = 0; i < span; i++) columns_.push_back({col.get(), b.get()});
                    }
                } else {
                    long span = span_of(*b, U"colgroup", U"span", 1, 1000);
                    for (long i = 0; i < span; i++) columns_.push_back({nullptr, b.get()});
                }
            } else {
                long span = span_of(*b, U"col", U"span", 1, 1000);
                for (long i = 0; i < span; i++) columns_.push_back({b.get(), nullptr});
            }
        }
        explicit_columns_ = columns_.size();
        width_ = columns_.size();

        // Rows: the first header group first, the first footer group
        // last (section 2.1), then the HTML algorithm over them.
        std::vector<BlockBox*> order;
        BlockBox *header = nullptr, *footer = nullptr;
        for (auto& b : grid_.children) {
            auto d = b->style->display;
            if (!header && d == css::Display::TableHeaderGroup) header = b.get();
            else if (!footer && d == css::Display::TableFooterGroup) footer = b.get();
        }
        if (header) order.push_back(header);
        for (auto& b : grid_.children)
            if (b.get() != header && b.get() != footer) order.push_back(b.get());
        if (footer) order.push_back(footer);

        for (BlockBox* b : order) {
            if (b->table_part<BlockBox::TableRow>()) {
                process_row(*b, nullptr);
                continue;
            }
            end_row_group();
            for (auto& row : b->children) process_row(*row, b);
            end_row_group();
        }
        end_row_group();
        rows_.resize(height_);
        columns_.resize(width_);
        for (const Cell& c : cells_) columns_[c.column].has_originating_cell = true;
    }

    bool occupied(int x, int y) {
        auto it = slots_.find({y, x});
        return it != slots_.end();
    }

    void cover(size_t cell) {
        const Cell& c = cells_[cell];
        for (int y = c.row; y < c.row + c.rowspan; y++)
            for (int x = c.column; x < c.column + c.colspan; x++) slots_[{y, x}] = cell;
    }

    void grow_downward() {
        for (size_t i : downward_) {
            Cell& c = cells_[i];
            c.rowspan = std::max(c.rowspan, current_y_ - c.row + 1);
            cover(i);
        }
    }

    void end_row_group() {
        while (current_y_ < height_) {
            grow_downward();
            current_y_++;
        }
        downward_.clear();
    }

    void process_row(BlockBox& row, BlockBox* group) {
        if (height_ == current_y_) height_++;
        if (static_cast<int>(rows_.size()) < height_) rows_.resize(height_);
        rows_[current_y_].box = &row;
        rows_[current_y_].group = group;
        int x = 0;
        grow_downward();
        for (auto& child : row.children) {
            BlockBox& cell = *child;
            while (x < width_ && occupied(x, current_y_)) x++;
            if (x == width_) width_++;
            int colspan = is_cell_element(cell) ? static_cast<int>(span_of(cell, cell.element->local_name(), U"colspan", 1, 1000)) : 1;
            long rowspan = 1;
            if (is_cell_element(cell)) {
                auto n = attribute_integer(cell.element, U"rowspan");
                rowspan = n ? std::min(*n, 65534L) : 1;
            }
            bool grows = rowspan == 0;
            if (grows) rowspan = 1;
            width_ = std::max(width_, x + colspan);
            height_ = std::max(height_, current_y_ + static_cast<int>(rowspan));
            cells_.push_back({&cell, &row, group, current_y_, x, static_cast<int>(rowspan), colspan});
            cover(cells_.size() - 1);
            if (grows) downward_.push_back(cells_.size() - 1);
            x += colspan;
        }
        current_y_++;
        if (static_cast<int>(rows_.size()) < height_) rows_.resize(height_);
    }

    // 3.3.2: consecutive tracks spanned by exactly the same cells merge,
    // unless a row or column box defines the later one (and in fixed
    // mode, columns never merge).
    void merge_tracks() {
        auto spanning = [&](int track, bool rows) {
            std::set<size_t> set;
            for (size_t i = 0; i < cells_.size(); i++) {
                const Cell& c = cells_[i];
                int start = rows ? c.row : c.column, span = rows ? c.rowspan : c.colspan;
                if (start <= track && track < start + span) set.insert(i);
            }
            return set;
        };
        for (bool rows : {true, false}) {
            if (!rows && fixed_mode_) continue;
            for (int t = static_cast<int>(rows ? rows_.size() : columns_.size()) - 1; t >= 1; t--) {
                bool explicit_track = rows ? rows_[t].box != nullptr : t < static_cast<int>(explicit_columns_);
                if (explicit_track) continue;
                auto here = spanning(t, rows), before = spanning(t - 1, rows);
                if (here.empty() || here != before) continue;
                for (Cell& c : cells_) {
                    int& start = rows ? c.row : c.column;
                    int& span = rows ? c.rowspan : c.colspan;
                    if (start <= t && t < start + span) span--;
                    else if (start > t) start--;
                }
                if (rows) rows_.erase(rows_.begin() + t);
                else columns_.erase(columns_.begin() + t);
            }
        }
    }

    // ---- Collapsed borders (3.7) ----

    // The cells whose left (or top) edge meets this cell's right (or
    // bottom) edge, and the reverse.
    std::vector<size_t> cells_across(const Cell& c, bool vertical_edge, bool forward) {
        std::vector<size_t> out;
        for (size_t i = 0; i < cells_.size(); i++) {
            const Cell& o = cells_[i];
            if (vertical_edge) {
                int edge = forward ? c.column + c.colspan : c.column;
                bool touches = forward ? o.column == edge : o.column + o.colspan == edge;
                bool overlaps = o.row < c.row + c.rowspan && c.row < o.row + o.rowspan;
                if (touches && overlaps) out.push_back(i);
            } else {
                int edge = forward ? c.row + c.rowspan : c.row;
                bool touches = forward ? o.row == edge : o.row + o.rowspan == edge;
                bool overlaps = o.column < c.column + c.colspan && c.column < o.column + o.colspan;
                if (touches && overlaps) out.push_back(i);
            }
        }
        return out;
    }

    void collapse_borders() {
        // Each cell's borders become its own style's copy, to change,
        // made from the style it started with.
        auto fresh_style = [](BlockBox& b) {
            auto& saved = b.table_part<BlockBox::TableCell>()->saved_style;
            if (!saved) saved = std::make_unique<css::ComputedStyle>(*b.style);
            b.own_style = std::make_unique<css::ComputedStyle>(*saved);
            b.style = b.own_style.get();
        };
        for (Cell& c : cells_) fresh_style(*c.box);
        const css::ComputedStyle& table_style = table_style_before_collapse();
        std::vector<std::array<Border, 4>> borders;
        for (const Cell& c : cells_) {
            std::array<Border, 4> b;
            for (int side = 0; side < 4; side++) b[side] = border_of(*c.box->style, side);
            borders.push_back(b);
        }
        // Track borders along an edge take part (3.7.1.2).
        auto track_borders = [&](const Cell& c, int side, std::vector<Border>& candidates) {
            bool vertical = side == kLeft || side == kRight;
            if (vertical) {
                int column = side == kRight ? c.column + c.colspan - 1 : c.column;
                if (column < static_cast<int>(columns_.size())) {
                    if (columns_[column].box) candidates.push_back(border_of(*columns_[column].box->style, side));
                    if (columns_[column].group) candidates.push_back(border_of(*columns_[column].group->style, side));
                }
            } else {
                int row = side == kBottom ? c.row + c.rowspan - 1 : c.row;
                if (row < static_cast<int>(rows_.size())) {
                    if (rows_[row].box && !rows_[row].box->is_anonymous())
                        candidates.push_back(border_of(*rows_[row].box->style, side));
                    if (rows_[row].group) candidates.push_back(border_of(*rows_[row].group->style, side));
                }
            }
        };
        auto harmonize = [&](std::vector<std::pair<size_t, int>> set, bool table_edge, int table_side) {
            std::sort(set.begin(), set.end(), [&](auto a, auto b) {
                return std::tie(cells_[a.first].row, cells_[a.first].column) < std::tie(cells_[b.first].row, cells_[b.first].column);
            });
            Border winner{0, css::BorderStyle::None, {0, 0, 0, 0}};
            auto consider = [&](const Border& b) {
                if (more_specific(b, winner)) winner = b;
            };
            for (auto [cell, side] : set) consider(borders[cell][side]);
            for (auto [cell, side] : set) {
                std::vector<Border> tracks;
                track_borders(cells_[cell], side, tracks);
                for (const Border& b : tracks) consider(b);
            }
            if (table_edge) consider(border_of(table_style, table_side));
            for (auto [cell, side] : set) borders[cell][side] = winner;
            return winner;
        };

        for (size_t i = 0; i < cells_.size(); i++) {
            for (bool vertical : {true, false}) {
                int out_side = vertical ? kRight : kBottom, in_side = vertical ? kLeft : kTop;
                // The cell's right (bottom) border, the left (top) borders
                // it meets, and through rowspans, the borders they meet.
                std::set<std::pair<size_t, int>> set{{i, out_side}};
                std::vector<std::pair<size_t, int>> fresh{{i, out_side}};
                while (!fresh.empty()) {
                    std::vector<std::pair<size_t, int>> next;
                    for (auto [cell, side] : fresh) {
                        // Only through a cell spanning several tracks along
                        // the edge do further borders join in.
                        bool spans = vertical ? cells_[cell].rowspan > 1 : cells_[cell].colspan > 1;
                        if (cell != i && !spans) continue;
                        bool forward = side == out_side;
                        for (size_t o : cells_across(cells_[cell], vertical, forward)) {
                            std::pair<size_t, int> entry{o, forward ? in_side : out_side};
                            if (set.insert(entry).second) next.push_back(entry);
                        }
                    }
                    fresh = std::move(next);
                }
                // A border on the table's edge meets the table's.
                const Cell& c = cells_[i];
                bool edge = vertical ? c.column + c.colspan == static_cast<int>(columns_.size())
                                     : c.row + c.rowspan == static_cast<int>(rows_.size());
                harmonize({set.begin(), set.end()}, edge, out_side);
            }
            // The left and top table edges, which no cell's right or
            // bottom border reaches.
            const Cell& c = cells_[i];
            if (c.column == 0) harmonize({{i, kLeft}}, true, kLeft);
            if (c.row == 0) harmonize({{i, kTop}}, true, kTop);
        }

        // Each cell's border is half the winning width; the table's is half
        // the widest on each edge, and isn't drawn (it's transparent).
        std::array<double, 4> table_width{};
        for (size_t i = 0; i < cells_.size(); i++) {
            Cell& c = cells_[i];
            auto& s = *c.box->own_style;
            std::array<bool, 4> on_edge = {c.row == 0, c.column + c.colspan == static_cast<int>(columns_.size()),
                                           c.row + c.rowspan == static_cast<int>(rows_.size()), c.column == 0};
            for (int side = 0; side < 4; side++) {
                Border b = borders[i][side];
                bool drawn = b.style != css::BorderStyle::None && b.style != css::BorderStyle::Hidden;
                s.border_width[side] = drawn ? b.width / 2 : 0;
                s.border_style[side] = b.style;
                s.border_color[side] = b.colour;
                s.border_radius[side] = css::Px{0};
                if (on_edge[side] && drawn) table_width[side] = std::max(table_width[side], b.width / 2);
            }
            auto& paint = c.box->table_part<BlockBox::TableCell>()->paint.emplace();
            paint.collapsed = true;
            paint.table_edge = on_edge;
        }
        auto& ts = *grid_.own_style;
        ts = table_style;
        for (int side = 0; side < 4; side++) {
            ts.border_width[side] = table_width[side];
            ts.border_style[side] = css::BorderStyle::Solid;
            ts.border_color[side] = css::Rgba{0, 0, 0, 0};
            ts.padding[side] = css::Px{0};
            ts.border_radius[side] = css::Px{0};
        }
    }

    // ---- Measures (3.8) ----

    double horizontal_offsets() const {
        return grid_.style->border_width[kLeft] + grid_.style->border_width[kRight] +
               resolve(grid_.style->padding[kLeft], 0) + resolve(grid_.style->padding[kRight], 0);
    }
    double vertical_offsets() const {
        return grid_.border[kTop] + grid_.border[kBottom] + grid_.padding[kTop] + grid_.padding[kBottom];
    }
    double total_spacing() const { return columns_.empty() ? 0 : h_spacing_ * (columns_.size() + 1); }

    // The table's width or height property as a border-box size.
    double width_property(double w) const {
        if (s_.box_sizing == css::BoxSizing::BorderBox) return w;
        return w + horizontal_offsets();
    }
    double height_property(double h) const {
        if (s_.box_sizing == css::BoxSizing::BorderBox) return h;
        return h + vertical_offsets();
    }

    double caption_min_width() {
        double most = 0;
        for (auto& child : wrapper_.children) {
            if (!child->table_part<BlockBox::TableCaption>()) continue;
            double margins = 0;
            for (int side : {kLeft, kRight})
                if (auto* px = std::get_if<css::Px>(&child->style->margin[side])) margins += px->v;
            most = std::max(most, intrinsic_widths(*child).min + margins);
        }
        return most;
    }

    static double px_or(const css::LengthPercentageAuto& v, double fallback) {
        if (auto* px = std::get_if<css::Px>(&v)) return px->v;
        return fallback;
    }
    static double px_or(const css::MaxSize& v, double fallback) {
        if (auto* px = std::get_if<css::Px>(&v)) return px->v;
        return fallback;
    }
    static double percent_of(const css::LengthPercentageAuto& v) {
        if (auto* p = std::get_if<css::Percent>(&v)) return p->v;
        return 0;
    }

    // A cell's outer min-content and max-content widths and percentage
    // contribution (3.8.2).
    void measure_cell(Cell& c, bool constrained_column, std::optional<double> table_width) {
        const auto& s = *c.box->style;
        set_edges(*c.box, 0);
        double offsets = c.box->border[kLeft] + c.box->padding[kLeft] + c.box->border[kRight] + c.box->padding[kRight];
        auto content = [&](double border_box) { return s.box_sizing == css::BoxSizing::BorderBox ? border_box - offsets : border_box; };
        c.fixed_width = std::holds_alternative<css::Px>(s.width);
        if (fixed_mode_) {
            // Only the first row counts, and only widths it gives.
            double w = 0;
            if (auto* px = std::get_if<css::Px>(&s.width)) w = content(px->v) + offsets;
            else if (auto* p = std::get_if<css::Percent>(&s.width)) w = p->v * table_width.value_or(0) / 100;
            c.min = c.max = w;
            c.percent = percent_of(s.width);
            return;
        }
        Intrinsic in = intrinsic_widths(*c.box, false);
        double style_frame = s.border_width[kLeft] + s.border_width[kRight] + resolve(s.padding[kLeft], 0) + resolve(s.padding[kRight], 0);
        double min_content = std::max(0.0, in.min - style_frame), max_content = std::max(0.0, in.max - style_frame);
        double min_width = std::max(0.0, content(px_or(s.min_width, 0)));
        double width = c.fixed_width ? std::max(0.0, content(px_or(s.width, 0))) : 0;
        double max_width = content(px_or(s.max_width, kInfinity));
        c.min = std::max(min_width, min_content) + offsets;
        c.max = constrained_column ? std::max({min_width, width, min_content, std::min(max_width, width)}) + offsets
                                   : std::max({min_width, width, min_content, std::min(max_width, max_content)}) + offsets;
        double max_percent = std::holds_alternative<css::Percent>(s.max_width) ? std::get<css::Percent>(s.max_width).v : kInfinity;
        c.percent = std::min(percent_of(s.width), max_percent);
    }

    void measure_columns(std::optional<double> table_width) {
        for (Column& col : columns_) {
            col.min = col.max = col.percent = 0;
            col.constrained = false;
            for (BlockBox* b : {col.group, col.box}) {
                if (!b) continue;
                const auto& s = *b->style;
                double w = px_or(s.width, 0), min = px_or(s.min_width, 0);
                col.min = std::max(col.min, std::max(min, w));
                col.max = std::max(col.max, std::max(min, std::min(px_or(s.max_width, kInfinity), w)));
                col.percent = std::max(col.percent, percent_of(s.width));
                col.constrained |= std::holds_alternative<css::Px>(s.width);
            }
        }
        for (Cell& c : cells_)
            if (c.colspan == 1 && std::holds_alternative<css::Px>(c.box->style->width)) columns_[c.column].constrained = true;
        int largest = 1;
        for (Cell& c : cells_) {
            bool counts = !fixed_mode_ || c.row == 0;
            if (!counts) continue;
            measure_cell(c, c.colspan == 1 && columns_[c.column].constrained, table_width);
            largest = std::max(largest, c.colspan);
            if (c.colspan != 1) continue;
            Column& col = columns_[c.column];
            col.min = std::max(col.min, c.min);
            col.max = std::max(col.max, c.max);
            col.percent = std::max(col.percent, c.percent);
        }
        // Then cells spanning 2 columns, 3 and so on, each sharing what it
        // needs beyond its columns' widths so far (3.8.3).
        for (int span = 2; span <= largest; span++) {
            std::vector<double> min(columns_.size()), max(columns_.size()), percent(columns_.size());
            for (size_t i = 0; i < columns_.size(); i++) {
                min[i] = columns_[i].min;
                max[i] = columns_[i].max;
                percent[i] = columns_[i].percent;
            }
            for (const Cell& c : cells_) {
                if (c.colspan != span || (fixed_mode_ && c.row != 0)) continue;
                double base_min = 0, base_max = 0, spacing = h_spacing_ * (span - 1), base_percent = 0, zero_percent_max = 0;
                int zero_percent = 0;
                for (int i = c.column; i < c.column + span; i++) {
                    base_min += columns_[i].min;
                    base_max += columns_[i].max;
                    base_percent += columns_[i].percent;
                    if (columns_[i].percent == 0) {
                        zero_percent++;
                        zero_percent_max += columns_[i].max;
                    }
                }
                for (int i = c.column; i < c.column + span; i++) {
                    const Column& col = columns_[i];
                    double ratio_range = base_max - base_min > 0 ? (col.max - col.min) / (base_max - base_min) : 0;
                    double ratio_max = base_max > 0 ? col.max / base_max : 1.0 / span;
                    double min_contribution =
                        col.min + ratio_range * std::clamp(c.min - base_min - spacing, 0.0, base_max - base_min) +
                        ratio_max * std::max(0.0, c.min - base_max - spacing);
                    double max_contribution = col.max + ratio_max * std::max(0.0, c.max - base_max - spacing);
                    min[i] = std::max(min[i], min_contribution);
                    max[i] = std::max(max[i], max_contribution);
                    if (col.percent == 0) {
                        double share = zero_percent_max > 0 ? col.max / zero_percent_max : 1.0 / std::max(1, zero_percent);
                        percent[i] = std::max(percent[i], std::max(0.0, c.percent - base_percent) * share);
                    }
                }
            }
            for (size_t i = 0; i < columns_.size(); i++) {
                columns_[i].min = min[i];
                columns_[i].max = max[i];
                columns_[i].percent = percent[i];
            }
        }
        // Percentages add up to 100% at most, columns on the left first.
        double used = 0;
        for (Column& col : columns_) {
            col.percent = std::min(col.percent, std::max(0.0, 100 - used));
            used += col.percent;
            col.max = std::max(col.max, col.min);
        }
    }

    // ---- Width distribution (3.9.3) ----

    void distribute_auto(double assignable) {
        size_t n = columns_.size();
        if (!n) return;
        auto is_percent = [&](const Column& c) { return c.percent > 0; };
        std::vector<std::vector<double>> guesses(4, std::vector<double>(n));
        for (size_t i = 0; i < n; i++) {
            const Column& c = columns_[i];
            double percent_width = std::max(c.percent * assignable / 100, c.min);
            guesses[0][i] = c.min;
            guesses[1][i] = is_percent(c) ? percent_width : c.min;
            guesses[2][i] = is_percent(c) ? percent_width : c.constrained ? c.max : c.min;
            guesses[3][i] = is_percent(c) ? percent_width : c.max;
        }
        auto sum = [](const std::vector<double>& v) {
            double s = 0;
            for (double x : v) s += x;
            return s;
        };
        if (assignable <= sum(guesses[3])) {
            // Between the two guesses whose sums bound the width.
            for (int k = 0; k < 3; k++) {
                double lo = sum(guesses[k]), hi = sum(guesses[k + 1]);
                if (assignable <= hi || k == 2) {
                    double t = hi > lo ? std::clamp((assignable - lo) / (hi - lo), 0.0, 1.0) : 0;
                    for (size_t i = 0; i < n; i++)
                        columns_[i].width = guesses[k][i] + t * (guesses[k + 1][i] - guesses[k][i]);
                    return;
                }
            }
        }
        for (size_t i = 0; i < n; i++) columns_[i].width = guesses[3][i];
        distribute_excess(assignable - sum(guesses[3]));
    }

    // 3.9.3.2's rules for the width left over past every column's
    // preferred width, in their order.
    void distribute_excess(double excess) {
        if (excess <= 0) return;
        std::vector<Column*> grow;
        auto pick = [&](auto predicate) {
            grow.clear();
            for (Column& c : columns_)
                if (predicate(c)) grow.push_back(&c);
            return !grow.empty();
        };
        auto by = [&](auto weight) {
            double total = 0;
            for (Column* c : grow) total += weight(*c);
            for (Column* c : grow) c->width += total > 0 ? excess * weight(*c) / total : excess / grow.size();
        };
        auto equal = [](const Column&) { return 1.0; };
        auto max_content = [](const Column& c) { return c.max; };
        if (pick([](const Column& c) { return !c.constrained && c.has_originating_cell && c.percent == 0 && c.max > 0; }))
            by(max_content);
        else if (pick([](const Column& c) { return !c.constrained && c.has_originating_cell && c.percent == 0; }))
            by(equal);
        else if (pick([](const Column& c) { return c.constrained && c.percent == 0 && c.max > 0; }))
            by(max_content);
        else if (pick([](const Column& c) { return c.percent > 0; }))
            by([](const Column& c) { return c.percent; });
        else if (pick([](const Column& c) { return c.has_originating_cell; }))
            by(equal);
        else if (pick([](const Column&) { return true; }))
            by(equal);
    }

    // Fixed mode (3.9.3.1, and CSS 2.1 section 17.5.2.1): widths from
    // the columns and the first row; the rest shares what's left.
    void distribute_fixed(double assignable) {
        size_t n = columns_.size();
        if (!n) return;
        std::vector<std::optional<double>> width(n);
        std::vector<bool> is_percent(n, false);
        for (size_t i = 0; i < n; i++) {
            for (BlockBox* b : {columns_[i].box, columns_[i].group}) {
                if (!b || width[i]) continue;
                if (auto* px = std::get_if<css::Px>(&b->style->width)) width[i] = px->v;
                else if (auto* p = std::get_if<css::Percent>(&b->style->width)) width[i] = p->v * assignable / 100, is_percent[i] = true;
            }
        }
        for (const Cell& c : cells_) {
            if (c.row != 0) continue;
            const auto& s = *c.box->style;
            std::optional<double> w;
            if (std::holds_alternative<css::Px>(s.width)) w = c.min;
            else if (auto* p = std::get_if<css::Percent>(&s.width)) w = p->v * assignable / 100;
            if (!w) continue;
            for (int i = c.column; i < c.column + c.colspan; i++) {
                if (width[i]) continue;
                width[i] = (*w - h_spacing_ * (c.colspan - 1)) / c.colspan;
                is_percent[i] = std::holds_alternative<css::Percent>(s.width);
            }
        }
        // Percentages that would overflow are scaled to fit exactly.
        double percent_sum = 0, length_sum = 0;
        for (size_t i = 0; i < n; i++)
            if (width[i]) (is_percent[i] ? percent_sum : length_sum) += *width[i];
        if (percent_sum > 0 && percent_sum + length_sum > assignable) {
            double scale = std::max(0.0, assignable - length_sum) / percent_sum;
            for (size_t i = 0; i < n; i++)
                if (width[i] && is_percent[i]) *width[i] *= scale;
        }
        double defined = 0;
        int undefined = 0;
        for (size_t i = 0; i < n; i++) {
            if (width[i]) defined += *width[i];
            else undefined++;
        }
        double left = assignable - defined;
        for (size_t i = 0; i < n; i++)
            columns_[i].width = width[i] ? *width[i] : (undefined ? std::max(0.0, left / undefined) : 0);
        if (undefined || left <= 0) return;
        // Every column has a width and there's room left: lengths take it
        // in proportion, else percentages, else all equally.
        double lengths = 0, percents = 0;
        for (size_t i = 0; i < n; i++) (is_percent[i] ? percents : lengths) += columns_[i].width;
        for (size_t i = 0; i < n; i++) {
            if (lengths > 0) { if (!is_percent[i]) columns_[i].width += left * columns_[i].width / lengths; }
            else if (percents > 0) columns_[i].width += left * columns_[i].width / percents;
            else columns_[i].width += left / n;
        }
    }

    // ---- Heights (3.10) ----

    double cell_width(const Cell& c) const {
        double w = h_spacing_ * (c.colspan - 1);
        for (int i = c.column; i < c.column + c.colspan; i++) w += columns_[i].width;
        return w;
    }

    double rows_height(const Cell& c) const {
        double h = v_spacing_ * (c.rowspan - 1);
        for (int r = c.row; r < c.row + c.rowspan; r++) h += rows_[r].height;
        return h;
    }

    static bool is_empty(const BlockBox& b) {
        if (!b.lines.empty()) return false;
        for (const auto& child : b.children)
            if (!is_empty(*child)) return false;
        return true;
    }

    // The grid box's style before collapsing changed it, kept so the
    // table's own border takes part in harmonising afresh each time.
    const css::ComputedStyle& table_style_before_collapse() {
        auto& saved = grid_.table_part<BlockBox::TableGrid>()->saved_style;
        if (!saved) saved = std::make_unique<css::ComputedStyle>(*grid_.style);
        return *saved;
    }

    void lay_out_rows() {
        // Each cell at its columns' width, its height auto (first pass).
        for (Cell& c : cells_) {
            double w = cell_width(c);
            SizeOverride size{w, std::nullopt, true};
            layout_block(*c.box, w, std::nullopt, true, &size);
            double content_bottom = c.box->height - c.box->border[kBottom] - c.box->padding[kBottom];
            c.baseline = first_baseline(*c.box).value_or(content_bottom);
            c.height = c.box->height;
            // A specified height is a minimum for the cell.
            if (auto* px = std::get_if<css::Px>(&c.box->style->height)) {
                double frame = c.box->border[kTop] + c.box->padding[kTop] + c.box->border[kBottom] + c.box->padding[kBottom];
                double h = c.box->style->box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + frame;
                c.height = std::max(c.height, h);
            }
        }
        for (Row& r : rows_) {
            r.height = 0;
            r.has_baseline = false;
            r.specified.reset();
            r.percent.reset();
            if (r.box && !r.box->is_anonymous()) {
                if (auto* px = std::get_if<css::Px>(&r.box->style->height)) r.specified = px->v;
                else if (auto* p = std::get_if<css::Percent>(&r.box->style->height)) r.percent = p->v;
            }
        }
        // Rows from the cells in them alone: baseline-aligned cells set the
        // row's baseline, then the others need room (3.10.2).
        std::vector<double> above(rows_.size(), 0), below(rows_.size(), 0);
        for (const Cell& c : cells_) {
            if (c.box->style->vertical_align != css::VerticalAlign::Baseline) continue;
            Row& r = rows_[c.row];
            r.has_baseline = true;
            above[c.row] = std::max(above[c.row], c.baseline);
            if (c.rowspan == 1) below[c.row] = std::max(below[c.row], c.height - c.baseline);
        }
        for (size_t i = 0; i < rows_.size(); i++) {
            Row& r = rows_[i];
            r.baseline = above[i];
            r.height = above[i] + below[i];
            if (r.specified) r.height = std::max(r.height, *r.specified);
        }
        for (const Cell& c : cells_) {
            if (c.rowspan != 1) continue;
            Row& r = rows_[c.row];
            r.height = std::max(r.height, c.height);
            if (std::holds_alternative<css::Px>(c.box->style->height)) r.specified = std::max(r.specified.value_or(0), c.height);
            if (!r.has_baseline) r.baseline = std::max(r.baseline, c.box->height - c.box->border[kBottom] - c.box->padding[kBottom]);
        }
        // Cells spanning rows share what they still need over them, by
        // the rows' heights so far.
        int largest = 1;
        for (const Cell& c : cells_) largest = std::max(largest, c.rowspan);
        for (int span = 2; span <= largest; span++) {
            for (const Cell& c : cells_) {
                if (c.rowspan != span) continue;
                double have = rows_height(c);
                if (c.height <= have) continue;
                double extra = c.height - have, total = have - v_spacing_ * (span - 1);
                for (int r = c.row; r < c.row + span; r++)
                    rows_[r].height += total > 0 ? extra * rows_[r].height / total : extra / span;
            }
        }
    }

    // 3.10.5: a table taller than its rows shares the extra out.
    void distribute_height(double content_height) {
        double base = 0, reference = 0;
        std::vector<double> ref(rows_.size());
        for (size_t i = 0; i < rows_.size(); i++) {
            ref[i] = rows_[i].height;
            if (rows_[i].percent) ref[i] = std::max(ref[i], *rows_[i].percent * content_height / 100);
            base += rows_[i].height;
            reference += ref[i];
        }
        if (content_height <= reference) {
            double t = reference > base ? (content_height - base) / (reference - base) : 0;
            for (size_t i = 0; i < rows_.size(); i++) rows_[i].height += t * (ref[i] - rows_[i].height);
            return;
        }
        std::vector<size_t> auto_rows;
        for (size_t i = 0; i < rows_.size(); i++)
            if (!rows_[i].specified && !rows_[i].percent) auto_rows.push_back(i);
        double extra = content_height - reference;
        for (size_t i = 0; i < rows_.size(); i++) rows_[i].height = ref[i];
        if (auto_rows.empty())
            for (size_t i = 0; i < rows_.size(); i++) auto_rows.push_back(i);
        for (size_t i : auto_rows) rows_[i].height += extra / auto_rows.size();
    }

    // ---- Positions (3.11) ----

    // Moves a box's content down, as extra top padding would.
    static void shift_content(BlockBox& b, double dy) {
        if (dy == 0) return;
        for (Line& line : b.lines) {
            line.top += dy;
            line.baseline += dy;
            for (BlockBox* atomic : line.atomics) atomic->y += dy;
        }
        for (auto& piece : b.inline_pieces) piece.rect.y += dy;
        for (auto& child : b.children) child->y += dy;
        if (b.marker) b.marker->baseline += dy;
        if (b.own_baseline) *b.own_baseline += dy;
    }

    void place_cells() {
        for (Cell& c : cells_) {
            double full = rows_height(c);
            double offset = 0;
            switch (c.box->style->vertical_align) {
            case css::VerticalAlign::Top: offset = 0; break;
            case css::VerticalAlign::Middle: offset = (full - c.box->height) / 2; break;
            case css::VerticalAlign::Bottom: offset = full - c.box->height; break;
            case css::VerticalAlign::Baseline: offset = rows_[c.row].baseline - c.baseline; break;
            }
            shift_content(*c.box, std::max(0.0, offset));
            c.box->height = full;
            c.box->width = cell_width(c);

            // What painting the cell needs: the backgrounds beneath it,
            // and whether it's an empty one to hide.
            auto& cell_paint = c.box->table_part<BlockBox::TableCell>()->paint;
            if (!cell_paint) cell_paint.emplace();
            auto& paint = *cell_paint;
            paint.layers.clear();
            const Column& col = columns_[c.column];
            const Row& row = rows_[c.row];
            for (BlockBox* b : {col.group, col.box, row.group, row.box})
                if (b && !b->is_anonymous()) paint.layers.push_back(b->style->background_color);
            paint.hidden_empty = !collapsed_ && c.box->style->empty_cells == css::EmptyCells::Hide && is_empty(*c.box);
        }
    }

    // Rows, row groups, columns and column groups get rectangles too, for
    // their backgrounds and anything that asks; cells are placed relative
    // to their rows, rows to their groups, as the box tree nests them.
    void place_tracks(double table_width) {
        double inner_left = grid_.border[kLeft] + grid_.padding[kLeft];
        double inner_width = table_width - horizontal_offsets();
        std::map<BlockBox*, std::pair<double, double>> group_extent;  // top and bottom
        for (const Row& r : rows_) {
            if (!r.group) continue;
            auto [it, fresh] = group_extent.try_emplace(r.group, r.y, r.y + r.height);
            if (!fresh) it->second = {std::min(it->second.first, r.y), std::max(it->second.second, r.y + r.height)};
        }
        for (auto& [group, extent] : group_extent) {
            group->x = inner_left;
            group->y = extent.first;
            group->width = inner_width;
            group->height = extent.second - extent.first;
        }
        for (const Row& r : rows_) {
            if (!r.box) continue;
            double group_y = r.group ? r.group->y : 0, group_x = r.group ? r.group->x : 0;
            r.box->x = inner_left + h_spacing_ - group_x;
            r.box->y = r.y - group_y;
            r.box->width = inner_width - 2 * h_spacing_;
            r.box->height = r.height;
        }
        // A cell's box is its row box's child, whichever row it starts in.
        for (Cell& c : cells_) {
            double row_x = c.parent_row->x + (c.parent_group ? c.parent_group->x : 0);
            double row_y = c.parent_row->y + (c.parent_group ? c.parent_group->y : 0);
            c.box->x = columns_[c.column].x - row_x;
            c.box->y = rows_[c.row].y - row_y;
        }
        double top = grid_.border[kTop] + grid_.padding[kTop];
        double height = 0;
        for (const Row& r : rows_) height = std::max(height, r.y + r.height - top);
        // A column group spans its columns.
        std::map<BlockBox*, std::pair<double, double>> column_extent;  // left and right
        for (const Column& col : columns_) {
            if (!col.group) continue;
            auto [it, fresh] = column_extent.try_emplace(col.group, col.x, col.x + col.width);
            if (!fresh) it->second = {std::min(it->second.first, col.x), std::max(it->second.second, col.x + col.width)};
        }
        for (auto& [group, extent] : column_extent) {
            group->x = extent.first;
            group->y = top;
            group->width = extent.second - extent.first;
            group->height = height;
        }
        for (Column& col : columns_) {
            if (!col.box) continue;
            double gx = col.group ? col.group->x : 0, gy = col.group ? col.group->y : 0;
            col.box->x = col.x - gx;
            col.box->y = top - gy;
            col.box->width = col.width;
            col.box->height = height;
        }
    }

    double place_caption(BlockBox& caption, double table_width, double y) {
        layout_block(caption, table_width, std::nullopt, true);
        caption.x = caption.margin[kLeft];
        caption.y = y + caption.margin[kTop];
        return caption.margin[kTop] + caption.height + caption.margin[kBottom];
    }

    BlockBox& wrapper_;
    BlockBox& grid_;
    const css::ComputedStyle& s_;
    bool collapsed_ = false, fixed_mode_ = false;
    double h_spacing_ = 0, v_spacing_ = 0;

    std::vector<Cell> cells_;
    std::vector<Column> columns_;
    std::vector<Row> rows_;
    size_t explicit_columns_ = 0;
    int width_ = 0, height_ = 0, current_y_ = 0;
    std::map<std::pair<int, int>, size_t> slots_;  // (row, column) to cell
    std::vector<size_t> downward_;
};

}  // namespace

BlockResult layout_table(BlockBox& wrapper, double cb_width, std::optional<double> cb_height, const SizeOverride* size) {
    return Table(wrapper).layout(cb_width, cb_height, size);
}

Intrinsic table_intrinsic_widths(const BlockBox& wrapper) {
    return Table(const_cast<BlockBox&>(wrapper)).intrinsic();
}

}  // namespace layout::internal
