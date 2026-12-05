// CSS Grid Layout 1: the explicit and implicit grid (section 7), item
// placement (8.5), the track sizing algorithm (11.3 to 11.8), and
// alignment (10), with the spec's names, for left-to-right horizontal
// text.

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <set>

#include "layout/internal.h"

namespace layout::internal {

namespace {

using css::Alignment;
using css::kBottom;
using css::kLeft;
using css::kRight;
using css::kTop;
constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr int kColumns = 0, kRows = 1;

// ---- Tracks --------------------------------------------------------------

// A track's sizing functions with percentages resolved, or turned into
// auto where the grid's size isn't known yet (section 7.2.1).
struct Breadth {
    enum class Kind { Fixed, Fr, Auto, MinContent, MaxContent } kind;
    double value = 0;  // pixels for Fixed, the factor for Fr
};

struct Track {
    Breadth min, max;
    std::optional<double> fit_content;  // fit-content()'s limit
    double base = 0, limit = 0;
    bool infinitely_growable = false;
    double position = 0;  // after alignment, from the content box's edge

    bool min_intrinsic() const {
        return min.kind == Breadth::Kind::Auto || min.kind == Breadth::Kind::MinContent ||
               min.kind == Breadth::Kind::MaxContent;
    }
    bool max_intrinsic() const {
        return max.kind == Breadth::Kind::Auto || max.kind == Breadth::Kind::MinContent ||
               max.kind == Breadth::Kind::MaxContent;
    }
    bool flexible() const { return max.kind == Breadth::Kind::Fr; }
    // auto and fit-content() count as max-content for growth limits.
    bool max_is_max_content() const {
        return max.kind == Breadth::Kind::MaxContent || max.kind == Breadth::Kind::Auto;
    }
};

Breadth resolve_breadth(const css::TrackBreadth& b, std::optional<double> basis) {
    using K = Breadth::Kind;
    if (auto* px = std::get_if<css::Px>(&b)) return {K::Fixed, px->v};
    if (auto* p = std::get_if<css::Percent>(&b)) {
        if (basis) return {K::Fixed, p->v * *basis / 100};
        return {K::Auto, 0};
    }
    if (auto* c = std::get_if<css::Calc>(&b)) {
        if (basis) return {K::Fixed, c->resolve(*basis)};
        return {K::Auto, 0};
    }
    if (auto* fr = std::get_if<css::Fr>(&b)) return {K::Fr, fr->v};
    if (std::holds_alternative<css::MinContent>(b)) return {K::MinContent, 0};
    if (std::holds_alternative<css::MaxContent>(b)) return {K::MaxContent, 0};
    return {K::Auto, 0};
}

Track make_track(const css::TrackSize& size, std::optional<double> basis) {
    Track t;
    t.min = resolve_breadth(size.min, basis);
    t.max = resolve_breadth(size.max, basis);
    if (size.fit_content) {
        if (auto* px = std::get_if<css::Px>(&*size.fit_content)) t.fit_content = px->v;
        else if (basis) t.fit_content = resolve(*size.fit_content, *basis);
    }
    return t;
}

// The explicit grid in one axis: its tracks' sizes and its lines' names,
// with auto-repeat expanded.
struct ExplicitAxis {
    std::vector<css::TrackSize> tracks;
    std::vector<css::LineNames> names;  // one per line
    std::vector<bool> auto_fit;          // which tracks came from repeat(auto-fit, ...)
};

// How many times repeat(auto-fill or auto-fit) repeats (section
// 7.2.3.2): as many as fit the size, or that reach the minimum, or once.
int repetitions(const css::TrackList& list, double gap, std::optional<double> size, std::optional<double> min_size) {
    const auto& rep = *list.auto_repeat;
    auto definite = [&](const Breadth& b) { return b.kind == Breadth::Kind::Fixed; };
    std::optional<double> basis = size ? size : min_size;
    auto track_size = [&](const css::TrackSize& t) -> std::optional<double> {
        Breadth min = resolve_breadth(t.min, basis), max = resolve_breadth(t.max, basis);
        if (definite(max)) return definite(min) ? std::max(max.value, min.value) : max.value;
        if (definite(min)) return min.value;
        return std::nullopt;
    };
    double fixed = 0;
    for (const auto& t : list.tracks) fixed += track_size(t).value_or(0);
    double repeated = 0;
    for (const auto& t : rep.tracks) {
        auto s = track_size(t);
        if (!s) return 1;
        repeated += std::max(1.0, *s);  // floored, so a 0 doesn't repeat forever
    }
    size_t others = list.tracks.size(), k = rep.tracks.size();
    auto total = [&](int n) { return fixed + n * repeated + gap * (others + n * k - 1); };
    if (size) {
        int n = 1;
        while (n < 10000 && total(n + 1) <= *size) n++;
        return n;
    }
    if (min_size) {
        int n = 1;
        while (n < 10000 && total(n) < *min_size) n++;
        return n;
    }
    return 1;
}

ExplicitAxis explicit_axis(const css::TrackList& list, double gap, std::optional<double> size,
                           std::optional<double> min_size) {
    ExplicitAxis out;
    auto add_names = [&](const css::LineNames& names) {
        out.names.back().insert(out.names.back().end(), names.begin(), names.end());
    };
    if (!list.auto_repeat) {
        out.tracks = list.tracks;
        out.names = list.names;
        out.auto_fit.assign(out.tracks.size(), false);
        return out;
    }
    // names has one more entry here: the lines before and after the
    // repeat, each joined to its edge.
    const auto& rep = *list.auto_repeat;
    int n = repetitions(list, gap, size, min_size);
    out.names.push_back(list.names[0]);
    for (size_t i = 0; i < list.tracks.size() + 1; i++) {
        if (i == rep.before_track) {
            for (int k = 0; k < n; k++) {
                add_names(rep.names[0]);
                for (size_t j = 0; j < rep.tracks.size(); j++) {
                    out.tracks.push_back(rep.tracks[j]);
                    out.auto_fit.push_back(rep.fit);
                    out.names.push_back(rep.names[j + 1]);
                }
            }
            add_names(list.names[i + 1]);
        }
        if (i == list.tracks.size()) break;
        out.tracks.push_back(list.tracks[i]);
        out.auto_fit.push_back(false);
        size_t names_after = i + 1 + (i + 1 > rep.before_track ? 1 : 0);
        out.names.push_back(list.names[names_after]);
    }
    return out;
}

// ---- Placement -------------------------------------------------------------

struct Item {
    BlockBox* box;
    const css::ComputedStyle* style;
    int start[2] = {0, 0}, end[2] = {0, 0};  // lines, by axis
    bool definite[2] = {false, false};
    int span[2] = {1, 1};
    // Laid out for the row sizes: height, and the baseline shim.
    double outer_height = 0, baseline = 0, shim = 0;
    bool baseline_aligned = false;
};

// The lines of one axis, for resolving grid-row and grid-column.
class Lines {
public:
    Lines(const ExplicitAxis& axis, const css::GridAreas& areas, bool rows) : count_(axis.tracks.size()) {
        count_ = std::max<int>(count_, rows ? areas.rows : areas.columns);
        names_.resize(count_ + 1);
        for (size_t i = 0; i < axis.names.size() && i < names_.size(); i++) names_[i] = axis.names[i];
        // Each named area names its edge lines name-start and name-end.
        for (const auto& [name, a] : areas.areas) {
            names_[rows ? a.row_start : a.column_start].push_back(name + U"-start");
            names_[rows ? a.row_end : a.column_end].push_back(name + U"-end");
        }
    }

