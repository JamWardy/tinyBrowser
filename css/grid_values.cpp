// The grid properties' grammars: CSS Grid Layout 1 sections 7.2 (track
// lists and repeat()), 7.3 (areas), 7.7 (grid-auto-flow) and 8.3
// (grid lines).

#include "css/grid_values.h"

#include <algorithm>
#include <set>

namespace css {

namespace {

using T = Token::Type;
using V = std::vector<ComponentValue>;

char32_t lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }
std::u32string lowered(std::u32string_view s) {
    std::u32string out(s);
    for (char32_t& c : out) c = lower(c);
    return out;
}

// The values with whitespace dropped.
std::vector<const ComponentValue*> significant(const V& values) {
    std::vector<const ComponentValue*> out;
    for (const auto& v : values)
        if (!v.is_whitespace()) out.push_back(&v);
    return out;
}

bool is_keyword(const ComponentValue& v, std::u32string_view k) { return v.token() && v.token()->is_ident(k); }

// A line name: any ident but span and auto, which mean something else.
bool is_custom_ident(const ComponentValue& v) {
    return v.is(T::Ident) && !is_keyword(v, U"span") && !is_keyword(v, U"auto");
}

// A track breadth, or nullopt. Flexible ones (fr) only where allowed.
std::optional<TrackBreadth> breadth(const ComponentValue& v, const LengthResolver& resolve, bool allow_fr) {
    if (v.function()) {
        auto lp = resolve(v);
        if (!lp) return std::nullopt;
        return std::visit([](auto x) -> TrackBreadth { return x; }, *lp);
    }
    const Token* t = v.token();
    if (!t) return std::nullopt;
    if (t->is_ident(U"auto")) return Auto{};
    if (t->is_ident(U"min-content")) return MinContent{};
    if (t->is_ident(U"max-content")) return MaxContent{};
    if (t->is(T::Dimension) && lowered(t->value) == U"fr") {
        if (!allow_fr || t->number < 0) return std::nullopt;
        return Fr{t->number};
    }
    if (t->number < 0) return std::nullopt;
    if (auto lp = resolve(v)) return std::visit([](auto x) -> TrackBreadth { return x; }, *lp);
    return std::nullopt;
}

bool is_fixed(const TrackBreadth& b) {
    return std::holds_alternative<Px>(b) || std::holds_alternative<Percent>(b) || std::holds_alternative<Calc>(b);
}

// <track-size>: a breadth, minmax(), or fit-content().
std::optional<TrackSize> track_size(const ComponentValue& v, const LengthResolver& resolve) {
    if (const Function* f = v.function()) {
        std::u32string name = lowered(f->name);
        if (name == U"minmax") {
            std::vector<V> args(1);
            for (const auto& a : f->value) {
                if (a.is(T::Comma)) args.emplace_back();
                else args.back().push_back(a);
            }
            if (args.size() != 2) return std::nullopt;
            auto a = significant(args[0]), b = significant(args[1]);
            if (a.size() != 1 || b.size() != 1) return std::nullopt;
            auto min = breadth(*a[0], resolve, false);
            auto max = breadth(*b[0], resolve, true);
            if (!min || !max) return std::nullopt;
            return TrackSize{*min, *max, std::nullopt};
        }
        if (name == U"fit-content") {
            auto args = significant(f->value);
            if (args.size() != 1) return std::nullopt;
            auto limit = resolve(*args[0]);
            if (!limit) return std::nullopt;
            return TrackSize{Auto{}, MaxContent{}, *limit};
        }
        if (name != U"calc" && name != U"min" && name != U"max" && name != U"clamp") return std::nullopt;
    }
    auto b = breadth(v, resolve, true);
    if (!b) return std::nullopt;
    // A flexible size is an auto minimum with an fr maximum.
    if (std::holds_alternative<Fr>(*b)) return TrackSize{Auto{}, *b, std::nullopt};
    return TrackSize{*b, *b, std::nullopt};
}

// <fixed-size>: a size with at least one fixed end, as auto-repeat
// needs, so the repetitions can be counted.
bool is_fixed_size(const TrackSize& t) {
    if (t.fit_content) return false;
    if (is_fixed(t.min)) return true;
    return is_fixed(t.max) && !std::holds_alternative<Fr>(t.min);
}

std::optional<LineNames> line_names(const ComponentValue& v) {
    const SimpleBlock* b = v.block();
    if (!b || b->open != T::LeftSquare) return std::nullopt;
    LineNames names;
    for (const ComponentValue* n : significant(b->value)) {
        if (!is_custom_ident(*n)) return std::nullopt;
        names.push_back(n->token()->value);
    }
    return names;
}

// Tracks and the names between them, appended to a track list as it's
// built: names go on the current last line.
struct Builder {
    std::vector<TrackSize> tracks;
    std::vector<LineNames> names{{}};
    void add_names(const LineNames& n) { names.back().insert(names.back().end(), n.begin(), n.end()); }
    void add_track(const TrackSize& t) {
        tracks.push_back(t);
        names.emplace_back();
    }
};

// The second argument of repeat(): names and sizes.
bool repeat_body(const std::vector<const ComponentValue*>& items, const LengthResolver& resolve, Builder& out,
                 bool fixed_only) {
    bool any_track = false;
    for (const ComponentValue* item : items) {
        if (auto names = line_names(*item)) {
            out.add_names(*names);
            continue;
        }
        auto size = track_size(*item, resolve);
        if (!size || (fixed_only && !is_fixed_size(*size))) return false;
        out.add_track(*size);
        any_track = true;
    }
    return any_track;
}

}  // namespace

