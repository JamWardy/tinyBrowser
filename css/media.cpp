#include "css/media.h"

#include <algorithm>
#include <optional>
#include <string>

namespace css {

namespace {

using T = Token::Type;
using V = std::vector<ComponentValue>;

std::u32string lowered(std::u32string s) {
    for (char32_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

// Kleene's three values (section 3.1).
enum class Tri { False, True, Unknown };
Tri tri_not(Tri a) { return a == Tri::Unknown ? a : a == Tri::True ? Tri::False : Tri::True; }

// A length in a media query, its em and rem of the initial font size,
// 16px (section 1.3), ex and ch half that, as elsewhere here.
std::optional<double> length(const ComponentValue& v, const MediaValues& m) {
    const Token* t = v.token();
    if (!t) return std::nullopt;
    if (t->is(T::Number) && t->number == 0) return 0.0;
    if (!t->is(T::Dimension)) return std::nullopt;
    std::u32string unit = lowered(t->value);
    double n = t->number;
    if (unit == U"px") return n;
    if (unit == U"em" || unit == U"rem") return n * 16;
    if (unit == U"ex" || unit == U"ch") return n * 8;
    if (unit == U"vw" || unit == U"svw" || unit == U"lvw" || unit == U"dvw") return n * m.width / 100;
    if (unit == U"vh" || unit == U"svh" || unit == U"lvh" || unit == U"dvh") return n * m.height / 100;
    if (unit == U"in") return n * 96;
    if (unit == U"pt") return n * 96 / 72;
    if (unit == U"pc") return n * 16;
    if (unit == U"cm") return n * 96 / 2.54;
    if (unit == U"mm") return n * 96 / 25.4;
    if (unit == U"q") return n * 96 / 101.6;
    return std::nullopt;
}

enum class Op { Lt, Le, Gt, Ge, Eq };

Op flipped(Op op) {
    switch (op) {
    case Op::Lt: return Op::Gt;
    case Op::Le: return Op::Ge;
    case Op::Gt: return Op::Lt;
    case Op::Ge: return Op::Le;
    case Op::Eq: return Op::Eq;
    }
    return op;
}

bool compare(double a, Op op, double b) {
    switch (op) {
    case Op::Lt: return a < b;
    case Op::Le: return a <= b;
    case Op::Gt: return a > b;
    case Op::Ge: return a >= b;
    case Op::Eq: return a == b;
    }
    return false;
}

// A media feature (section 2.4): its name, and what it's compared with;
// no comparisons is the boolean context.
struct Feature {
    std::u32string name;
    std::vector<std::pair<Op, ComponentValue>> comparisons;  // feature op value
};

}  // namespace

// A condition: a feature, not, and, or, or something unknown (a
// <general-enclosed>, or a feature tinybrowser doesn't know).
struct MediaCondition {
    enum class Kind { Feature, Not, And, Or, Unknown };
    Kind kind = Kind::Unknown;
    Feature feature;
    std::vector<MediaCondition> children;
};

struct MediaQuery {
    bool negated = false;
    // The media type: all and screen match, print and the deprecated
    // ones don't, and nor does one tinybrowser doesn't know.
    bool type_matches = true;
    std::optional<MediaCondition> condition;
};

struct MediaQueryList {
    std::vector<MediaQuery> queries;
};

namespace {

class Parser {
public:
    explicit Parser(const V& values) {
        for (const auto& v : values)
            if (!v.is_whitespace()) items_.push_back(&v);
    }

    std::optional<MediaQuery> query() {
        MediaQuery q;
        if (const Token* t = ident()) {
            std::u32string word = lowered(t->value);
            if (word == U"not" || word == U"only" || !is_keyword(word)) {
                // [not | only]? <media-type> [and <condition-without-or>]?
                bool has_prefix = word == U"not" || word == U"only";
                if (has_prefix) {
                    q.negated = word == U"not";
                    i_++;
                }
                const Token* type = ident();
                if (!type) {
                    // "not (condition)": a condition after all.
                    if (has_prefix && word == U"not") {
                        i_ = 0;
                        return condition_query();
                    }
                    return std::nullopt;
                }
                std::u32string name = lowered(type->value);
                if (is_keyword(name)) return std::nullopt;
                i_++;
                q.type_matches = name == U"all" || name == U"screen";
                if (done()) return q;
                const Token* a = ident();
                if (!a || lowered(a->value) != U"and") return std::nullopt;
                i_++;
                auto c = condition(false);
                if (!c || !done()) return std::nullopt;
                q.condition = std::move(*c);
                return q;
            }
        }
        return condition_query();
    }

private:
    static bool is_keyword(const std::u32string& w) {
        return w == U"only" || w == U"not" || w == U"and" || w == U"or" || w == U"layer";
    }
    bool done() const { return i_ >= items_.size(); }
    const Token* ident() const {
        if (done() || !items_[i_]->is(T::Ident)) return nullptr;
        return items_[i_]->token();
    }

    std::optional<MediaQuery> condition_query() {
        auto c = condition(true);
        if (!c || !done()) return std::nullopt;
        MediaQuery q;
        q.condition = std::move(*c);
        return q;
    }

    // not <in-parens> | <in-parens> [and <in-parens>]* | [or ...]*, and
    // and or never mixed at one level.
    std::optional<MediaCondition> condition(bool allow_or) {
        if (const Token* t = ident(); t && lowered(t->value) == U"not") {
            i_++;
            auto inner = in_parens();
            if (!inner) return std::nullopt;
            MediaCondition c{MediaCondition::Kind::Not, {}, {std::move(*inner)}};
            return c;
        }
        auto first = in_parens();
        if (!first) return std::nullopt;
        std::vector<MediaCondition> parts{std::move(*first)};
        std::optional<std::u32string> joiner;
        while (const Token* t = ident()) {
            std::u32string w = lowered(t->value);
            if ((w != U"and" && w != U"or") || (joiner && *joiner != w) || (w == U"or" && !allow_or)) break;
            joiner = w;
            i_++;
            auto next = in_parens();
            if (!next) return std::nullopt;
            parts.push_back(std::move(*next));
        }
        if (parts.size() == 1) return std::move(parts[0]);
        return MediaCondition{*joiner == U"and" ? MediaCondition::Kind::And : MediaCondition::Kind::Or, {},
                              std::move(parts)};
    }

    // ( <condition> ) | ( <feature> ) | <general-enclosed>.
    std::optional<MediaCondition> in_parens() {
        if (done()) return std::nullopt;
        const ComponentValue& v = *items_[i_++];
        if (v.function()) return MediaCondition{};  // general-enclosed: unknown
        const SimpleBlock* b = v.block();
        if (!b || b->open != T::LeftParen) return std::nullopt;
        Parser inner(b->value);
        if (auto c = inner.condition(true); c && inner.done()) return c;
        Parser feature(b->value);
        if (auto f = feature.feature(); f && feature.done()) return MediaCondition{MediaCondition::Kind::Feature, *f, {}};
        return MediaCondition{};  // general-enclosed
    }

    std::optional<Op> op() {
        if (done() || !items_[i_]->token() || !items_[i_]->token()->is(T::Delim)) return std::nullopt;
        char32_t c = items_[i_]->token()->value[0];
        if (c != '<' && c != '>' && c != '=') return std::nullopt;
        i_++;
        // "<=" and ">=" are two tokens, with no space between.
        if (c != '=' && !done() && items_[i_]->token() && items_[i_]->token()->is_delim('=') &&
            items_[i_] == items_[i_ - 1] + 1) {
            i_++;
            return c == '<' ? Op::Le : Op::Ge;
        }
        return c == '<' ? Op::Lt : c == '>' ? Op::Gt : Op::Eq;
    }

    // name | name: value | name op value | value op name | value op name op value.
    std::optional<Feature> feature() {
        if (const Token* t = ident()) {
            Feature f{lowered(t->value), {}};
            i_++;
            if (done()) return f;
            if (items_[i_]->is(T::Colon)) {
                i_++;
                if (done()) return std::nullopt;
                const ComponentValue& value = *items_[i_++];
                // min- and max- are >= and <= (section 2.4.4).
                if (f.name.starts_with(U"min-")) f.comparisons.push_back({Op::Ge, value}), f.name = f.name.substr(4);
                else if (f.name.starts_with(U"max-")) f.comparisons.push_back({Op::Le, value}), f.name = f.name.substr(4);
                else f.comparisons.push_back({Op::Eq, value});
                return f;
            }
            auto o = op();
            if (!o || done()) return std::nullopt;
            f.comparisons.push_back({*o, *items_[i_++]});
            return f;
        }
        if (done()) return std::nullopt;
        const ComponentValue& first = *items_[i_++];
        auto o1 = op();
        const Token* name = o1 ? ident() : nullptr;
        if (!name) return std::nullopt;
        i_++;
        Feature f{lowered(name->value), {{flipped(*o1), first}}};
        if (done()) return f;
        auto o2 = op();
        if (!o2 || done()) return std::nullopt;
        f.comparisons.push_back({*o2, *items_[i_++]});
        return f;
    }

    std::vector<const ComponentValue*> items_;
    size_t i_ = 0;
};

Tri evaluate(const Feature& f, const MediaValues& m) {
    if (f.name == U"width") {
        if (f.comparisons.empty()) return m.width != 0 ? Tri::True : Tri::False;
        for (const auto& [op, value] : f.comparisons) {
            auto l = length(value, m);
            if (!l) return Tri::Unknown;
            if (!compare(m.width, op, *l)) return Tri::False;
        }
        return Tri::True;
    }
    if (f.name == U"prefers-reduced-motion") {
        // no-preference is false in the boolean context.
        if (f.comparisons.empty()) return m.reduced_motion ? Tri::True : Tri::False;
        if (f.comparisons.size() != 1 || f.comparisons[0].first != Op::Eq) return Tri::Unknown;
        const Token* t = f.comparisons[0].second.token();
        std::u32string v = t && t->is(T::Ident) ? lowered(t->value) : U"";
        if (v == U"reduce") return m.reduced_motion ? Tri::True : Tri::False;
        if (v == U"no-preference") return m.reduced_motion ? Tri::False : Tri::True;
        return Tri::Unknown;
    }
    return Tri::Unknown;
}

Tri evaluate(const MediaCondition& c, const MediaValues& m) {
    using K = MediaCondition::Kind;
    switch (c.kind) {
    case K::Feature: return evaluate(c.feature, m);
    case K::Not: return tri_not(evaluate(c.children[0], m));
    case K::And: {
        Tri r = Tri::True;
        for (const auto& child : c.children) {
            Tri v = evaluate(child, m);
            if (v == Tri::False) return Tri::False;
            if (v == Tri::Unknown) r = Tri::Unknown;
        }
        return r;
    }
    case K::Or: {
        Tri r = Tri::False;
        for (const auto& child : c.children) {
            Tri v = evaluate(child, m);
            if (v == Tri::True) return Tri::True;
            if (v == Tri::Unknown) r = Tri::Unknown;
        }
        return r;
    }
    case K::Unknown: return Tri::Unknown;
    }
    return Tri::Unknown;
}

}  // namespace

std::shared_ptr<const MediaQueryList> parse_media_query_list(const V& prelude) {
    auto list = std::make_shared<MediaQueryList>();
    std::vector<V> parts(1);
    for (const auto& v : prelude) {
        if (v.is(T::Comma)) parts.emplace_back();
        else parts.back().push_back(v);
    }
    bool empty = std::all_of(prelude.begin(), prelude.end(), [](const auto& v) { return v.is_whitespace(); });
    if (empty) return list;
    for (const V& part : parts) {
        auto q = Parser(part).query();
        // Not all, as one that doesn't parse is.
        if (!q) q = MediaQuery{true, true, std::nullopt};
        list->queries.push_back(std::move(*q));
    }
    return list;
}

bool matches(const MediaQueryList& list, const MediaValues& m) {
    // An empty list is true; otherwise any query true, an unknown one
    // being false (section 3.1).
    if (list.queries.empty()) return true;
    for (const MediaQuery& q : list.queries) {
        bool v = q.type_matches;
        if (v && q.condition) v = evaluate(*q.condition, m) == Tri::True;
        if (q.negated) {
            // A query whose condition is unknown is "not all" whatever its
            // prefix.
            if (q.condition && evaluate(*q.condition, m) == Tri::Unknown) continue;
            v = !v;
        }
        if (v) return true;
    }
    return false;
}

}  // namespace css