    int explicit_tracks() const { return count_; }

    bool named(int line, const std::u32string& name) const {
        if (line < 0 || line > count_) return false;
        const auto& n = names_[line];
        return std::find(n.begin(), n.end(), name) != n.end();
    }

    // A line as grid-*-start or grid-*-end gives it, which may be
    // outside the explicit grid.
    int resolve(const css::GridLineAt& at, bool is_start) const {
        if (at.name_only) {
            // First the edge of a named area.
            std::u32string edge = at.name + (is_start ? U"-start" : U"-end");
            for (int i = 0; i <= count_; i++)
                if (named(i, edge)) return i;
        }
        if (at.name.empty()) return at.number > 0 ? at.number - 1 : count_ + 1 + at.number;
        std::vector<int> found;
        for (int i = 0; i <= count_; i++)
            if (named(i, at.name)) found.push_back(i);
        int n = static_cast<int>(found.size());
        // Past the named ones, every implicit line counts as named.
        if (at.number > 0) return at.number <= n ? found[at.number - 1] : count_ + (at.number - n);
        int m = -at.number;
        return m <= n ? found[n - m] : -(m - n);
    }

    // The line a span reaches from another line, forward or back.
    int span_from(int from, const css::GridSpan& span, int direction) const {
        if (span.name.empty()) return from + direction * span.count;
        int line = from, left = span.count;
        while (left > 0) {
            line += direction;
            bool implicit = line < 0 || line > count_;
            if (implicit || named(line, span.name)) left--;
        }
        return line;
    }

private:
    int count_;
    std::vector<css::LineNames> names_;
};

// One axis of an item's placement from its two properties, as sections
// 8.3 and 8.3.1 resolve them.
void place_axis(Item& item, int axis, const css::GridLine& start, const css::GridLine& end, const Lines& lines) {
    auto* s_line = std::get_if<css::GridLineAt>(&start);
    auto* e_line = std::get_if<css::GridLineAt>(&end);
    auto* s_span = std::get_if<css::GridSpan>(&start);
    auto* e_span = std::get_if<css::GridSpan>(&end);
    auto definite = [&](int a, int b) {
        if (a > b) std::swap(a, b);
        if (a == b) b = a + 1;
        item.start[axis] = a;
        item.end[axis] = b;
        item.definite[axis] = true;
        item.span[axis] = b - a;
    };
    if (s_line && e_line) return definite(lines.resolve(*s_line, true), lines.resolve(*e_line, false));
    if (s_line && e_span) {
        int a = lines.resolve(*s_line, true);
        return definite(a, lines.span_from(a, *e_span, 1));
    }
    if (s_span && e_line) {
        int b = lines.resolve(*e_line, false);
        return definite(lines.span_from(b, *s_span, -1), b);
    }
    if (s_line) {
        int a = lines.resolve(*s_line, true);
        return definite(a, a + 1);
    }
    if (e_line) {
        int b = lines.resolve(*e_line, false);
        return definite(b - 1, b);
    }
    // Auto-placed: a span, the start's if both are spans; one to a named
    // line is 1.
    const css::GridSpan* span = s_span ? s_span : e_span;
    item.definite[axis] = false;
    item.span[axis] = span && span->name.empty() ? span->count : 1;
}

// Which cells are taken, growing as the grid does.
class Occupancy {
public:
    bool free(int major, int minor, int major_span, int minor_span) const {
        for (int a = major; a < major + major_span; a++)
            for (int b = minor; b < minor + minor_span; b++)
                if (cells_.count({a, b})) return false;
        return true;
    }
    void take(int major, int minor, int major_span, int minor_span) {
        for (int a = major; a < major + major_span; a++)
            for (int b = minor; b < minor + minor_span; b++) cells_.insert({a, b});
    }

private:
    std::set<std::pair<int, int>> cells_;
};

// ---- The grid --------------------------------------------------------------

struct Axis {
    std::vector<Track> tracks;
    double gap = 0;
    int explicit_start = 0;  // the first explicit track's index
};

class Grid {
public:
    Grid(BlockBox& container, std::optional<double> width, std::optional<double> height)
        : c_(container), s_(*container.style), width_(width), height_(height) {
        for (auto& child : c_.children) {
            if (child->is_out_of_flow()) continue;
            set_edges(*child, width_.value_or(0));
            items_.push_back({child.get(), child->style});
        }
        std::stable_sort(items_.begin(), items_.end(),
                         [](const Item& a, const Item& b) { return a.style->order < b.style->order; });
        auto gap = [](const std::optional<css::LengthPercentage>& g, std::optional<double> basis) {
            if (!g) return 0.0;
            if (css::needs_basis(*g) && !basis) return 0.0;
            return resolve(*g, basis.value_or(0));
        };
        axes_[kColumns].gap = gap(s_.column_gap, width_);
        axes_[kRows].gap = gap(s_.row_gap, height_);
        place();
    }