std::vector<V> split_at_slashes(const V& values) {
    std::vector<V> parts(1);
    for (const auto& v : values) {
        if (v.token() && v.token()->is_delim('/')) parts.emplace_back();
        else parts.back().push_back(v);
    }
    return parts;
}

std::optional<TrackList> parse_track_list(const V& values, const LengthResolver& resolve) {
    auto items = significant(values);
    if (items.size() == 1 && is_keyword(*items[0], U"none")) return TrackList{};
    TrackList list;
    Builder b;
    bool any_track = false, has_intrinsic_or_flex = false;
    for (const ComponentValue* item : items) {
        if (auto names = line_names(*item)) {
            b.add_names(*names);
            continue;
        }
        if (const Function* f = item->function(); f && lowered(f->name) == U"repeat") {
            std::vector<V> args(1);
            for (const auto& a : f->value) {
                if (a.is(T::Comma) && args.size() == 1) args.emplace_back();
                else args.back().push_back(a);
            }
            if (args.size() != 2) return std::nullopt;
            auto count = significant(args[0]);
            if (count.size() != 1) return std::nullopt;
            auto body = significant(args[1]);
            if (is_keyword(*count[0], U"auto-fill") || is_keyword(*count[0], U"auto-fit")) {
                if (list.auto_repeat) return std::nullopt;  // only one
                Builder repeat;
                if (!repeat_body(body, resolve, repeat, true)) return std::nullopt;
                // The line before and the line after the repeat stay
                // apart, to be joined to its edges at layout.
                list.auto_repeat = AutoRepeat{is_keyword(*count[0], U"auto-fit"), b.tracks.size(), repeat.tracks,
                                              repeat.names};
                b.names.emplace_back();
                any_track = true;
                continue;
            }
            const Token* n = count[0]->token();
            if (!n || !n->is(T::Number) || !n->integer || n->number < 1) return std::nullopt;
            Builder once;
            if (!repeat_body(body, resolve, once, false)) return std::nullopt;
            // Repeats past a sane number would only make a huge grid.
            int times = static_cast<int>(std::min(n->number, 10000.0));
            for (int k = 0; k < times; k++) {
                b.add_names(once.names[0]);
                for (size_t i = 0; i < once.tracks.size(); i++) {
                    b.add_track(once.tracks[i]);
                    b.add_names(once.names[i + 1]);
                }
            }
            for (const auto& t : once.tracks) has_intrinsic_or_flex |= !is_fixed_size(t);
            any_track = true;
            continue;
        }
        auto size = track_size(*item, resolve);
        if (!size) return std::nullopt;
        has_intrinsic_or_flex |= !is_fixed_size(*size);
        b.add_track(*size);
        any_track = true;
    }
    if (!any_track) return std::nullopt;
    // Beside an auto-repeat, every track must be a fixed size.
    if (list.auto_repeat && has_intrinsic_or_flex) return std::nullopt;
    list.tracks = std::move(b.tracks);
    list.names = std::move(b.names);
    return list;
}