    double layout() {
        size_columns(Constraint::None);
        size_rows();
        align_tracks();
        lay_out_items();
        return rows_total();
    }

    Intrinsic intrinsic() {
        size_columns(Constraint::Min);
        double min = columns_total();
        size_columns(Constraint::Max);
        return {min, columns_total()};
    }

private:
    enum class Constraint { None, Min, Max };

    // ---- Placement (section 8.5) ----

    void place() {
        double min_width = 0, min_height = 0;
        if (auto* px = std::get_if<css::Px>(&s_.min_width)) min_width = px->v;
        if (auto* px = std::get_if<css::Px>(&s_.min_height)) min_height = px->v;
        auto max_of = [](const css::MaxSize& m) -> std::optional<double> {
            if (auto* px = std::get_if<css::Px>(&m)) return px->v;
            return std::nullopt;
        };
        // auto-fill counts against the size, else the maximum size.
        std::optional<double> fill_width = width_ ? width_ : max_of(s_.max_width);
        std::optional<double> fill_height = height_ ? height_ : max_of(s_.max_height);
        ExplicitAxis columns = explicit_axis(s_.grid_template_columns, axes_[kColumns].gap, fill_width,
                                             min_width > 0 ? std::optional<double>(min_width) : std::nullopt);
        ExplicitAxis rows = explicit_axis(s_.grid_template_rows, axes_[kRows].gap, fill_height,
                                          min_height > 0 ? std::optional<double>(min_height) : std::nullopt);
        Lines column_lines(columns, s_.grid_template_areas, false), row_lines(rows, s_.grid_template_areas, true);

        for (Item& item : items_) {
            const auto& st = *item.style;
            place_axis(item, kColumns, st.grid_column_start, st.grid_column_end, column_lines);
            place_axis(item, kRows, st.grid_row_start, st.grid_row_end, row_lines);
        }

        // Lines before the explicit grid make implicit tracks there:
        // shift everything so the first track is 0.
        int offset[2] = {0, 0};
        for (const Item& item : items_)
            for (int axis : {kColumns, kRows})
                if (item.definite[axis]) offset[axis] = std::max(offset[axis], -item.start[axis]);
        for (Item& item : items_)
            for (int axis : {kColumns, kRows})
                if (item.definite[axis]) {
                    item.start[axis] += offset[axis];
                    item.end[axis] += offset[axis];
                }

        // The flow's major axis is the one the cursor moves down.
        int major = s_.grid_auto_flow_column ? kColumns : kRows, minor = 1 - major;
        bool dense = s_.grid_auto_flow_dense;
        int minor_explicit = (minor == kColumns ? column_lines : row_lines).explicit_tracks();
        Occupancy taken;
        auto take = [&](Item& item) {
            taken.take(item.start[major], item.start[minor], item.span[major], item.span[minor]);
        };
        for (Item& item : items_)
            if (item.definite[major] && item.definite[minor]) take(item);

        // Items locked to a row (a column, flowing by column).
        std::map<int, int> row_cursor;
        for (Item& item : items_) {
            if (!item.definite[major] || item.definite[minor]) continue;
            int column = dense ? 0 : row_cursor[item.start[major]];
            while (!taken.free(item.start[major], column, item.span[major], item.span[minor])) column++;
            set_auto(item, minor, column);
            row_cursor[item.start[major]] = column + item.span[minor];
            take(item);
        }

        // The implicit grid's columns: the explicit ones, those the
        // placed items reach, and room for the widest auto span.
        int minor_count = offset[minor] + minor_explicit;
        for (const Item& item : items_) {
            if (item.definite[minor]) minor_count = std::max(minor_count, item.end[minor]);
            else minor_count = std::max(minor_count, item.span[minor]);
        }

        int cursor_major = 0, cursor_minor = 0;
        for (Item& item : items_) {
            if (item.definite[major]) continue;
            if (dense) cursor_major = cursor_minor = 0;
            if (item.definite[minor]) {
                if (!dense && item.start[minor] < cursor_minor) cursor_major++;
                cursor_minor = item.start[minor];
                while (!taken.free(cursor_major, cursor_minor, item.span[major], item.span[minor])) cursor_major++;
            } else {
                for (;;) {
                    while (cursor_minor + item.span[minor] <= minor_count &&
                           !taken.free(cursor_major, cursor_minor, item.span[major], item.span[minor]))
                        cursor_minor++;
                    if (cursor_minor + item.span[minor] <= minor_count) break;
                    cursor_major++;
                    cursor_minor = 0;
                }
                set_auto(item, minor, cursor_minor);
            }
            set_auto(item, major, cursor_major);
            take(item);
        }

        build_tracks(kColumns, columns, offset[kColumns], s_.grid_template_areas.columns, s_.grid_auto_columns);
        build_tracks(kRows, rows, offset[kRows], s_.grid_template_areas.rows, s_.grid_auto_rows);
    }

    static void set_auto(Item& item, int axis, int start) {
        item.start[axis] = start;
        item.end[axis] = start + item.span[axis];
    }