std::optional<std::vector<TrackSize>> parse_track_sizes(const V& values, const LengthResolver& resolve) {
    std::vector<TrackSize> out;
    for (const ComponentValue* item : significant(values)) {
        auto size = track_size(*item, resolve);
        if (!size) return std::nullopt;
        out.push_back(*size);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

std::optional<GridAreas> parse_grid_areas(const V& values) {
    auto items = significant(values);
    if (items.size() == 1 && is_keyword(*items[0], U"none")) return GridAreas{};
    // Each string is a row of cells, tokenised as section 7.3 says:
    // names, runs of dots (an empty cell), and whitespace between.
    std::vector<std::vector<std::u32string>> rows;
    for (const ComponentValue* item : items) {
        if (!item->is(T::String)) return std::nullopt;
        const std::u32string& text = item->token()->value;
        std::vector<std::u32string> cells;
        size_t i = 0;
        auto is_name_char = [](char32_t c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                   c == '_' || c >= 0x80;
        };
        while (i < text.size()) {
            char32_t c = text[i];
            if (c == ' ' || c == '\t' || c == '\n') {
                i++;
            } else if (c == '.') {
                while (i < text.size() && text[i] == '.') i++;
                cells.emplace_back();
            } else if (is_name_char(c)) {
                size_t start = i;
                while (i < text.size() && is_name_char(text[i])) i++;
                cells.push_back(text.substr(start, i - start));
            } else {
                return std::nullopt;  // a trash token
            }
        }
        if (cells.empty()) return std::nullopt;
        rows.push_back(std::move(cells));
    }
    if (rows.empty()) return std::nullopt;
    GridAreas out;
    out.rows = static_cast<int>(rows.size());
    out.columns = static_cast<int>(rows[0].size());
    std::map<std::u32string, int> counts;
    for (int r = 0; r < out.rows; r++) {
        if (static_cast<int>(rows[r].size()) != out.columns) return std::nullopt;
        for (int c = 0; c < out.columns; c++) {
            const std::u32string& name = rows[r][c];
            if (name.empty()) continue;
            counts[name]++;
            auto [it, fresh] = out.areas.try_emplace(name, GridArea{r, r + 1, c, c + 1});
            if (!fresh) {
                GridArea& a = it->second;
                a.row_start = std::min(a.row_start, r);
                a.row_end = std::max(a.row_end, r + 1);
                a.column_start = std::min(a.column_start, c);
                a.column_end = std::max(a.column_end, c + 1);
            }
        }
    }
    // Each name must fill exactly a rectangle.
    for (const auto& [name, a] : out.areas) {
        if (counts[name] != (a.row_end - a.row_start) * (a.column_end - a.column_start)) return std::nullopt;
        for (int r = a.row_start; r < a.row_end; r++)
            for (int c = a.column_start; c < a.column_end; c++)
                if (rows[r][c] != name) return std::nullopt;
    }
    return out;
}

std::optional<GridLine> parse_grid_line(const V& values) {
    auto items = significant(values);
    if (items.size() == 1 && is_keyword(*items[0], U"auto")) return GridLineAuto{};
    bool span = false;
    std::optional<int> number;
    std::u32string name;
    for (const ComponentValue* item : items) {
        const Token* t = item->token();
        if (!t) return std::nullopt;
        if (t->is_ident(U"span")) {
            if (span) return std::nullopt;
            span = true;
        } else if (t->is(T::Number)) {
            if (number || !t->integer || t->number == 0) return std::nullopt;
            number = static_cast<int>(std::clamp(t->number, -10000.0, 10000.0));
        } else if (is_custom_ident(*item)) {
            if (!name.empty()) return std::nullopt;
            name = t->value;
        } else {
            return std::nullopt;
        }
    }
    if (span) {
        // "span" must come first or last, never between the others.
        if (!is_keyword(*items.front(), U"span") && !is_keyword(*items.back(), U"span")) return std::nullopt;
        if (number && *number < 0) return std::nullopt;
        if (!number && name.empty()) return std::nullopt;
        return GridSpan{number.value_or(1), name};
    }
    if (number) return GridLineAt{*number, name, false};
    if (!name.empty()) return GridLineAt{1, name, true};
    return std::nullopt;
}

std::optional<std::pair<bool, bool>> parse_auto_flow(const V& values) {
    std::optional<bool> column;
    bool dense = false;
    for (const ComponentValue* item : significant(values)) {
        if (is_keyword(*item, U"row") && !column) column = false;
        else if (is_keyword(*item, U"column") && !column) column = true;
        else if (is_keyword(*item, U"dense") && !dense) dense = true;
        else return std::nullopt;
    }
    if (!column && !dense) return std::nullopt;
    return std::make_pair(column.value_or(false), dense);
}

}  // namespace css