    // The tracks of an axis: implicit ones before, the explicit ones, and
    // implicit ones after, sized by grid-auto-*; then empty auto-fit
    // tracks collapsed away.
    void build_tracks(int axis, const ExplicitAxis& ex, int before, int area_tracks,
                      const std::vector<css::TrackSize>& auto_sizes) {
        int explicit_count = std::max<int>(ex.tracks.size(), area_tracks);
        int count = before + explicit_count;
        for (const Item& item : items_) count = std::max(count, item.end[axis]);
        std::optional<double> basis = axis == kColumns ? width_ : height_;
        int n = static_cast<int>(auto_sizes.size());
        std::vector<Track> tracks;
        std::vector<bool> collapse;
        for (int i = 0; i < count; i++) {
            int e = i - before;  // its index in the explicit grid
            css::TrackSize size;
            bool fit = false;
            if (e >= 0 && e < static_cast<int>(ex.tracks.size())) {
                size = ex.tracks[e];
                fit = ex.auto_fit[e];
            } else if (e >= explicit_count) {
                size = auto_sizes[(e - explicit_count) % n];
            } else if (e < 0) {
                size = auto_sizes[((n - 1 - ((-e - 1) % n)) % n + n) % n];
            } else {
                size = auto_sizes[(e - static_cast<int>(ex.tracks.size())) % n];
            }
            tracks.push_back(make_track(size, basis));
            collapse.push_back(fit);
        }
        // An auto-fit track no item is in collapses: it and a gap go.
        for (const Item& item : items_)
            for (int i = item.start[axis]; i < item.end[axis] && i < count; i++) collapse[i] = false;
        std::vector<int> new_index(count + 1);
        int kept = 0;
        for (int i = 0; i < count; i++) {
            new_index[i] = kept;
            if (!collapse[i]) axes_[axis].tracks.push_back(tracks[i]), kept++;
        }
        new_index[count] = kept;
        for (Item& item : items_) {
            item.start[axis] = new_index[item.start[axis]];
            item.end[axis] = new_index[item.end[axis]];
            item.span[axis] = item.end[axis] - item.start[axis];
        }
        axes_[axis].explicit_start = before;
    }

    // ---- Contributions ----

    struct Contributions {
        double minimum, min_content, max_content;
    };

    double margin(const Item& item, int side) {
        // Auto margins count as 0 while sizing tracks (section 10.2).
        return resolve(item.style->margin[side], width_.value_or(0)).value_or(0);
    }

    // Whether the item's automatic minimum size is its content-based
    // minimum (section 6.6): it spans a track with an auto minimum, and
    // no flexible ones if it spans several.
    bool content_based_minimum(const Item& item, int axis) {
        const auto& tracks = axes_[axis].tracks;
        bool any_auto = false, any_flex = false;
        for (int i = item.start[axis]; i < item.end[axis]; i++) {
            any_auto |= tracks[i].min.kind == Breadth::Kind::Auto;
            any_flex |= tracks[i].flexible();
        }
        return any_auto && !(item.span[axis] > 1 && any_flex);
    }

    // The most a content-based minimum may be where every spanned track
    // has a fixed maximum: their sum.
    std::optional<double> fixed_max_sum(const Item& item, int axis) {
        const auto& a = axes_[axis];
        double sum = a.gap * (item.span[axis] - 1);
        for (int i = item.start[axis]; i < item.end[axis]; i++) {
            if (a.tracks[i].max.kind != Breadth::Kind::Fixed) return std::nullopt;
            sum += a.tracks[i].max.value;
        }
        return sum;
    }

    Contributions column_contributions(const Item& item) {
        double margins = margin(item, kLeft) + margin(item, kRight);
        Intrinsic in = intrinsic_widths(*item.box);
        Contributions c{0, in.min + margins, in.max + margins};
        const auto& s = *item.style;
        if (std::holds_alternative<css::Px>(s.width)) {
            c.minimum = c.min_content;
            return c;
        }
        double frame = item.box->border[kLeft] + item.box->padding[kLeft] + item.box->border[kRight] +
                       item.box->padding[kRight];
        double minimum = 0;
        if (auto* px = std::get_if<css::Px>(&s.min_width)) {
            minimum = s.box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + frame;
        } else if (std::holds_alternative<css::Auto>(s.min_width) && content_based_minimum(item, kColumns)) {
            minimum = intrinsic_widths(*item.box, false).min;
            if (auto cap = fixed_max_sum(item, kColumns)) minimum = std::min(minimum, *cap - margins);
        }
        c.minimum = std::max(minimum, frame) + margins;
        return c;
    }

    Contributions row_contributions(const Item& item) {
        double h = item.outer_height + item.shim;
        Contributions c{0, h, h};
        const auto& s = *item.style;
        if (!std::holds_alternative<css::Auto>(s.height)) {
            c.minimum = h;
            return c;
        }
        double margins = margin(item, kTop) + margin(item, kBottom);
        double frame = item.box->border[kTop] + item.box->padding[kTop] + item.box->border[kBottom] +
                       item.box->padding[kBottom];
        double minimum = 0;
        if (auto* px = std::get_if<css::Px>(&s.min_height)) {
            minimum = s.box_sizing == css::BoxSizing::BorderBox ? px->v : px->v + frame;
        } else if (std::holds_alternative<css::Auto>(s.min_height) && content_based_minimum(item, kRows)) {
            minimum = item.outer_height - margins;
            if (auto cap = fixed_max_sum(item, kRows)) minimum = std::min(minimum, *cap - margins);
        }
        c.minimum = std::max(minimum, frame) + margins + item.shim;
        return c;
    }

    // ---- The track sizing algorithm (sections 11.3 to 11.8) ----

    void size_columns(Constraint constraint) {
        std::vector<Contributions> contributions;
        for (const Item& item : items_) contributions.push_back(column_contributions(item));
        size_tracks(kColumns, constraint, constraint == Constraint::None ? width_ : std::nullopt, contributions,
                    s_.justify_content);
    }

    void size_rows() {
        // Each item is laid out in its columns' width to find its height.
        for (Item& item : items_) {
            double area = area_size(item, kColumns);
            double width = item_width(item, area);
            SizeOverride size{width, std::nullopt};
            layout_block(*item.box, area, std::nullopt, true, &size);
            item.outer_height = item.box->height + margin(item, kTop) + margin(item, kBottom);
            item.baseline = margin(item, kTop) + first_baseline(*item.box).value_or(item.box->height);
        }
        shim_baselines();
        std::vector<Contributions> contributions;
        for (const Item& item : items_) contributions.push_back(row_contributions(item));
        // An auto height sizes rows as for a max-content constraint
        // (section 11.2).
        size_tracks(kRows, height_ ? Constraint::None : Constraint::Max, height_, contributions, s_.align_content);
    }

    Alignment align_self(const Item& item) const {
        Alignment a = item.style->align_self == Alignment::Auto ? s_.align_items : item.style->align_self;
        return a;
    }
    Alignment justify_self(const Item& item) const {
        Alignment a = item.style->justify_self == Alignment::Auto ? s_.justify_items : item.style->justify_self;
        return a;
    }

    // Baseline alignment in the block axis: items in one row with
    // align-self: baseline share a baseline; each is shimmed down so they
    // line up (section 11.5).
    void shim_baselines() {
        std::map<int, double> row_baseline;
        for (Item& item : items_) {
            item.shim = 0;
            item.baseline_aligned = align_self(item) == Alignment::Baseline && item.span[kRows] == 1 &&
                                    std::holds_alternative<css::Auto>(item.style->margin[kTop]) == false &&
                                    std::holds_alternative<css::Auto>(item.style->margin[kBottom]) == false;
            if (item.baseline_aligned)
                row_baseline[item.start[kRows]] = std::max(row_baseline[item.start[kRows]], item.baseline);
        }
        for (Item& item : items_)
            if (item.baseline_aligned) item.shim = row_baseline[item.start[kRows]] - item.baseline;
    }

    void size_tracks(int axis, Constraint constraint, std::optional<double> available,
                     const std::vector<Contributions>& contributions, Alignment content) {
        auto& tracks = axes_[axis].tracks;
        double gap = axes_[axis].gap;

        // 11.4: initial base sizes and growth limits.
        for (Track& t : tracks) {
            t.base = t.min.kind == Breadth::Kind::Fixed ? t.min.value : 0;
            t.limit = t.max.kind == Breadth::Kind::Fixed ? t.max.value : kInfinity;
            t.limit = std::max(t.limit, t.base);
            t.infinitely_growable = false;
        }

        // 11.5: intrinsic sizes, first from items in one track.
        auto spans_flex = [&](const Item& item) {
            for (int i = item.start[axis]; i < item.end[axis]; i++)
                if (tracks[i].flexible()) return true;
            return false;
        };
        // The limited min-content contribution, for auto minimums under a
        // constraint: limited by a fixed maximum, floored by the minimum.
        auto limited = [&](const Item& item, const Contributions& c, double contribution) {
            double cap = kInfinity;
            bool all_fixed = true;
            double sum = gap * (item.span[axis] - 1);
            for (int i = item.start[axis]; i < item.end[axis]; i++) {
                const Track& t = tracks[i];
                if (t.max.kind == Breadth::Kind::Fixed) sum += t.max.value;
                else if (t.fit_content) sum += *t.fit_content;
                else all_fixed = false;
            }
            if (all_fixed) cap = sum;
            return std::max(std::min(contribution, cap), c.minimum);
        };
        for (size_t ti = 0; ti < tracks.size(); ti++) {
            Track& t = tracks[ti];
            if (t.flexible() || !(t.min_intrinsic() || t.max_intrinsic())) continue;
            double min_c = 0, max_c = 0, minimum = 0, limited_min = 0;
            bool any = false;
            for (size_t k = 0; k < items_.size(); k++) {
                const Item& item = items_[k];
                if (item.span[axis] != 1 || item.start[axis] != static_cast<int>(ti)) continue;
                const Contributions& c = contributions[k];
                any = true;
                min_c = std::max(min_c, c.min_content);
                max_c = std::max(max_c, c.max_content);
                minimum = std::max(minimum, c.minimum);
                limited_min = std::max(limited_min, limited(item, c, c.min_content));
            }
            if (!any) continue;
            switch (t.min.kind) {
            case Breadth::Kind::MinContent: t.base = std::max(0.0, min_c); break;
            case Breadth::Kind::MaxContent: t.base = std::max(0.0, max_c); break;
            case Breadth::Kind::Auto:
                t.base = std::max(0.0, constraint != Constraint::None ? limited_min : minimum);
                break;
            default: break;
            }
            if (t.max.kind == Breadth::Kind::MinContent) {
                t.limit = min_c;
            } else if (t.max_is_max_content()) {
                t.limit = max_c;
                if (t.fit_content) t.limit = std::min(t.limit, std::max(*t.fit_content, t.base));
            }
            t.limit = std::max(t.limit, t.base);
        }

        // Then items spanning several tracks, none flexible, by span.
        int largest = 1;
        for (const Item& item : items_) largest = std::max(largest, item.span[axis]);
        for (int span = 2; span <= largest; span++) {
            std::vector<size_t> group;
            for (size_t k = 0; k < items_.size(); k++)
                if (items_[k].span[axis] == span && !spans_flex(items_[k])) group.push_back(k);
            if (!group.empty()) spanning_steps(axis, group, contributions, constraint, false, limited);
        }
        // Then items spanning flexible tracks, all together, growing only
        // those.
        std::vector<size_t> flex_group;
        for (size_t k = 0; k < items_.size(); k++)
            if (spans_flex(items_[k])) flex_group.push_back(k);
        if (!flex_group.empty()) spanning_steps(axis, flex_group, contributions, constraint, true, limited);
        for (Track& t : tracks)
            if (std::isinf(t.limit)) t.limit = t.base;

        // 11.6: maximize tracks.
        auto used = [&] {
            double sum = gap * std::max(0.0, static_cast<double>(tracks.size()) - 1);
            for (const Track& t : tracks) sum += t.base;
            return sum;
        };
        if (constraint == Constraint::Max) {
            for (Track& t : tracks) t.base = std::max(t.base, t.limit);
        } else if (constraint == Constraint::None && available) {
            double free = *available - used();
            distribute_equally(tracks, free, [](const Track& t) { return t.limit; });
        }

        // 11.7: expand flexible tracks.
        bool any_flex = std::any_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.flexible(); });
        if (any_flex && constraint != Constraint::Min) {
            double fraction;
            std::optional<double> free = available ? std::optional<double>(*available - used()) : std::nullopt;
            if (constraint == Constraint::None && free && *free <= 0) {
                fraction = 0;
            } else if (constraint == Constraint::None && available) {
                std::vector<size_t> all(tracks.size());
                for (size_t i = 0; i < all.size(); i++) all[i] = i;
                fraction = fr_size(tracks, all, *available, gap);
            } else {
                fraction = 0;
                for (const Track& t : tracks)
                    if (t.flexible()) fraction = std::max(fraction, t.max.value > 1 ? t.base / t.max.value : t.base);
                for (size_t k = 0; k < items_.size(); k++) {
                    if (!spans_flex(items_[k])) continue;
                    std::vector<size_t> spanned;
                    for (int i = items_[k].start[axis]; i < items_[k].end[axis]; i++) spanned.push_back(i);
                    fraction = std::max(fraction, fr_size(tracks, spanned, contributions[k].max_content, gap));
                }
            }
            for (Track& t : tracks)
                if (t.flexible()) t.base = std::max(t.base, fraction * t.max.value);
        }

        // 11.8: stretch auto tracks.
        if ((content == Alignment::Normal || content == Alignment::Stretch) && constraint == Constraint::None &&
            available) {
            double free = *available - used();
            int autos = 0;
            for (const Track& t : tracks) autos += t.max.kind == Breadth::Kind::Auto;
            if (free > 0 && autos)
                for (Track& t : tracks)
                    if (t.max.kind == Breadth::Kind::Auto) t.base += free / autos;
        }
    }

    // 11.7.1: the largest an fr can be and still fit the space.
    static double fr_size(const std::vector<Track>& tracks, const std::vector<size_t>& which, double space,
                          double gap) {
        std::set<size_t> inflexible;
        for (;;) {
            double leftover = space - gap * std::max(0.0, static_cast<double>(which.size()) - 1);
            double factors = 0;
            for (size_t i : which) {
                if (tracks[i].flexible() && !inflexible.count(i)) factors += tracks[i].max.value;
                else leftover -= tracks[i].base;
            }
            double fr = leftover / std::max(1.0, factors);
            bool restart = false;
            for (size_t i : which)
                if (tracks[i].flexible() && !inflexible.count(i) && fr * tracks[i].max.value < tracks[i].base) {
                    inflexible.insert(i);
                    restart = true;
                }
            if (!restart) return std::max(0.0, fr);
        }
    }

    // Grows tracks' base sizes equally by up to `space`, each stopping at
    // its limit.
    static void distribute_equally(std::vector<Track>& tracks, double space,
                                   const std::function<double(const Track&)>& limit) {
        while (space > 0.001) {
            std::vector<Track*> growing;
            for (Track& t : tracks)
                if (t.base < limit(t) - 0.001) growing.push_back(&t);
            if (growing.empty()) return;
            double share = space / growing.size();
            for (Track* t : growing) {
                double give = std::min(share, limit(*t) - t->base);
                t->base += give;
                space -= give;
            }
        }
    }

    enum class Affects { Base, Limit };
    enum class Kind { Minimum, MinContent, MaxContent, LimitedMinContent, LimitedMaxContent };

    // The steps of section 11.5 for spanning items, in order.
    template <typename Limited>
    void spanning_steps(int axis, const std::vector<size_t>& group, const std::vector<Contributions>& c,
                        Constraint constraint, bool flex_only, Limited limited) {
        auto& tracks = axes_[axis].tracks;
        using BK = Breadth::Kind;
        auto only_flex = [&](const Track& t) { return !flex_only || t.flexible(); };
        // For intrinsic minimums.
        distribute(axis, Affects::Base, group, c,
                   constraint != Constraint::None ? Kind::LimitedMinContent : Kind::Minimum,
                   [&](const Track& t) { return only_flex(t) && t.min_intrinsic(); }, limited, flex_only);
        // For content-based minimums.
        distribute(axis, Affects::Base, group, c, Kind::MinContent,
                   [&](const Track& t) {
                       return only_flex(t) && (t.min.kind == BK::MinContent || t.min.kind == BK::MaxContent);
                   },
                   limited, flex_only);
        // For max-content minimums.
        if (constraint == Constraint::Max)
            distribute(axis, Affects::Base, group, c, Kind::LimitedMaxContent,
                       [&](const Track& t) {
                           return only_flex(t) && (t.min.kind == BK::Auto || t.min.kind == BK::MaxContent);
                       },
                       limited, flex_only);
        distribute(axis, Affects::Base, group, c, Kind::MaxContent,
                   [&](const Track& t) { return only_flex(t) && t.min.kind == BK::MaxContent; }, limited, flex_only);
        for (Track& t : tracks) t.limit = std::max(t.limit, t.base);
        if (flex_only) return;  // flexible tracks' maximums aren't intrinsic
        // For intrinsic maximums, then max-content maximums.
        distribute(axis, Affects::Limit, group, c, Kind::MinContent,
                   [&](const Track& t) { return t.max_intrinsic(); }, limited, false);
        distribute(axis, Affects::Limit, group, c, Kind::MaxContent,
                   [&](const Track& t) { return t.max_is_max_content(); }, limited, false);
    }

    // 11.5.1: distributing extra space across spanned tracks.
    template <typename Limited>
    void distribute(int axis, Affects affects, const std::vector<size_t>& group, const std::vector<Contributions>& c,
                    Kind kind, const std::function<bool(const Track&)>& affected, Limited limited, bool by_flex) {
        auto& tracks = axes_[axis].tracks;
        double gap = axes_[axis].gap;
        std::vector<double> planned(tracks.size(), 0);
        auto size_of = [&](const Track& t) {
            if (affects == Affects::Base) return t.base;
            return std::isinf(t.limit) ? t.base : t.limit;
        };
        auto limit_of = [&](const Track& t) {
            if (affects == Affects::Base) return t.fit_content ? std::min(t.limit, *t.fit_content) : t.limit;
            if (!std::isinf(t.limit) && !t.infinitely_growable) return t.limit;
            return t.fit_content ? *t.fit_content : kInfinity;
        };
        for (size_t k : group) {
            const Item& item = items_[k];
            double contribution = 0;
            switch (kind) {
            case Kind::Minimum: contribution = c[k].minimum; break;
            case Kind::MinContent: contribution = c[k].min_content; break;
            case Kind::MaxContent: contribution = c[k].max_content; break;
            case Kind::LimitedMinContent: contribution = limited(item, c[k], c[k].min_content); break;
            case Kind::LimitedMaxContent: contribution = limited(item, c[k], c[k].max_content); break;
            }
            std::vector<size_t> spanned, targets, others;
            double sum = gap * (item.span[axis] - 1);
            for (int i = item.start[axis]; i < item.end[axis]; i++) {
                spanned.push_back(i);
                sum += size_of(tracks[i]);
                (affected(tracks[i]) ? targets : others).push_back(i);
            }
            double space = std::max(0.0, contribution - sum);
            if (targets.empty() || space <= 0) continue;
            std::vector<double> incurred(tracks.size(), 0);
            auto weight = [&](size_t i) { return by_flex ? tracks[i].max.value : 1.0; };
            // Shares the space out (by flex factor, for flexible tracks),
            // each track stopping at its limit if limits apply.
            auto grow = [&](const std::vector<size_t>& which, bool use_limits) {
                std::set<size_t> frozen;
                while (space > 0.001) {
                    std::vector<size_t> open;
                    for (size_t i : which)
                        if (!frozen.count(i)) open.push_back(i);
                    if (open.empty()) return;
                    double weights = 0;
                    for (size_t i : open) weights += weight(i);
                    double before = space;
                    for (size_t i : open) {
                        double share = weights > 0 ? before * weight(i) / weights : before / open.size();
                        double room = use_limits ? limit_of(tracks[i]) - size_of(tracks[i]) - incurred[i] : kInfinity;
                        double give = std::min(share, std::max(0.0, room));
                        if (room <= share) frozen.insert(i);
                        incurred[i] += give;
                        space -= give;
                    }
                }
            };
            grow(targets, true);
            if (space > 0.001 && !others.empty()) grow(others, true);
            if (space > 0.001) {
                // Beyond the limits, into the tracks most able to take it.
                std::vector<size_t> beyond;
                for (size_t i : targets) {
                    const Track& t = tracks[i];
                    bool fits = affects == Affects::Limit ? t.max_intrinsic()
                              : kind == Kind::MaxContent || kind == Kind::LimitedMaxContent ? t.max_is_max_content()
                                                                                            : t.max_intrinsic();
                    if (fits) beyond.push_back(i);
                }
                if (beyond.empty() && affects == Affects::Base) beyond = targets;
                if (!beyond.empty()) grow(beyond, false);
            }
            for (size_t i : spanned) planned[i] = std::max(planned[i], incurred[i]);
        }
        for (size_t i = 0; i < tracks.size(); i++) {
            if (planned[i] <= 0) continue;
            Track& t = tracks[i];
            if (affects == Affects::Base) {
                t.base += planned[i];
            } else {
                if (std::isinf(t.limit)) {
                    t.limit = t.base + planned[i];
                    t.infinitely_growable = true;
                } else {
                    t.limit += planned[i];
                }
            }
        }
    }

    // ---- Alignment and the items' layout ----

    double columns_total() const { return total(axes_[kColumns]); }
    double rows_total() const { return total(axes_[kRows]); }
    static double total(const Axis& a) {
        double sum = a.gap * std::max(0.0, static_cast<double>(a.tracks.size()) - 1);
        for (const Track& t : a.tracks) sum += t.base;
        return sum;
    }

    // justify-content and align-content place the tracks (section 10.5).
    void align_tracks() {
        for (int axis : {kColumns, kRows}) {
            Axis& a = axes_[axis];
            std::optional<double> size = axis == kColumns ? width_ : height_;
            double free = size ? *size - total(a) : 0;
            Alignment content = axis == kColumns ? s_.justify_content : s_.align_content;
            double start = 0, between = a.gap;
            size_t n = a.tracks.size();
            if (free > 0 && n) {
                switch (content) {
                case Alignment::End:
                case Alignment::FlexEnd:
                case Alignment::Right: start = free; break;
                case Alignment::Center: start = free / 2; break;
                case Alignment::SpaceBetween:
                    if (n > 1) between += free / (n - 1);
                    break;
                case Alignment::SpaceAround:
                    start = free / n / 2;
                    between += free / n;
                    break;
                case Alignment::SpaceEvenly:
                    start = free / (n + 1);
                    between += free / (n + 1);
                    break;
                default: break;
                }
            } else if (free < 0 && content == Alignment::Center) {
                start = free / 2;
            }
            double position = start;
            for (Track& t : a.tracks) {
                t.position = position;
                position += t.base + between;
            }
            a.gap = between;  // the gap as spread, for areas spanning it
        }
    }

    double area_size(const Item& item, int axis) const {
        const Axis& a = axes_[axis];
        if (item.span[axis] == 0) return 0;
        double sum = a.gap * (item.span[axis] - 1);
        for (int i = item.start[axis]; i < item.end[axis]; i++) sum += a.tracks[i].base;
        return sum;
    }

    // The item's width in its area: stretched where its justify-self is
    // normal or stretch and it has no width or auto margins, else
    // fit-content (section 6.2).
    double item_width(const Item& item, double area) {
        const auto& s = *item.style;
        double margins = margin(item, kLeft) + margin(item, kRight);
        double frame = item.box->border[kLeft] + item.box->padding[kLeft] + item.box->border[kRight] +
                       item.box->padding[kRight];
        if (auto w = resolve(s.width, area)) return s.box_sizing == css::BoxSizing::BorderBox ? *w : *w + frame;
        Alignment j = justify_self(item);
        bool auto_margin = std::holds_alternative<css::Auto>(s.margin[kLeft]) ||
                           std::holds_alternative<css::Auto>(s.margin[kRight]);
        double available = std::max(0.0, area - margins);
        double width;
        if ((j == Alignment::Normal || j == Alignment::Stretch) && !auto_margin) {
            width = available;
        } else {
            Intrinsic in = intrinsic_widths(*item.box);
            width = std::min(std::max(in.min, available), in.max);
        }
        if (auto max = resolve(s.max_width, area))
            width = std::min(width, s.box_sizing == css::BoxSizing::BorderBox ? *max : *max + frame);
        if (auto min = resolve(s.min_width, area))
            width = std::max(width, s.box_sizing == css::BoxSizing::BorderBox ? *min : *min + frame);
        return std::max(width, frame);
    }

    // Places an item in its area along one axis: auto margins take free
    // space first, else self-alignment does.
    static double align_in(double area, double size, double margin_start, double margin_end, bool auto_start,
                           bool auto_end, Alignment a, double baseline_offset) {
        double free = area - size - margin_start - margin_end;
        if ((auto_start || auto_end) && free > 0) {
            if (auto_start && auto_end) return free / 2 + margin_start;
            return auto_start ? free + margin_start : margin_start;
        }
        switch (a) {
        case Alignment::End:
        case Alignment::FlexEnd:
        case Alignment::Right: return margin_start + free;
        case Alignment::Center: return margin_start + free / 2;
        case Alignment::Baseline: return margin_start + baseline_offset;
        default: return margin_start;
        }
    }

    void lay_out_items() {
        double cx = c_.border[kLeft] + c_.padding[kLeft], cy = c_.border[kTop] + c_.padding[kTop];
        const auto& columns = axes_[kColumns].tracks;
        const auto& rows = axes_[kRows].tracks;
        std::optional<double> first_row_baseline;
        int first_row_baseline_column = 0;
        for (Item& item : items_) {
            const auto& s = *item.style;
            double area_w = area_size(item, kColumns), area_h = area_size(item, kRows);
            double x = item.span[kColumns] ? columns[item.start[kColumns]].position : 0;
            double y = item.span[kRows] ? rows[item.start[kRows]].position : 0;
            double width = item_width(item, area_w);
            Alignment a = align_self(item);
            bool auto_top = std::holds_alternative<css::Auto>(s.margin[kTop]);
            bool auto_bottom = std::holds_alternative<css::Auto>(s.margin[kBottom]);
            double mt = margin(item, kTop), mb = margin(item, kBottom);
            std::optional<double> height;
            double frame_v = item.box->border[kTop] + item.box->padding[kTop] + item.box->border[kBottom] +
                             item.box->padding[kBottom];
            if (std::holds_alternative<css::Auto>(s.height) && !auto_top && !auto_bottom &&
                (a == Alignment::Normal || a == Alignment::Stretch)) {
                double stretched = std::max(area_h - mt - mb, frame_v);
                if (auto max = resolve(s.max_height, area_h))
                    stretched = std::min(stretched, s.box_sizing == css::BoxSizing::BorderBox ? *max : *max + frame_v);
                height = stretched;
            }
            SizeOverride size{width, height};
            layout_block(*item.box, area_w, area_h, true, &size);

            Alignment j = justify_self(item);
            if (j == Alignment::Baseline) j = Alignment::Start;  // no baseline across horizontal text
            item.box->x = cx + x + align_in(area_w, item.box->width, margin(item, kLeft), margin(item, kRight),
                                            std::holds_alternative<css::Auto>(s.margin[kLeft]),
                                            std::holds_alternative<css::Auto>(s.margin[kRight]), j, 0);
            item.box->y = cy + y + align_in(area_h, item.box->height, mt, mb, auto_top, auto_bottom,
                                            item.baseline_aligned ? Alignment::Baseline
                                            : a == Alignment::Baseline ? Alignment::Start : a,
                                            item.shim);
            item.box->margin[kLeft] = margin(item, kLeft);
            item.box->margin[kRight] = margin(item, kRight);
            item.box->margin[kTop] = mt;
            item.box->margin[kBottom] = mb;

            // The grid's baseline is its first row's: from an item
            // aligned by baseline there, else the first in it with one
            // (section 10.6).
            if (item.span[kRows] && item.start[kRows] == 0) {
                if (auto b = first_baseline(*item.box)) {
                    double at = item.box->y + *b;
                    int column = item.start[kColumns];
                    bool better = !first_row_baseline || item.baseline_aligned || column < first_row_baseline_column;
                    if (better) {
                        first_row_baseline = at;
                        first_row_baseline_column = item.baseline_aligned ? -1 : column;
                    }
                }
            }
        }
        c_.own_baseline = first_row_baseline;
    }

    BlockBox& c_;
    const css::ComputedStyle& s_;
    std::optional<double> width_, height_;
    std::vector<Item> items_;
    Axis axes_[2];
};

}  // namespace

double layout_grid(BlockBox& container, double content_width, std::optional<double> content_height) {
    container.own_baseline.reset();
    return Grid(container, content_width, content_height).layout();
}

Intrinsic grid_intrinsic_widths(const BlockBox& container) {
    return Grid(const_cast<BlockBox&>(container), std::nullopt, std::nullopt).intrinsic();
}

}  // namespace layout::internal
