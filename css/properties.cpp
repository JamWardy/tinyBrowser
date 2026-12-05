// The properties tinybrowser knows: each longhand's grammar, initial
// value, inheritance and computing, from the spec that defines it; and
// the shorthands, expanded into longhands as they're parsed.

#include "css/properties.h"

#include "css/grid_values.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <limits>
#include <unordered_map>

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

// Reads component values, skipping whitespace between them.
class Cursor {
public:
    explicit Cursor(const V& values) : v_(values) {}
    const ComponentValue* peek() {
        while (i_ < v_.size() && v_[i_].is_whitespace()) i_++;
        return i_ < v_.size() ? &v_[i_] : nullptr;
    }
    const ComponentValue* next() {
        const ComponentValue* p = peek();
        if (p) i_++;
        return p;
    }
    bool at_end() { return !peek(); }
    size_t save() const { return i_; }
    void restore(size_t i) { i_ = i; }
    // What's left, which a whole-value grammar takes.
    V rest() {
        V out(v_.begin() + std::min(i_, v_.size()), v_.end());
        i_ = v_.size();
        return out;
    }

private:
    const V& v_;
    size_t i_ = 0;
};

std::optional<Length> length_from(const Token& t) {
    if (t.is(T::Number) && t.number == 0) return Length{0, Unit::Px};
    if (!t.is(T::Dimension)) return std::nullopt;
    std::u32string unit = lowered(t.value);
    double n = t.number;
    if (unit == U"px") return Length{n, Unit::Px};
    if (unit == U"em") return Length{n, Unit::Em};
    if (unit == U"rem") return Length{n, Unit::Rem};
    if (unit == U"ex") return Length{n, Unit::Ex};
    if (unit == U"ch") return Length{n, Unit::Ch};
    if (unit == U"vw") return Length{n, Unit::Vw};
    if (unit == U"vh") return Length{n, Unit::Vh};
    // The small, large and dynamic viewport units are all one here: the
    // window has no toolbars that come and go (CSS Values 4 section
    // 6.1.2).
    if (unit == U"svw" || unit == U"lvw" || unit == U"dvw") return Length{n, Unit::Vw};
    if (unit == U"svh" || unit == U"lvh" || unit == U"dvh") return Length{n, Unit::Vh};
    // Absolute units, at CSS's 96 pixels to the inch.
    if (unit == U"in") return Length{n * 96, Unit::Px};
    if (unit == U"pt") return Length{n * 96 / 72, Unit::Px};
    if (unit == U"pc") return Length{n * 16, Unit::Px};
    if (unit == U"cm") return Length{n * 96 / 2.54, Unit::Px};
    if (unit == U"mm") return Length{n * 96 / 25.4, Unit::Px};
    if (unit == U"q") return Length{n * 96 / 101.6, Unit::Px};
    return std::nullopt;
}

// ---- Math functions (CSS Values 4 section 10) ------------------------

// What a percentage in one stands for: the length it resolves against, a
// number (as opacity's does), or nothing, where it isn't allowed.
enum class PercentAs { Length, Number, None };

// A calculation's type (section 10.9), for the types tinybrowser has: the
// power of length in it, 0 for a number and 1 for a length.
struct MathType {
    int length = 0;
    bool percent = false;
};

bool is_math_function(const ComponentValue& v) {
    const Function* f = v.function();
    if (!f) return false;
    std::u32string name = lowered(f->name);
    return name == U"calc" || name == U"min" || name == U"max" || name == U"clamp";
}

class MathParser {
public:
    explicit MathParser(PercentAs percent_as) : percent_as_(percent_as) {}

    std::optional<std::pair<MathNode, MathType>> function(const Function& f, int depth = 0) {
        // Section 10.8's limit on nesting.
        if (depth > 32) return std::nullopt;
        std::u32string name = lowered(f.name);
        std::vector<V> args(1);
        for (const auto& v : f.value) {
            if (v.is(T::Comma)) args.emplace_back();
            else args.back().push_back(v);
        }
        if (args.size() > 32) return std::nullopt;
        if (name == U"calc") {
            if (args.size() != 1) return std::nullopt;
            return sum(args[0], depth);
        }
        if (name == U"min" || name == U"max") {
            MathNode n{name == U"min" ? MathNode::Op::Min : MathNode::Op::Max};
            MathType type;
            for (size_t i = 0; i < args.size(); i++) {
                auto r = sum(args[i], depth);
                if (!r || (i && r->second.length != type.length)) return std::nullopt;
                type.length = r->second.length;
                type.percent |= r->second.percent;
                n.args.push_back(std::move(r->first));
            }
            return std::pair{n, type};
        }
        // clamp(MIN, VAL, MAX) is max(MIN, min(VAL, MAX)), either bound
        // perhaps none (section 10.2).
        if (args.size() != 3) return std::nullopt;
        std::optional<std::pair<MathNode, MathType>> parts[3];
        for (int i = 0; i < 3; i++) {
            Cursor c(args[i]);
            if (i != 1 && c.peek() && c.peek()->token() && c.peek()->token()->is_ident(U"none")) {
                c.next();
                if (!c.at_end()) return std::nullopt;
                continue;
            }
            parts[i] = sum(args[i], depth);
            if (!parts[i]) return std::nullopt;
        }
        if (!parts[1]) return std::nullopt;
        MathType type = parts[1]->second;
        for (int i : {0, 2})
            if (parts[i]) {
                if (parts[i]->second.length != type.length) return std::nullopt;
                type.percent |= parts[i]->second.percent;
            }
        MathNode n = std::move(parts[1]->first);
        if (parts[2]) n = MathNode{MathNode::Op::Min, 0, Unit::Px, {std::move(n), std::move(parts[2]->first)}};
        if (parts[0]) n = MathNode{MathNode::Op::Max, 0, Unit::Px, {std::move(parts[0]->first), std::move(n)}};
        return std::pair{n, type};
    }

private:
    struct Item {
        const ComponentValue* v;
        bool space_before, space_after;
    };

    std::optional<std::pair<MathNode, MathType>> sum(const V& values, int depth) {
        std::vector<Item> items;
        bool space = false;
        for (const auto& v : values) {
            if (v.is_whitespace()) {
                space = true;
                if (!items.empty()) items.back().space_after = true;
                continue;
            }
            items.push_back({&v, space, false});
            space = false;
        }
        if (items.empty()) return std::nullopt;
        size_t i = 0;
        auto first = product(items, i, depth);
        if (!first) return std::nullopt;
        std::vector<MathNode> terms{std::move(first->first)};
        MathType type = first->second;
        while (i < items.size()) {
            const Token* t = items[i].v->token();
            // + and - need whitespace on both sides (section 10.8).
            bool plus = t && t->is_delim('+'), minus = t && t->is_delim('-');
            if (!(plus || minus) || !items[i].space_before || !items[i].space_after) return std::nullopt;
            i++;
            auto next = product(items, i, depth);
            if (!next || next->second.length != type.length) return std::nullopt;
            type.percent |= next->second.percent;
            if (minus) next->first = MathNode{MathNode::Op::Product, 0, Unit::Px, {std::move(next->first), MathNode{MathNode::Op::Number, -1}}};
            terms.push_back(std::move(next->first));
        }
        if (terms.size() == 1) return std::pair{std::move(terms[0]), type};
        return std::pair{MathNode{MathNode::Op::Sum, 0, Unit::Px, std::move(terms)}, type};
    }

    std::optional<std::pair<MathNode, MathType>> product(const std::vector<Item>& items, size_t& i, int depth) {
        if (i >= items.size()) return std::nullopt;
        auto first = value(*items[i++].v, depth);
        if (!first) return std::nullopt;
        std::vector<MathNode> factors{std::move(first->first)};
        MathType type = first->second;
        while (i < items.size()) {
            const Token* t = items[i].v->token();
            bool times = t && t->is_delim('*'), divide = t && t->is_delim('/');
            if (!times && !divide) break;
            i++;
            if (i >= items.size()) return std::nullopt;
            auto next = value(*items[i++].v, depth);
            if (!next) return std::nullopt;
            type.length += divide ? -next->second.length : next->second.length;
            type.percent |= next->second.percent;
            if (divide) next->first = MathNode{MathNode::Op::Invert, 0, Unit::Px, {std::move(next->first)}};
            factors.push_back(std::move(next->first));
        }
        if (factors.size() == 1) return std::pair{std::move(factors[0]), type};
        return std::pair{MathNode{MathNode::Op::Product, 0, Unit::Px, std::move(factors)}, type};
    }

    std::optional<std::pair<MathNode, MathType>> value(const ComponentValue& v, int depth) {
        if (const Function* f = v.function()) {
            if (!is_math_function(v)) return std::nullopt;
            return function(*f, depth + 1);
        }
        if (const SimpleBlock* b = v.block()) {
            if (b->open != T::LeftParen || depth + 1 > 32) return std::nullopt;
            return sum(b->value, depth + 1);
        }
        const Token* t = v.token();
        if (!t) return std::nullopt;
        if (t->is(T::Number)) return std::pair{MathNode{MathNode::Op::Number, t->number}, MathType{}};
        if (t->is(T::Percentage)) {
            if (percent_as_ == PercentAs::None) return std::nullopt;
            if (percent_as_ == PercentAs::Number)
                return std::pair{MathNode{MathNode::Op::Number, t->number / 100}, MathType{}};
            return std::pair{MathNode{MathNode::Op::Percentage, t->number}, MathType{1, true}};
        }
        if (t->is(T::Dimension)) {
            auto length = length_from(*t);
            if (!length) return std::nullopt;
            return std::pair{MathNode{MathNode::Op::Length, length->value, length->unit}, MathType{1, false}};
        }
        if (t->is(T::Ident)) {
            std::u32string k = lowered(t->value);
            double inf = std::numeric_limits<double>::infinity();
            double n = k == U"e" ? M_E : k == U"pi" ? M_PI : k == U"infinity" ? inf : k == U"-infinity" ? -inf
                     : k == U"nan" ? std::numeric_limits<double>::quiet_NaN() : 0;
            if (n == 0) return std::nullopt;
            return std::pair{MathNode{MathNode::Op::Number, n}, MathType{}};
        }
        return std::nullopt;
    }

    PercentAs percent_as_;
};

// Evaluates a calculation, its lengths and percentages given by the
// functions.
template <typename Leaf>
double evaluate(const MathNode& n, const Leaf& leaf) {
    using Op = MathNode::Op;
    switch (n.op) {
    case Op::Number: return n.value;
    case Op::Length:
    case Op::Percentage: return leaf(n);
    case Op::Sum: {
        double v = 0;
        for (const auto& a : n.args) v += evaluate(a, leaf);
        return v;
    }
    case Op::Product: {
        double v = 1;
        for (const auto& a : n.args) v *= evaluate(a, leaf);
        return v;
    }
    case Op::Invert: return 1 / evaluate(n.args[0], leaf);
    case Op::Min:
    case Op::Max: {
        double v = evaluate(n.args[0], leaf);
        for (size_t i = 1; i < n.args.size(); i++) {
            double a = evaluate(n.args[i], leaf);
            v = n.op == Op::Min ? std::min(v, a) : std::max(v, a);
        }
        return v;
    }
    }
    return 0;
}

bool has_lengths(const MathNode& n) {
    if (n.op == MathNode::Op::Length || n.op == MathNode::Op::Percentage) return true;
    return std::any_of(n.args.begin(), n.args.end(), has_lengths);
}

// A top-level result, as section 10.12 censors it: NaN is 0, and
// infinities the largest length Blink keeps (a LayoutUnit's).
double censor(double v, bool non_negative) {
    constexpr double kLargest = 33554431;
    if (std::isnan(v)) v = 0;
    v = std::clamp(v, -kLargest, kLargest);
    return non_negative ? std::max(0.0, v) : v;
}

std::optional<Specified> length_percentage(Cursor& c, bool negative = false, bool percent = true) {
    const ComponentValue* v = c.peek();
    if (v && is_math_function(*v)) {
        auto r = MathParser(percent ? PercentAs::Length : PercentAs::None).function(*v->function());
        if (!r || r->second.length != 1) return std::nullopt;
        c.next();
        return Math{std::make_shared<MathNode>(std::move(r->first)), r->second.percent, !negative};
    }
    if (!v || !v->token()) return std::nullopt;
    const Token& t = *v->token();
    if (!negative && t.number < 0) return std::nullopt;
    if (t.is(T::Percentage)) {
        if (!percent) return std::nullopt;
        c.next();
        return Percentage{t.number};
    }
    if (auto length = length_from(t)) {
        c.next();
        return *length;
    }
    return std::nullopt;
}

// A number, or a math function giving one. One with lengths in it
// (calc(1em / 1px)) isn't taken, as its value needs the element.
std::optional<double> number(Cursor& c, bool negative = false, PercentAs percent = PercentAs::None) {
    const ComponentValue* v = c.peek();
    if (v && is_math_function(*v)) {
        auto r = MathParser(percent).function(*v->function());
        if (!r || r->second.length != 0 || has_lengths(r->first)) return std::nullopt;
        c.next();
        return censor(evaluate(r->first, [](const MathNode&) { return 0.0; }), !negative);
    }
    if (!v || !v->is(T::Number)) return std::nullopt;
    if (!negative && v->token()->number < 0) return std::nullopt;
    c.next();
    return v->token()->number;
}

// An integer, or a math function giving a number, rounded (section 10.9).
std::optional<double> integer(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (v && is_math_function(*v)) {
        auto n = number(c, true);
        if (n) return std::round(*n);
        return std::nullopt;
    }
    if (!v || !v->is(T::Number) || !v->token()->integer) return std::nullopt;
    c.next();
    return v->token()->number;
}

// ---- Colours (CSS Color 4) -------------------------------------------

struct NamedColour {
    std::u32string_view name;
    uint32_t rgb;
};
constexpr NamedColour kNamedColours[] = {
#include "css/named_colours.inc"
};

// The system colours the default style sheet uses, with light-theme
// values tinybrowser chooses, close to Chrome's.
constexpr NamedColour kSystemColours[] = {
    {U"canvas", 0xFFFFFF},      {U"canvastext", 0x000000}, {U"linktext", 0x0000EE},
    {U"visitedtext", 0x551A8B}, {U"activetext", 0xFF0000}, {U"buttonface", 0xEFEFEF},
    {U"buttontext", 0x000000},  {U"buttonborder", 0x767676}, {U"field", 0xFFFFFF},
    {U"fieldtext", 0x000000},   {U"graytext", 0x6D6D6D},   {U"highlight", 0xB4D7FF},
    {U"highlighttext", 0x000000}, {U"mark", 0xFFFF00},     {U"marktext", 0x000000},
    {U"accentcolor", 0x0075FF}, {U"accentcolortext", 0xFFFFFF},
    // Deprecated names, computing to the current ones as CSS Color 4 says.
    {U"threedface", 0xEFEFEF},  {U"buttonhighlight", 0x767676}, {U"buttonshadow", 0x767676},
    {U"threeddarkshadow", 0x767676}, {U"threedhighlight", 0x767676}, {U"threedlightshadow", 0x767676},
    {U"threedshadow", 0x767676},
    // Blink's name for the focus ring's colour; outline: auto draws in
    // macOS's own.
    {U"-webkit-focus-ring-color", 0x005FCC},
};

Rgba from_rgb(uint32_t rgb) {
    return Rgba{static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb), 1};
}

uint8_t channel(double v) { return static_cast<uint8_t>(std::clamp(std::round(v), 0.0, 255.0)); }

// A function's arguments: numbers, percentages and angles, split at
// commas or spaces, with "/ alpha" in the modern syntax.
struct ColourArguments {
    std::vector<const Token*> values;
    const Token* alpha = nullptr;
};
std::optional<ColourArguments> colour_arguments(const V& values) {
    ColourArguments args;
    bool commas = false, slash = false;
    bool expect_value = true;
    for (const auto& v : values) {
        if (v.is_whitespace()) continue;
        const Token* t = v.token();
        if (!t) return std::nullopt;
        if (t->is(T::Comma)) {
            if (expect_value || slash) return std::nullopt;
            commas = true;
            expect_value = true;
            continue;
        }
        if (t->is_delim('/')) {
            if (commas || slash || args.values.size() != 3) return std::nullopt;
            slash = true;
            continue;
        }
        if (!(t->is(T::Number) || t->is(T::Percentage) || t->is(T::Dimension))) return std::nullopt;
        if (slash) {
            if (args.alpha) return std::nullopt;
            args.alpha = t;
        } else if (commas && args.values.size() == 3) {
            args.alpha = t;
        } else {
            args.values.push_back(t);
        }
        expect_value = false;
    }
    if (args.values.size() != 3 || (expect_value && commas)) return std::nullopt;
    return args;
}

std::optional<double> alpha_of(const Token* t) {
    if (!t) return 1.0;
    if (t->is(T::Number)) return std::clamp(t->number, 0.0, 1.0);
    if (t->is(T::Percentage)) return std::clamp(t->number / 100, 0.0, 1.0);
    return std::nullopt;
}

std::optional<Rgba> rgb_function(const V& values) {
    auto args = colour_arguments(values);
    if (!args) return std::nullopt;
    Rgba c;
    uint8_t* channels[] = {&c.r, &c.g, &c.b};
    for (int i = 0; i < 3; i++) {
        const Token* t = args->values[i];
        if (t->is(T::Number))
            *channels[i] = channel(t->number);
        else if (t->is(T::Percentage))
            *channels[i] = channel(t->number * 255 / 100);
        else
            return std::nullopt;
    }
    auto a = alpha_of(args->alpha);
    if (!a) return std::nullopt;
    c.a = *a;
    return c;
}

std::optional<Rgba> hsl_function(const V& values) {
    auto args = colour_arguments(values);
    if (!args) return std::nullopt;
    const Token* h = args->values[0];
    double hue;
    if (h->is(T::Number)) {
        hue = h->number;
    } else if (h->is(T::Dimension)) {
        std::u32string unit = lowered(h->value);
        if (unit == U"deg") hue = h->number;
        else if (unit == U"rad") hue = h->number * 180 / M_PI;
        else if (unit == U"grad") hue = h->number * 0.9;
        else if (unit == U"turn") hue = h->number * 360;
        else return std::nullopt;
    } else {
        return std::nullopt;
    }
    auto percent = [](const Token* t) -> std::optional<double> {
        if (t->is(T::Percentage) || t->is(T::Number)) return std::clamp(t->number / 100, 0.0, 1.0);
        return std::nullopt;
    };
    auto s = percent(args->values[1]), l = percent(args->values[2]);
    auto a = alpha_of(args->alpha);
    if (!s || !l || !a) return std::nullopt;
    // CSS Color 4's hslToRgb.
    hue = std::fmod(hue, 360);
    if (hue < 0) hue += 360;
    auto f = [&](double n) {
        double k = std::fmod(n + hue / 30, 12);
        double amount = *s * std::min(*l, 1 - *l);
        return *l - amount * std::max(-1.0, std::min({k - 3, 9 - k, 1.0}));
    };
    return Rgba{channel(f(0) * 255), channel(f(8) * 255), channel(f(4) * 255), *a};
}

std::optional<Rgba> hex_colour(std::u32string_view hex) {
    auto digit = [](char32_t c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        c = lower(c);
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::vector<int> d;
    for (char32_t c : hex) {
        int v = digit(c);
        if (v < 0) return std::nullopt;
        d.push_back(v);
    }
    if (d.size() == 3 || d.size() == 4) {
        Rgba c{static_cast<uint8_t>(d[0] * 17), static_cast<uint8_t>(d[1] * 17), static_cast<uint8_t>(d[2] * 17), 1};
        if (d.size() == 4) c.a = d[3] * 17 / 255.0;
        return c;
    }
    if (d.size() == 6 || d.size() == 8) {
        Rgba c{static_cast<uint8_t>(d[0] * 16 + d[1]), static_cast<uint8_t>(d[2] * 16 + d[3]),
               static_cast<uint8_t>(d[4] * 16 + d[5]), 1};
        if (d.size() == 8) c.a = (d[6] * 16 + d[7]) / 255.0;
        return c;
    }
    return std::nullopt;
}

// A colour, or the keyword currentcolor.
std::optional<Specified> colour(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (!v) return std::nullopt;
    if (v->is(T::Ident) && lowered(v->token()->value) == U"currentcolor") {
        c.next();
        return Keyword{U"currentcolor"};
    }
    auto rgba = parse_color(*v);
    if (!rgba) return std::nullopt;
    c.next();
    return ColorValue{*rgba};
}

// aspect-ratio's value: nullopt if it doesn't parse, else the computed
// value, a degenerate ratio (0, or infinite) being auto.
std::optional<AspectRatio> parse_aspect_ratio(const V& values) {
    Cursor c(values);
    bool is_auto = false;
    std::optional<double> ratio;
    while (!c.at_end()) {
        const ComponentValue* v = c.peek();
        if (!is_auto && v->is(T::Ident) && lowered(v->token()->value) == U"auto") {
            c.next();
            is_auto = true;
            continue;
        }
        if (ratio) return std::nullopt;
        auto w = number(c);
        if (!w) return std::nullopt;
        double h = 1;
        if (const ComponentValue* slash = c.peek(); slash && slash->token() && slash->token()->is_delim('/')) {
            c.next();
            auto n = number(c);
            if (!n) return std::nullopt;
            h = *n;
        }
        ratio = *w / h;
    }
    if (!is_auto && !ratio) return std::nullopt;
    if (!ratio || *ratio == 0 || !std::isfinite(*ratio)) return AspectRatio{};
    return AspectRatio{PreferredRatio{*ratio, is_auto}};
}

// A counter style's name, as list-style-type's keywords give them.
std::optional<ListStyleType> counter_style(std::u32string name) {
    name = lowered(name);
    using L = ListStyleType;
    static const std::pair<std::u32string_view, L> styles[] = {
        {U"none", L::None}, {U"disc", L::Disc}, {U"circle", L::Circle}, {U"square", L::Square},
        {U"decimal", L::Decimal}, {U"lower-alpha", L::LowerAlpha}, {U"upper-alpha", L::UpperAlpha},
        {U"lower-latin", L::LowerAlpha}, {U"upper-latin", L::UpperAlpha}, {U"lower-roman", L::LowerRoman},
        {U"upper-roman", L::UpperRoman}};
    for (auto [n, style] : styles)
        if (n == name) return style;
    return std::nullopt;
}

// normal | none | [<string> | counter() | counters() | attr()]+.
std::optional<Content> parse_content(const V& values) {
    Cursor c(values);
    Content out;
    if (const ComponentValue* v = c.peek(); v && v->is(T::Ident)) {
        std::u32string k = lowered(v->token()->value);
        if (k == U"normal" || k == U"none") {
            c.next();
            if (!c.at_end()) return std::nullopt;
            out.kind = k == U"none" ? Content::Kind::None : Content::Kind::Normal;
            return out;
        }
    }
    out.kind = Content::Kind::List;
    while (const ComponentValue* v = c.next()) {
        if (v->is(T::String)) {
            out.items.push_back({ContentItem::Kind::String, v->token()->value, {}});
            continue;
        }
        const Function* f = v->function();
        if (!f) return std::nullopt;
        bool comma_ok = true;
        std::vector<std::vector<const ComponentValue*>> parts(1);
        for (const auto& a : f->value) {
            if (a.is_whitespace()) continue;
            if (a.is(T::Comma)) parts.emplace_back();
            else parts.back().push_back(&a);
        }
        for (const auto& p : parts) comma_ok = comma_ok && p.size() == 1;
        if (!comma_ok) return std::nullopt;
        std::u32string name = lowered(f->name);
        auto ident = [&](size_t i) { return parts[i][0]->is(T::Ident) ? std::optional(parts[i][0]->token()->value) : std::nullopt; };
        if (name == U"attr") {
            if (parts.size() != 1 || !ident(0)) return std::nullopt;
            out.items.push_back({ContentItem::Kind::Attr, lowered(*ident(0)), {}});
        } else if (name == U"counter") {
            if (parts.size() > 2 || !ident(0)) return std::nullopt;
            ContentItem item{ContentItem::Kind::Counter, *ident(0), {}};
            if (parts.size() == 2) {
                auto style = ident(1) ? counter_style(*ident(1)) : std::nullopt;
                if (!style) return std::nullopt;
                item.style = *style;
            }
            out.items.push_back(item);
        } else if (name == U"counters") {
            if (parts.size() < 2 || parts.size() > 3 || !ident(0) || !parts[1][0]->is(T::String)) return std::nullopt;
            ContentItem item{ContentItem::Kind::Counters, *ident(0), parts[1][0]->token()->value};
            if (parts.size() == 3) {
                auto style = ident(2) ? counter_style(*ident(2)) : std::nullopt;
                if (!style) return std::nullopt;
                item.style = *style;
            }
            out.items.push_back(item);
        } else {
            return std::nullopt;
        }
    }
    if (out.items.empty()) return std::nullopt;
    return out;
}

// none | [<counter-name> <integer>?]+, an integer left out being fallback.
std::optional<CounterChanges> parse_counter_changes(const V& values, int fallback) {
    Cursor c(values);
    CounterChanges out;
    if (const ComponentValue* v = c.peek(); v && v->token() && v->token()->is_ident(U"none")) {
        c.next();
        if (!c.at_end()) return std::nullopt;
        return out;
    }
    while (const ComponentValue* v = c.next()) {
        if (!v->is(T::Ident)) return std::nullopt;
        std::u32string name = v->token()->value;
        std::u32string low = lowered(name);
        if (low == U"none" || low == U"initial" || low == U"inherit" || low == U"unset" || low == U"default")
            return std::nullopt;
        int value = fallback;
        if (auto n = integer(c)) value = static_cast<int>(*n);
        out.push_back({name, value});
    }
    if (out.empty()) return std::nullopt;
    return out;
}

// ---- The property table ------------------------------------------------

using Parse = std::function<std::optional<Specified>(Cursor&)>;
using Apply = std::function<void(const Specified&, ComputedStyle&, const ComputeContext&)>;
using Copy = std::function<void(ComputedStyle&, const ComputedStyle&)>;

struct Property {
    std::u32string name;
    bool inherited;
    std::u32string initial;
    Parse parse;
    Apply apply;
    Copy copy;
};

double to_px(const Length& l, double font_size, const ComputeContext& context) {
    switch (l.unit) {
    case Unit::Px: return l.value;
    case Unit::Em: return l.value * font_size;
    case Unit::Rem: return l.value * context.root_font_size;
    // CSS Values' fallback for when the font's x-height and "0" aren't
    // measured: half an em each.
    case Unit::Ex:
    case Unit::Ch: return l.value * font_size / 2;
    case Unit::Vw:
        if (context.used_viewport) *context.used_viewport = true;
        return l.value * context.viewport_width / 100;
    case Unit::Vh:
        if (context.used_viewport) *context.used_viewport = true;
        return l.value * context.viewport_height / 100;
    }
    return 0;
}

double calc_value(const CalcNode& n, double basis) {
    using Op = CalcNode::Op;
    switch (n.op) {
    case Op::Value: return n.px + n.percent * basis / 100;
    case Op::Sum: {
        double v = 0;
        for (const auto& a : n.args) v += calc_value(a, basis);
        return v;
    }
    case Op::Product: {
        double v = 1;
        for (const auto& a : n.args) v *= calc_value(a, basis);
        return v;
    }
    case Op::Invert: return 1 / calc_value(n.args[0], basis);
    case Op::Min:
    case Op::Max: {
        double v = calc_value(n.args[0], basis);
        for (size_t i = 1; i < n.args.size(); i++) {
            double a = calc_value(n.args[i], basis);
            v = n.op == Op::Min ? std::min(v, a) : std::max(v, a);
        }
        return v;
    }
    }
    return 0;
}

bool is_constant(const CalcNode& n) { return n.op == CalcNode::Op::Value && n.percent == 0; }

// The tree with what's known worked out (section 10.10.1): subtrees
// without percentages to one value, sums of values merged, and values
// scaled by constants.
CalcNode simplify(CalcNode n) {
    using Op = CalcNode::Op;
    if (n.op == Op::Value) return n;
    for (auto& a : n.args) a = simplify(std::move(a));
    if (std::all_of(n.args.begin(), n.args.end(), is_constant)) return CalcNode{Op::Value, calc_value(n, 0)};
    if (n.op == Op::Sum && std::all_of(n.args.begin(), n.args.end(), [](const CalcNode& a) { return a.op == Op::Value; })) {
        CalcNode v{Op::Value};
        for (const auto& a : n.args) {
            v.px += a.px;
            v.percent += a.percent;
        }
        return v;
    }
    if (n.op == Op::Product && n.args.size() == 2) {
        for (int i = 0; i < 2; i++)
            if (is_constant(n.args[i]) && n.args[1 - i].op == Op::Value) {
                CalcNode v = n.args[1 - i];
                v.px *= n.args[i].px;
                v.percent *= n.args[i].px;
                return v;
            }
    }
    return n;
}

CalcNode to_calc(const MathNode& n, double font_size, const ComputeContext& c) {
    using M = MathNode::Op;
    using Op = CalcNode::Op;
    switch (n.op) {
    case M::Number: return CalcNode{Op::Value, n.value};
    case M::Length: return CalcNode{Op::Value, to_px(Length{n.value, n.unit}, font_size, c)};
    case M::Percentage: return CalcNode{Op::Value, 0, n.value};
    default: break;
    }
    CalcNode out{n.op == M::Sum ? Op::Sum : n.op == M::Product ? Op::Product : n.op == M::Invert ? Op::Invert
                 : n.op == M::Min ? Op::Min : Op::Max};
    for (const auto& a : n.args) out.args.push_back(to_calc(a, font_size, c));
    return out;
}

// A math function's computed value: pixels, unless it has a percentage
// that isn't resolved yet (none is given to resolve it against).
std::variant<Px, Calc> computed_math(const Math& m, double font_size, const ComputeContext& c,
                                     std::optional<double> basis = std::nullopt) {
    if (!m.has_percent || basis) {
        double v = evaluate(*m.node, [&](const MathNode& leaf) {
            if (leaf.op == MathNode::Op::Percentage) return leaf.value * *basis / 100;
            return to_px(Length{leaf.value, leaf.unit}, font_size, c);
        });
        return Px{censor(v, m.non_negative)};
    }
    CalcNode n = simplify(to_calc(*m.node, font_size, c));
    if (is_constant(n)) return Px{censor(n.px, m.non_negative)};
    return Calc{std::make_shared<const CalcNode>(std::move(n)), m.non_negative};
}

// A computed length-percentage against a basis.
double resolve_lp(const LengthPercentage& v, double basis) {
    if (auto* px = std::get_if<Px>(&v)) return px->v;
    if (auto* c = std::get_if<Calc>(&v)) return c->resolve(basis);
    return std::get<Percent>(v).v * basis / 100;
}

// A length with no percentage, as pixels.
double length_px(const Specified& v, double font_size, const ComputeContext& c) {
    if (auto* m = std::get_if<Math>(&v)) return std::get<Px>(computed_math(*m, font_size, c)).v;
    return to_px(std::get<Length>(v), font_size, c);
}

LengthPercentage to_lp(const Specified& v, const ComputedStyle& s, const ComputeContext& c) {
    if (auto* p = std::get_if<Percentage>(&v)) return Percent{p->value};
    if (auto* m = std::get_if<Math>(&v)) {
        auto r = computed_math(*m, s.font_size, c);
        if (auto* px = std::get_if<Px>(&r)) return *px;
        return std::get<Calc>(r);
    }
    return Px{to_px(std::get<Length>(v), s.font_size, c)};
}

LengthPercentageAuto to_lpa(const Specified& v, const ComputedStyle& s, const ComputeContext& c) {
    if (auto* k = std::get_if<Keyword>(&v)) {
        if (k->name == U"min-content") return MinContent{};
        if (k->name == U"max-content") return MaxContent{};
        if (k->name == U"fit-content") return FitContent{};
        return Auto{};
    }
    return std::visit([](auto x) -> LengthPercentageAuto { return x; }, to_lp(v, s, c));
}

Rgba to_colour(const Specified& v, const ComputedStyle& s) {
    if (auto* c = std::get_if<ColorValue>(&v)) return c->rgba;
    return s.color;  // currentcolor
}

std::u32string keyword_of(const Specified& v) { return std::get<Keyword>(v).name; }

Parse keywords(std::initializer_list<std::u32string_view> allowed) {
    std::vector<std::u32string_view> list(allowed);
    return [list](Cursor& c) -> std::optional<Specified> {
        const ComponentValue* v = c.peek();
        if (!v || !v->is(T::Ident)) return std::nullopt;
        std::u32string name = lowered(v->token()->value);
        if (std::find(list.begin(), list.end(), name) == list.end()) return std::nullopt;
        c.next();
        return Keyword{name};
    };
}

Parse lp_or(std::initializer_list<std::u32string_view> words, bool negative) {
    Parse kw = keywords(words);
    return [kw, negative](Cursor& c) -> std::optional<Specified> {
        if (auto k = kw(c)) return k;
        return length_percentage(c, negative);
    };
}

Parse non_negative_number() {
    return [](Cursor& c) -> std::optional<Specified> {
        if (auto n = number(c)) return Number{*n};
        return std::nullopt;
    };
}

Alignment alignment_of(const std::u32string& k) {
    static const std::pair<std::u32string_view, Alignment> names[] = {
        {U"auto", Alignment::Auto}, {U"normal", Alignment::Normal}, {U"stretch", Alignment::Stretch},
        {U"baseline", Alignment::Baseline}, {U"start", Alignment::Start}, {U"end", Alignment::End},
        {U"self-start", Alignment::Start}, {U"self-end", Alignment::End},
        {U"flex-start", Alignment::FlexStart}, {U"flex-end", Alignment::FlexEnd},
        {U"center", Alignment::Center}, {U"left", Alignment::Left}, {U"right", Alignment::Right},
        {U"space-between", Alignment::SpaceBetween}, {U"space-around", Alignment::SpaceAround},
        {U"space-evenly", Alignment::SpaceEvenly},
    };
    for (auto [name, a] : names)
        if (k == name) return a;
    return Alignment::Normal;
}

// Grid track sizes' lengths, computed for an element.
LengthResolver resolver_for(const ComputedStyle& s, const ComputeContext& c) {
    return [&s, &c](const ComponentValue& v) -> std::optional<LengthPercentage> {
        V one{v};
        Cursor cursor(one);
        auto value = length_percentage(cursor);
        if (!value) return std::nullopt;
        return to_lp(*value, s, c);
    };
}

// The same, for checking a value's grammar when it's read, before
// there's an element to compute for.
LengthResolver resolver_for_checking() {
    return [](const ComponentValue& v) -> std::optional<LengthPercentage> {
        V one{v};
        Cursor cursor(one);
        auto value = length_percentage(cursor);
        if (!value) return std::nullopt;
        if (std::holds_alternative<Percentage>(*value)) return Percent{0};
        return Px{0};
    };
}

constexpr std::u32string_view kSides[] = {U"top", U"right", U"bottom", U"left"};
constexpr std::u32string_view kCorners[] = {U"top-left", U"top-right", U"bottom-right", U"bottom-left"};

// An earlier property's grammar, for one that shares it.
Parse prop_parse(const std::vector<Property>& t, std::u32string_view name) {
    for (const auto& p : t)
        if (p.name == name) return p.parse;
    return nullptr;
}

// A value's comma-separated parts.
std::vector<V> split_commas(const V& values) {
    std::vector<V> parts(1);
    for (const auto& v : values) {
        if (v.is(T::Comma)) parts.emplace_back();
        else parts.back().push_back(v);
    }
    return parts;
}

// ---- Animations' and transitions' values ---------------------------------

// A <time>, in ms.
std::optional<double> time_ms(Cursor& c, bool negative) {
    const ComponentValue* v = c.peek();
    if (!v || !v->is(T::Dimension)) return std::nullopt;
    std::u32string unit = lowered(v->token()->value);
    double n = v->token()->number;
    if (unit == U"s") n *= 1000;
    else if (unit != U"ms") return std::nullopt;
    if (n < 0 && !negative) return std::nullopt;
    c.next();
    return n;
}

// An <easing-function> (CSS Easing 1 sections 2 to 4), but linear().
std::optional<EasingFunction> easing(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (!v) return std::nullopt;
    auto bezier = [](double x1, double y1, double x2, double y2) {
        EasingFunction e;
        e.x1 = x1, e.y1 = y1, e.x2 = x2, e.y2 = y2;
        return e;
    };
    auto stepping = [](int n, EasingFunction::StepPosition p) {
        EasingFunction e;
        e.kind = EasingFunction::Kind::Steps;
        e.steps = n;
        e.position = p;
        return e;
    };
    using P = EasingFunction::StepPosition;
    if (v->is(T::Ident)) {
        static const std::pair<std::u32string_view, std::array<double, 4>> named[] = {
            {U"linear", {0, 0, 1, 1}}, {U"ease", {0.25, 0.1, 0.25, 1}}, {U"ease-in", {0.42, 0, 1, 1}},
            {U"ease-out", {0, 0, 0.58, 1}}, {U"ease-in-out", {0.42, 0, 0.58, 1}}};
        std::u32string k = lowered(v->token()->value);
        for (const auto& [name, p] : named)
            if (k == name) {
                c.next();
                return bezier(p[0], p[1], p[2], p[3]);
            }
        if (k == U"step-start" || k == U"step-end") {
            c.next();
            return stepping(1, k == U"step-start" ? P::JumpStart : P::JumpEnd);
        }
        return std::nullopt;
    }
    const Function* f = v->function();
    if (!f) return std::nullopt;
    std::u32string name = lowered(f->name);
    std::vector<V> args = split_commas(f->value);
    if (name == U"cubic-bezier" && args.size() == 4) {
        std::array<double, 4> p;
        for (int i = 0; i < 4; i++) {
            Cursor a(args[i]);
            auto n = number(a, true);
            if (!n || !a.at_end()) return std::nullopt;
            p[i] = *n;
        }
        // The x values are within [0, 1].
        if (p[0] < 0 || p[0] > 1 || p[2] < 0 || p[2] > 1) return std::nullopt;
        c.next();
        return bezier(p[0], p[1], p[2], p[3]);
    }
    if (name == U"steps" && (args.size() == 1 || args.size() == 2)) {
        Cursor a(args[0]);
        auto n = integer(a);
        if (!n || !a.at_end()) return std::nullopt;
        P position = P::JumpEnd;
        if (args.size() == 2) {
            Cursor b(args[1]);
            auto k = keywords({U"jump-start", U"jump-end", U"jump-none", U"jump-both", U"start", U"end"})(b);
            if (!k || !b.at_end()) return std::nullopt;
            auto word = keyword_of(*k);
            position = word == U"jump-start" || word == U"start" ? P::JumpStart
                     : word == U"jump-none"                      ? P::JumpNone
                     : word == U"jump-both"                      ? P::JumpBoth
                                                                 : P::JumpEnd;
        }
        if (*n < 1 || (position == P::JumpNone && *n < 2)) return std::nullopt;
        c.next();
        return stepping(static_cast<int>(*n), position);
    }
    return std::nullopt;
}

// An animation's name: none, or a <keyframes-name>.
std::optional<std::u32string> keyframes_name(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (!v) return std::nullopt;
    if (v->is(T::String)) {
        c.next();
        return v->token()->value;
    }
    if (!v->is(T::Ident)) return std::nullopt;
    std::u32string k = lowered(v->token()->value);
    if (k == U"initial" || k == U"inherit" || k == U"unset" || k == U"default" || k == U"revert" || k == U"revert-layer")
        return std::nullopt;
    c.next();
    return k == U"none" ? U"none" : v->token()->value;
}

std::optional<double> iteration_count(Cursor& c) {
    if (keywords({U"infinite"})(c)) return std::numeric_limits<double>::infinity();
    return number(c);
}

std::optional<AnimationDirection> direction(Cursor& c) {
    auto k = keywords({U"normal", U"reverse", U"alternate", U"alternate-reverse"})(c);
    if (!k) return std::nullopt;
    auto w = keyword_of(*k);
    return w == U"reverse" ? AnimationDirection::Reverse : w == U"alternate" ? AnimationDirection::Alternate
         : w == U"alternate-reverse" ? AnimationDirection::AlternateReverse : AnimationDirection::Normal;
}

std::optional<AnimationFillMode> fill_mode(Cursor& c) {
    auto k = keywords({U"none", U"forwards", U"backwards", U"both"})(c);
    if (!k) return std::nullopt;
    auto w = keyword_of(*k);
    return w == U"forwards" ? AnimationFillMode::Forwards : w == U"backwards" ? AnimationFillMode::Backwards
         : w == U"both" ? AnimationFillMode::Both : AnimationFillMode::None;
}

std::optional<bool> play_state_paused(Cursor& c) {
    auto k = keywords({U"running", U"paused"})(c);
    if (!k) return std::nullopt;
    return keyword_of(*k) == U"paused";
}

// A transition-property item: none, all, or any other <custom-ident>,
// lowercased as property names match ignoring case.
std::optional<std::u32string> transition_property(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (!v || !v->is(T::Ident)) return std::nullopt;
    std::u32string k = lowered(v->token()->value);
    if (k == U"initial" || k == U"inherit" || k == U"unset" || k == U"default" || k == U"revert" || k == U"revert-layer")
        return std::nullopt;
    c.next();
    return k;
}

// A comma-separated list of one item each, parsed by `item`.
template <typename T>
std::optional<std::vector<T>> item_list(const V& values, const std::function<std::optional<T>(Cursor&)>& item) {
    std::vector<T> out;
    for (const V& part : split_commas(values)) {
        Cursor c(part);
        auto v = item(c);
        if (!v || !c.at_end()) return std::nullopt;
        out.push_back(*v);
    }
    return out;
}

// ---- Paint effects' values -------------------------------------------
// Each takes the element's font size and context, to compute lengths;
// with none, it only checks the grammar.

struct Lengths {
    const ComputedStyle* style;
    const ComputeContext* context;
    // A length or percentage, computed if it can be.
    std::optional<LengthPercentage> lp(Cursor& c, bool negative = true) {
        auto v = length_percentage(c, negative);
        if (!v) return std::nullopt;
        if (!style) return std::holds_alternative<Percentage>(*v) ? LengthPercentage{Percent{0}} : Px{0};
        return to_lp(*v, *style, *context);
    }
    std::optional<double> length(Cursor& c, bool negative = true) {
        auto v = length_percentage(c, negative, false);
        if (!v) return std::nullopt;
        if (!style) return 0.0;
        return length_px(*v, style->font_size, *context);
    }
    // A colour, currentcolor being the element's color.
    std::optional<Rgba> colour_value(Cursor& c) {
        auto v = colour(c);
        if (!v) return std::nullopt;
        if (auto* rgba = std::get_if<ColorValue>(&*v)) return rgba->rgba;
        return style ? style->color : Rgba{};
    }
};

// An angle in degrees: deg, grad, rad or turn, or 0.
std::optional<double> angle(Cursor& c) {
    const ComponentValue* v = c.peek();
    if (!v || !v->token()) return std::nullopt;
    const Token& t = *v->token();
    if (t.is(T::Number) && t.number == 0) {
        c.next();
        return 0.0;
    }
    if (!t.is(T::Dimension)) return std::nullopt;
    std::u32string unit = lowered(t.value);
    double deg = unit == U"deg" ? t.number : unit == U"grad" ? t.number * 0.9 : unit == U"rad" ? t.number * 180 / M_PI
               : unit == U"turn" ? t.number * 360 : NAN;
    if (std::isnan(deg)) return std::nullopt;
    c.next();
    return deg;
}

// box-shadow: none | [inset? && <length>{2,4} && <color>?]#.
std::optional<std::vector<Shadow>> parse_shadows(const V& values, Lengths l) {
    std::vector<Shadow> out;
    {
        Cursor c(values);
        if (c.peek() && c.peek()->token() && c.peek()->token()->is_ident(U"none")) {
            c.next();
            if (c.at_end()) return out;
            return std::nullopt;
        }
    }
    for (const V& part : split_commas(values)) {
        Cursor c(part);
        Shadow s{0, 0, 0, 0, l.style ? l.style->color : Rgba{}, false};
        bool has_lengths = false, has_colour = false;
        while (!c.at_end()) {
            if (!s.inset && c.peek()->token() && c.peek()->token()->is_ident(U"inset")) {
                c.next();
                s.inset = true;
            } else if (size_t at = c.save(); !has_lengths && l.length(c)) {
                c.restore(at);
                std::vector<double> lengths;
                while (lengths.size() < 4) {
                    size_t at = c.save();
                    auto n = l.length(c, lengths.size() != 2);
                    if (!n) {
                        c.restore(at);
                        break;
                    }
                    lengths.push_back(*n);
                }
                if (lengths.size() < 2) return std::nullopt;
                s.x = lengths[0];
                s.y = lengths[1];
                if (lengths.size() > 2) s.blur = lengths[2];
                if (lengths.size() > 3) s.spread = lengths[3];
                has_lengths = true;
            } else if (!has_colour) {
                auto colour_value = l.colour_value(c);
                if (!colour_value) return std::nullopt;
                s.colour = *colour_value;
                has_colour = true;
            } else {
                return std::nullopt;
            }
        }
        if (!has_lengths) return std::nullopt;
        out.push_back(s);
    }
    return out;
}

// transform: none | <transform-function>+, the 2D ones.
std::optional<std::vector<TransformFunction>> parse_transform(const V& values, Lengths l) {
    std::vector<TransformFunction> out;
    Cursor c(values);
    if (c.peek() && c.peek()->token() && c.peek()->token()->is_ident(U"none")) {
        c.next();
        if (c.at_end()) return out;
        return std::nullopt;
    }
    using K = TransformFunction::Kind;
    while (const ComponentValue* v = c.next()) {
        const Function* f = v->function();
        if (!f) return std::nullopt;
        std::u32string name = lowered(f->name);
        auto parts = split_commas(f->value);
        TransformFunction t{K::Matrix};
        auto numbers = [&](size_t min, size_t max, std::array<double, 6>& into) {
            if (parts.size() < min || parts.size() > max) return false;
            for (size_t i = 0; i < parts.size(); i++) {
                Cursor a(parts[i]);
                auto n = number(a, true);
                if (!n || !a.at_end()) return false;
                into[i] = *n;
            }
            return true;
        };
        auto angles = [&](size_t min, size_t max, std::array<double, 6>& into) {
            if (parts.size() < min || parts.size() > max) return false;
            for (size_t i = 0; i < parts.size(); i++) {
                Cursor a(parts[i]);
                auto n = angle(a);
                if (!n || !a.at_end()) return false;
                into[i] = *n;
            }
            return true;
        };
        auto lp = [&](const V& part) -> std::optional<LengthPercentage> {
            Cursor a(part);
            auto n = l.lp(a);
            if (!n || !a.at_end()) return std::nullopt;
            return n;
        };
        if (name == U"matrix") {
            t.kind = K::Matrix;
            if (parts.size() != 6 || !numbers(6, 6, t.values)) return std::nullopt;
        } else if (name == U"translate" || name == U"translatex" || name == U"translatey") {
            t.kind = K::Translate;
            if (parts.empty() || parts.size() > (name == U"translate" ? 2u : 1u)) return std::nullopt;
            auto first = lp(parts[0]);
            if (!first) return std::nullopt;
            if (name == U"translatey") t.y = *first;
            else t.x = *first;
            if (parts.size() == 2) {
                auto second = lp(parts[1]);
                if (!second) return std::nullopt;
                t.y = *second;
            }
        } else if (name == U"scale" || name == U"scalex" || name == U"scaley") {
            t.kind = K::Scale;
            std::array<double, 6> n{};
            if (!numbers(1, name == U"scale" ? 2 : 1, n)) return std::nullopt;
            t.values[0] = name == U"scaley" ? 1 : n[0];
            t.values[1] = name == U"scalex" ? 1 : name == U"scaley" ? n[0] : parts.size() == 2 ? n[1] : n[0];
        } else if (name == U"rotate") {
            t.kind = K::Rotate;
            if (!angles(1, 1, t.values)) return std::nullopt;
        } else if (name == U"skew" || name == U"skewx" || name == U"skewy") {
            t.kind = K::Skew;
            std::array<double, 6> a{};
            if (!angles(1, name == U"skew" ? 2 : 1, a)) return std::nullopt;
            t.values[0] = name == U"skewy" ? 0 : a[0];
            t.values[1] = name == U"skewy" ? a[0] : name == U"skew" && parts.size() == 2 ? a[1] : 0;
        } else {
            return std::nullopt;
        }
        out.push_back(t);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

// Keywords and offsets for a position along one axis.
// transform-origin and background-position: 1 to 4 values (CSS Values
// 4's <position>; transform-origin takes 1 or 2 here, its z left out).
std::optional<BackgroundPosition> parse_position(const V& values, Lengths l, bool four) {
    std::vector<std::variant<std::u32string, LengthPercentage>> items;
    Cursor c(values);
    while (!c.at_end()) {
        if (auto k = keywords({U"left", U"right", U"top", U"bottom", U"center"})(c)) items.push_back(keyword_of(*k));
        else if (auto v = l.lp(c)) items.push_back(*v);
        else return std::nullopt;
    }
    if (items.empty() || items.size() > (four ? 4u : 2u)) return std::nullopt;
    BackgroundPosition p;
    auto horizontal = [](const std::u32string& k) { return k == U"left" || k == U"right"; };
    auto vertical = [](const std::u32string& k) { return k == U"top" || k == U"bottom"; };
    auto keyword_offset = [](const std::u32string& k) -> LengthPercentage {
        return Percent{k == U"right" || k == U"bottom" ? 100.0 : k == U"center" ? 50.0 : 0.0};
    };
    if (items.size() <= 2) {
        // One value: the other is center. Two: x then y, unless keywords
        // say otherwise.
        auto a = items[0];
        auto b = items.size() == 2 ? items[1] : std::variant<std::u32string, LengthPercentage>(std::u32string(U"center"));
        auto* ak = std::get_if<std::u32string>(&a);
        auto* bk = std::get_if<std::u32string>(&b);
        if ((ak && vertical(*ak)) || (bk && horizontal(*bk))) {
            if ((ak && horizontal(*ak)) || (bk && vertical(*bk))) return std::nullopt;
            if (!ak && items.size() == 2) return std::nullopt;  // "10px top" is invalid
            std::swap(a, b);
            ak = std::get_if<std::u32string>(&a);
            bk = std::get_if<std::u32string>(&b);
        }
        if ((ak && vertical(*ak)) || (bk && horizontal(*bk))) return std::nullopt;
        p.x = ak ? keyword_offset(*ak) : std::get<LengthPercentage>(a);
        p.y = bk ? keyword_offset(*bk) : std::get<LengthPercentage>(b);
        return p;
    }
    // Three or four: keyword, offset? pairs, one per axis.
    bool seen_x = false, seen_y = false;
    for (size_t i = 0; i < items.size();) {
        auto* k = std::get_if<std::u32string>(&items[i]);
        if (!k) return std::nullopt;
        std::optional<LengthPercentage> offset;
        if (i + 1 < items.size() && std::holds_alternative<LengthPercentage>(items[i + 1])) offset = std::get<LengthPercentage>(items[i + 1]);
        bool x;
        if (*k == U"center") {
            if (offset) return std::nullopt;
            x = !seen_x;
        } else {
            x = horizontal(*k);
        }
        if (x ? seen_x : seen_y) return std::nullopt;
        LengthPercentage value = offset ? *offset : keyword_offset(*k);
        bool from_end = offset && (*k == U"right" || *k == U"bottom");
        if (x) {
            p.x = value;
            p.from_right = from_end;
            seen_x = true;
        } else {
            p.y = value;
            p.from_bottom = from_end;
            seen_y = true;
        }
        i += offset ? 2 : 1;
    }
    return p;
}

// linear-gradient() or repeating-linear-gradient(): [<angle> | to
// <side-or-corner>]?, then colour stops (each with up to two
// positions) and hints.
std::optional<LinearGradient> parse_gradient(const Function& f, Lengths l) {
    std::u32string name = lowered(f.name);
    if (name != U"linear-gradient" && name != U"repeating-linear-gradient") return std::nullopt;
    LinearGradient g;
    g.repeating = name == U"repeating-linear-gradient";
    auto parts = split_commas(f.value);
    size_t first = 0;
    {
        Cursor c(parts[0]);
        if (auto a = angle(c); a && c.at_end()) {
            g.angle = *a;
            first = 1;
        } else if (Cursor d(parts[0]); keywords({U"to"})(d)) {
            int x = 0, y = 0;
            while (auto k = keywords({U"left", U"right", U"top", U"bottom"})(d)) {
                auto w = keyword_of(*k);
                if ((w == U"left" || w == U"right") && !x) x = w == U"left" ? -1 : 1;
                else if ((w == U"top" || w == U"bottom") && !y) y = w == U"top" ? -1 : 1;
                else return std::nullopt;
            }
            if ((!x && !y) || !d.at_end()) return std::nullopt;
            if (x && y) g.corner = std::pair{x, y};
            else g.angle = x > 0 ? 90 : x < 0 ? 270 : y > 0 ? 180 : 0;
            first = 1;
        }
    }
    bool last_hint = true;
    for (size_t i = first; i < parts.size(); i++) {
        Cursor c(parts[i]);
        size_t at = c.save();
        if (auto hint = l.lp(c); hint && c.at_end()) {
            // A hint between two stops.
            if (last_hint) return std::nullopt;
            g.stops.push_back({std::nullopt, *hint});
            last_hint = true;
            continue;
        }
        c.restore(at);
        std::optional<Rgba> colour_value;
        std::vector<LengthPercentage> positions;
        while (!c.at_end()) {
            if (!colour_value)
                if ((colour_value = l.colour_value(c))) continue;
            if (auto p = l.lp(c); p && positions.size() < 2) {
                positions.push_back(*p);
                continue;
            }
            return std::nullopt;
        }
        if (!colour_value) return std::nullopt;
        if (positions.empty()) g.stops.push_back({colour_value, std::nullopt});
        for (const auto& p : positions) g.stops.push_back({colour_value, p});
        last_hint = false;
    }
    if (last_hint) return std::nullopt;
    int colours = 0;
    for (const auto& s : g.stops) colours += s.colour.has_value();
    if (colours < 2) return std::nullopt;
    return g;
}

// background-image's layers: none, a gradient, or url() (kept, not
// drawn).
std::optional<BackgroundImage> parse_image(const ComponentValue& v, Lengths l) {
    if (v.token() && v.token()->is_ident(U"none")) return BackgroundImage{None{}};
    if (v.is(T::Url)) return BackgroundImage{UrlImage{v.token()->value}};
    if (const Function* f = v.function()) {
        if (lowered(f->name) == U"url") {
            for (const auto& a : f->value)
                if (a.is(T::String)) return BackgroundImage{UrlImage{a.token()->value}};
            return std::nullopt;
        }
        if (auto g = parse_gradient(*f, l)) return BackgroundImage{*g};
    }
    return std::nullopt;
}

// background-size: [<length-percentage> | auto]{1,2} | cover | contain.
std::optional<BackgroundSize> parse_size(const V& values, Lengths l) {
    Cursor c(values);
    BackgroundSize s;
    if (auto k = keywords({U"cover", U"contain"})(c)) {
        if (!c.at_end()) return std::nullopt;
        s.kind = keyword_of(*k) == U"cover" ? BackgroundSize::Kind::Cover : BackgroundSize::Kind::Contain;
        return s;
    }
    int n = 0;
    while (!c.at_end() && n < 2) {
        if (keywords({U"auto"})(c)) {
            s.size[n++] = std::nullopt;
            continue;
        }
        auto v = l.lp(c, false);
        if (!v) return std::nullopt;
        s.size[n++] = *v;
    }
    if (!n || !c.at_end()) return std::nullopt;
    if (n == 1) s.size[1] = std::nullopt;
    return s;
}

// clip-path: none | inset(<length-percentage>{1,4} [round
// <'border-radius'>]?).
std::optional<std::optional<ClipInset>> parse_clip_path(const V& values, Lengths l) {
    Cursor c(values);
    if (keywords({U"none"})(c)) {
        if (!c.at_end()) return std::nullopt;
        return std::optional<ClipInset>();
    }
    const ComponentValue* v = c.next();
    if (!v || !v->function() || lowered(v->function()->name) != U"inset" || !c.at_end()) return std::nullopt;
    Cursor a(v->function()->value);
    std::vector<LengthPercentage> insets;
    while (insets.size() < 4)
        if (auto lp = l.lp(a)) insets.push_back(*lp);
        else break;
    if (insets.empty()) return std::nullopt;
    while (insets.size() < 4) insets.push_back(insets.size() == 3 ? insets[1] : insets.size() == 2 ? insets[0] : insets[0]);
    ClipInset clip{{insets[0], insets[1], insets[2], insets[3]}};
    if (keywords({U"round"})(a)) {
        std::vector<LengthPercentage> radii;
        while (radii.size() < 4)
            if (auto lp = l.lp(a, false)) radii.push_back(*lp);
            else break;
        if (radii.empty()) return std::nullopt;
        while (radii.size() < 4) radii.push_back(radii.size() == 3 ? radii[1] : radii[0]);
        clip.radii = {radii[0], radii[1], radii[2], radii[3]};
    }
    if (!a.at_end()) return std::nullopt;
    return std::optional<ClipInset>(clip);
}

std::vector<Property> build_table() {
    std::vector<Property> t;
    // font-size and color come first: computing other values uses them.
    t.push_back({U"font-size", true, U"medium",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"xx-small", U"x-small", U"small", U"medium", U"large", U"x-large",
                                            U"xx-large", U"xxx-large", U"larger", U"smaller"})(c))
                         return k;
                     return length_percentage(c);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     double parent = c.parent.font_size;
                     if (auto* k = std::get_if<Keyword>(&v)) {
                         // CSS Fonts 4's scale around medium (16px), and
                         // about 1.2 for larger and smaller.
                         static const std::pair<std::u32string_view, double> scale[] = {
                             {U"xx-small", 3.0 / 5}, {U"x-small", 3.0 / 4}, {U"small", 8.0 / 9},
                             {U"medium", 1}, {U"large", 6.0 / 5}, {U"x-large", 3.0 / 2},
                             {U"xx-large", 2}, {U"xxx-large", 3}};
                         if (k->name == U"larger") s.font_size = parent * 1.2;
                         else if (k->name == U"smaller") s.font_size = parent / 1.2;
                         for (auto [name, factor] : scale)
                             if (k->name == name) s.font_size = 16 * factor;
                     } else if (auto* p = std::get_if<Percentage>(&v)) {
                         s.font_size = parent * p->value / 100;
                     } else if (auto* m = std::get_if<Math>(&v)) {
                         s.font_size = std::get<Px>(computed_math(*m, parent, c, parent)).v;
                     } else {
                         // An em here is the parent's font size.
                         s.font_size = to_px(std::get<Length>(v), parent, c);
                     }
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.font_size = p.font_size; }});
    t.push_back({U"color", true, U"canvastext",
                 [](Cursor& c) { return colour(c); },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     s.color = std::holds_alternative<Keyword>(v) ? c.parent.color : to_colour(v, s);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.color = p.color; }});

    t.push_back({U"display", false, U"inline",
                 keywords({U"none", U"block", U"inline", U"inline-block", U"list-item", U"flex", U"inline-flex",
                           U"flow-root", U"grid", U"inline-grid", U"table", U"inline-table", U"table-row-group",
                           U"table-header-group", U"table-footer-group", U"table-row", U"table-cell",
                           U"table-column-group", U"table-column", U"table-caption"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     static const std::pair<std::u32string_view, Display> displays[] = {
                         {U"none", Display::None}, {U"inline", Display::Inline},
                         {U"inline-block", Display::InlineBlock}, {U"list-item", Display::ListItem},
                         {U"flex", Display::Flex}, {U"inline-flex", Display::InlineFlex},
                         {U"grid", Display::Grid}, {U"inline-grid", Display::InlineGrid},
                         {U"flow-root", Display::FlowRoot}, {U"table", Display::Table},
                         {U"inline-table", Display::InlineTable}, {U"table-row-group", Display::TableRowGroup},
                         {U"table-header-group", Display::TableHeaderGroup},
                         {U"table-footer-group", Display::TableFooterGroup}, {U"table-row", Display::TableRow},
                         {U"table-cell", Display::TableCell}, {U"table-column-group", Display::TableColumnGroup},
                         {U"table-column", Display::TableColumn}, {U"table-caption", Display::TableCaption},
                     };
                     s.display = Display::Block;
                     for (auto [name, d] : displays)
                         if (k == name) s.display = d;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.display = p.display; }});

    // cursor: [<url> [<x> <y>]?,]* <keyword>; the images are read past,
    // and the keyword used (CSS Basic User Interface 4 section 5.1.1).
    static const std::u32string_view cursors[] = {
        U"auto", U"default", U"none", U"context-menu", U"help", U"pointer", U"progress", U"wait", U"cell",
        U"crosshair", U"text", U"vertical-text", U"alias", U"copy", U"move", U"no-drop", U"not-allowed", U"grab",
        U"grabbing", U"e-resize", U"n-resize", U"ne-resize", U"nw-resize", U"s-resize", U"se-resize", U"sw-resize",
        U"w-resize", U"ew-resize", U"ns-resize", U"nesw-resize", U"nwse-resize", U"col-resize", U"row-resize",
        U"all-scroll", U"zoom-in", U"zoom-out"};
    t.push_back({U"cursor", true, U"auto",
                 [](Cursor& c) -> std::optional<Specified> {
                     for (;;) {
                         const ComponentValue* v = c.peek();
                         bool image = v && (v->is(T::Url) || (v->function() && lowered(v->function()->name) == U"url"));
                         if (!image) break;
                         c.next();
                         if (number(c, true)) {
                             if (!number(c, true)) return std::nullopt;
                         }
                         const ComponentValue* comma = c.next();
                         if (!comma || !comma->is(T::Comma)) return std::nullopt;
                     }
                     const ComponentValue* v = c.peek();
                     if (!v || !v->is(T::Ident)) return std::nullopt;
                     std::u32string k = lowered(v->token()->value);
                     if (std::find(std::begin(cursors), std::end(cursors), k) == std::end(cursors)) return std::nullopt;
                     c.next();
                     return Keyword{k};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     for (size_t i = 0; i < std::size(cursors); i++)
                         if (cursors[i] == k) s.cursor = static_cast<MouseCursor>(i);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.cursor = p.cursor; }});
    // pointer-events: auto or none, as HTML uses it (CSS Basic User
    // Interface 4 section 6.2).
    t.push_back({U"pointer-events", true, U"auto", keywords({U"auto", U"none"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.pointer_events = keyword_of(v) == U"none" ? PointerEvents::None : PointerEvents::Auto;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.pointer_events = p.pointer_events; }});

    // Generated content (CSS Generated Content 3) and counters (CSS Lists
    // 3 section 4), kept as tokens and parsed again when computing.
    t.push_back({U"content", false, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     V values = c.rest();
                     if (!parse_content(values)) return std::nullopt;
                     return Raw{values};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.content = *parse_content(std::get<Raw>(v).values);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.content = p.content; }});
    auto counters = [&](std::u32string name, int fallback, CounterChanges ComputedStyle::*field) {
        t.push_back({name, false, U"none",
                     [fallback](Cursor& c) -> std::optional<Specified> {
                         V values = c.rest();
                         if (!parse_counter_changes(values, fallback)) return std::nullopt;
                         return Raw{values};
                     },
                     [fallback, field](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         s.*field = *parse_counter_changes(std::get<Raw>(v).values, fallback);
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    counters(U"counter-reset", 0, &ComputedStyle::counter_reset);
    counters(U"counter-increment", 1, &ComputedStyle::counter_increment);
    counters(U"counter-set", 0, &ComputedStyle::counter_set);

    // Paint effects, kept as tokens and parsed again when computing,
    // for their lengths and currentcolor.
    auto raw = [&](std::u32string name, bool inherited, std::u32string initial, std::function<bool(const V&)> valid,
                   std::function<void(const V&, ComputedStyle&, Lengths)> set, Copy copy) {
        t.push_back({name, inherited, initial,
                     [valid](Cursor& c) -> std::optional<Specified> {
                         V values = c.rest();
                         if (!valid(values)) return std::nullopt;
                         return Raw{std::move(values)};
                     },
                     [set](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                         set(std::get<Raw>(v).values, s, Lengths{&s, &c});
                     },
                     copy});
    };
    // CSS Animations 1 and CSS Transitions 1: each a comma-separated
    // list, kept as tokens and parsed again when computing.
    auto list = [&]<typename T>(std::u32string name, std::u32string initial,
                                std::function<std::optional<T>(Cursor&)> item, std::vector<T> ComputedStyle::*field) {
        raw(name, false, initial, [item](const V& v) { return item_list<T>(v, item).has_value(); },
            [item, field](const V& v, ComputedStyle& s, Lengths) { s.*field = *item_list<T>(v, item); },
            [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; });
    };
    using Times = std::function<std::optional<double>(Cursor&)>;
    using Easings = std::function<std::optional<EasingFunction>(Cursor&)>;
    using Names = std::function<std::optional<std::u32string>(Cursor&)>;
    list(U"animation-name", U"none", Names(keyframes_name), &ComputedStyle::animation_name);
    list(U"animation-duration", U"0s", Times([](Cursor& c) { return time_ms(c, false); }), &ComputedStyle::animation_duration);
    list(U"animation-timing-function", U"ease", Easings(easing), &ComputedStyle::animation_timing_function);
    list(U"animation-delay", U"0s", Times([](Cursor& c) { return time_ms(c, true); }), &ComputedStyle::animation_delay);
    list(U"animation-iteration-count", U"1", Times(iteration_count), &ComputedStyle::animation_iteration_count);
    list(U"animation-direction", U"normal", std::function<std::optional<AnimationDirection>(Cursor&)>(direction),
         &ComputedStyle::animation_direction);
    list(U"animation-fill-mode", U"none", std::function<std::optional<AnimationFillMode>(Cursor&)>(fill_mode),
         &ComputedStyle::animation_fill_mode);
    list(U"animation-play-state", U"running", std::function<std::optional<bool>(Cursor&)>(play_state_paused),
         &ComputedStyle::animation_paused);
    list(U"transition-property", U"all", Names(transition_property), &ComputedStyle::transition_property);
    list(U"transition-duration", U"0s", Times([](Cursor& c) { return time_ms(c, false); }), &ComputedStyle::transition_duration);
    list(U"transition-timing-function", U"ease", Easings(easing), &ComputedStyle::transition_timing_function);
    list(U"transition-delay", U"0s", Times([](Cursor& c) { return time_ms(c, true); }), &ComputedStyle::transition_delay);
    raw(U"box-shadow", false, U"none", [](const V& v) { return parse_shadows(v, {}).has_value(); },
        [](const V& v, ComputedStyle& s, Lengths l) { s.box_shadow = *parse_shadows(v, l); },
        [](ComputedStyle& s, const ComputedStyle& p) { s.box_shadow = p.box_shadow; });
    raw(U"transform", false, U"none", [](const V& v) { return parse_transform(v, {}).has_value(); },
        [](const V& v, ComputedStyle& s, Lengths l) { s.transform = *parse_transform(v, l); },
        [](ComputedStyle& s, const ComputedStyle& p) { s.transform = p.transform; });
    raw(U"transform-origin", false, U"50% 50%", [](const V& v) { return parse_position(v, {}, false).has_value(); },
        [](const V& v, ComputedStyle& s, Lengths l) {
            auto p = *parse_position(v, l, false);
            s.transform_origin = {p.x, p.y};
        },
        [](ComputedStyle& s, const ComputedStyle& p) { s.transform_origin = p.transform_origin; });
    raw(U"background-image", false, U"none",
        [](const V& v) {
            for (const V& part : split_commas(v)) {
                Cursor c(part);
                const ComponentValue* image = c.next();
                if (!image || !c.at_end() || !parse_image(*image, {})) return false;
            }
            return true;
        },
        [](const V& v, ComputedStyle& s, Lengths l) {
            s.background_image.clear();
            for (const V& part : split_commas(v)) {
                Cursor c(part);
                s.background_image.push_back(*parse_image(*c.next(), l));
            }
        },
        [](ComputedStyle& s, const ComputedStyle& p) { s.background_image = p.background_image; });
    raw(U"background-size", false, U"auto",
        [](const V& v) {
            for (const V& part : split_commas(v))
                if (!parse_size(part, {})) return false;
            return true;
        },
        [](const V& v, ComputedStyle& s, Lengths l) {
            s.background_size.clear();
            for (const V& part : split_commas(v)) s.background_size.push_back(*parse_size(part, l));
        },
        [](ComputedStyle& s, const ComputedStyle& p) { s.background_size = p.background_size; });
    raw(U"background-position", false, U"0% 0%",
        [](const V& v) {
            for (const V& part : split_commas(v))
                if (!parse_position(part, {}, true)) return false;
            return true;
        },
        [](const V& v, ComputedStyle& s, Lengths l) {
            s.background_position.clear();
            for (const V& part : split_commas(v)) s.background_position.push_back(*parse_position(part, l, true));
        },
        [](ComputedStyle& s, const ComputedStyle& p) { s.background_position = p.background_position; });
    raw(U"clip-path", false, U"none", [](const V& v) { return parse_clip_path(v, {}).has_value(); },
        [](const V& v, ComputedStyle& s, Lengths l) { s.clip_path = *parse_clip_path(v, l); },
        [](ComputedStyle& s, const ComputedStyle& p) { s.clip_path = p.clip_path; });

    // Text (CSS Text 3 section 7.2, CSS Text Decoration 4 section 2.5).
    t.push_back({U"letter-spacing", true, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"normal"})(c)) return k;
                     return length_percentage(c, true, false);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     s.letter_spacing = std::holds_alternative<Keyword>(v) ? 0 : length_px(v, s.font_size, c);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.letter_spacing = p.letter_spacing; }});
    t.push_back({U"text-underline-offset", true, U"auto", lp_or({U"auto"}, true),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     // A percentage is of 1em.
                     if (std::holds_alternative<Keyword>(v)) s.text_underline_offset.reset();
                     else s.text_underline_offset = resolve_lp(to_lp(v, s, c), s.font_size);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.text_underline_offset = p.text_underline_offset; }});
    // font-variant-numeric (CSS Fonts 4 section 6.7): normal, or one of
    // each group.
    t.push_back({U"font-variant-numeric", true, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (keywords({U"normal"})(c)) return Number{0};
                     static const std::pair<std::u32string_view, unsigned> words[] = {
                         {U"lining-nums", kLiningNums}, {U"oldstyle-nums", kOldstyleNums},
                         {U"proportional-nums", kProportionalNums}, {U"tabular-nums", kTabularNums},
                         {U"diagonal-fractions", kDiagonalFractions}, {U"stacked-fractions", kStackedFractions},
                         {U"ordinal", kOrdinal}, {U"slashed-zero", kSlashedZero}};
                     static const unsigned groups[] = {kLiningNums | kOldstyleNums, kProportionalNums | kTabularNums,
                                                       kDiagonalFractions | kStackedFractions, kOrdinal, kSlashedZero};
                     unsigned bits = 0;
                     while (const ComponentValue* v = c.peek()) {
                         if (!v->is(T::Ident)) return std::nullopt;
                         unsigned bit = 0;
                         for (auto [w, b] : words)
                             if (lowered(v->token()->value) == w) bit = b;
                         if (!bit) return std::nullopt;
                         for (unsigned g : groups)
                             if ((g & bit) && (bits & g)) return std::nullopt;
                         bits |= bit;
                         c.next();
                     }
                     if (!bits) return std::nullopt;
                     return Number{static_cast<double>(bits)};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.font_variant_numeric = static_cast<unsigned>(std::get<Number>(v).value);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.font_variant_numeric = p.font_variant_numeric; }});

    // Controls (CSS Basic User Interface 4 sections 6.4 and 7.2).
    t.push_back({U"accent-color", true, U"auto",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"auto"})(c)) return k;
                     return colour(c);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     if (auto* k = std::get_if<Keyword>(&v); k && k->name == U"auto") s.accent_color.reset();
                     else s.accent_color = to_colour(v, s);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.accent_color = p.accent_color; }});
    t.push_back({U"appearance", false, U"none",
                 keywords({U"none", U"auto", U"base", U"base-select", U"searchfield", U"textarea", U"checkbox",
                           U"radio", U"menulist", U"listbox", U"meter", U"progress-bar", U"button", U"textfield",
                           U"menulist-button"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     // base and base-select are auto here, the widgets
                     // having no base appearance.
                     s.appearance = keyword_of(v) == U"none" ? Appearance::None : Appearance::Auto;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.appearance = p.appearance; }});

    // SVG's painting (SVG 2 sections 13.2 to 13.5), all inherited: a
    // paint is none, a colour or currentcolor; a url() paint server,
    // which isn't drawn here, is its fallback, or none.
    auto paint = [&](std::u32string name, std::u32string initial, std::optional<Rgba> ComputedStyle::*field) {
        t.push_back({name, true, initial,
                     [](Cursor& c) -> std::optional<Specified> {
                         if (auto k = keywords({U"none", U"context-fill", U"context-stroke"})(c)) return Keyword{U"none"};
                         const ComponentValue* v = c.peek();
                         if (v && (v->is(T::Url) || (v->function() && lowered(v->function()->name) == U"url"))) {
                             c.next();
                             if (c.at_end() || keywords({U"none"})(c)) return Keyword{U"none"};
                             return colour(c);
                         }
                         return colour(c);
                     },
                     [field](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         if (auto* k = std::get_if<Keyword>(&v); k && k->name == U"none") s.*field = std::nullopt;
                         else s.*field = to_colour(v, s);
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    paint(U"fill", U"black", &ComputedStyle::fill);
    paint(U"stroke", U"none", &ComputedStyle::stroke);
    // A length, a percentage (of the viewport's normalised diagonal), or
    // a number of user units.
    t.push_back({U"stroke-width", true, U"1px",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto n = number(c)) return Length{*n, Unit::Px};
                     return length_percentage(c);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) { s.stroke_width = to_lp(v, s, c); },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.stroke_width = p.stroke_width; }});
    auto opacity = [&](std::u32string name, double ComputedStyle::*field) {
        t.push_back({name, true, U"1",
                     [](Cursor& c) -> std::optional<Specified> {
                         if (auto n = number(c, true, PercentAs::Number)) return Number{*n};
                         const ComponentValue* v = c.peek();
                         if (v && v->is(T::Percentage)) {
                             c.next();
                             return Number{v->token()->number / 100};
                         }
                         return std::nullopt;
                     },
                     [field](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         s.*field = std::clamp(std::get<Number>(v).value, 0.0, 1.0);
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    opacity(U"fill-opacity", &ComputedStyle::fill_opacity);
    opacity(U"stroke-opacity", &ComputedStyle::stroke_opacity);

    // Positioning (CSS Positioned Layout 3 section 2 and 3, and CSS 2.1
    // section 9.9.1's z-index).
    t.push_back({U"position", false, U"static", keywords({U"static", U"relative", U"absolute", U"fixed", U"sticky"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.position = k == U"relative" ? Position::Relative : k == U"absolute" ? Position::Absolute
                                : k == U"fixed" ? Position::Fixed : k == U"sticky" ? Position::Sticky
                                                                                  : Position::Static;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.position = p.position; }});
    for (int i = 0; i < 4; i++)
        t.push_back({std::u32string(kSides[i]), false, U"auto", lp_or({U"auto"}, true),
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext& c) { s.inset[i] = to_lpa(v, s, c); },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.inset[i] = p.inset[i]; }});
    t.push_back({U"z-index", false, U"auto",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"auto"})(c)) return k;
                     if (auto n = integer(c)) return Number{*n};
                     return std::nullopt;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     if (auto* n = std::get_if<Number>(&v)) s.z_index = static_cast<int>(n->value);
                     else s.z_index.reset();
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.z_index = p.z_index; }});

    t.push_back({U"background-color", false, U"transparent", [](Cursor& c) { return colour(c); },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.background_color = to_colour(v, s); },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.background_color = p.background_color; }});
    t.push_back({U"opacity", false, U"1",
                 [](Cursor& c) -> std::optional<Specified> {
                     const ComponentValue* v = c.peek();
                     if (v && v->is(T::Percentage)) {
                         c.next();
                         return Number{v->token()->number / 100};
                     }
                     if (auto n = number(c, true, PercentAs::Number)) return Number{*n};
                     return std::nullopt;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.opacity = std::clamp(std::get<Number>(v).value, 0.0, 1.0);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.opacity = p.opacity; }});

    for (int i = 0; i < 4; i++) {
        std::u32string side(kSides[i]);
        t.push_back({U"margin-" + side, false, U"0", lp_or({U"auto"}, true),
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext& c) { s.margin[i] = to_lpa(v, s, c); },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.margin[i] = p.margin[i]; }});
        t.push_back({U"padding-" + side, false, U"0", [](Cursor& c) { return length_percentage(c); },
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext& c) { s.padding[i] = to_lp(v, s, c); },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.padding[i] = p.padding[i]; }});
        t.push_back({U"border-" + side + U"-width", false, U"medium",
                     [](Cursor& c) -> std::optional<Specified> {
                         if (auto k = keywords({U"thin", U"medium", U"thick"})(c)) return k;
                         return length_percentage(c, false, false);
                     },
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                         if (auto* k = std::get_if<Keyword>(&v))
                             s.border_width[i] = k->name == U"thin" ? 1 : k->name == U"medium" ? 3 : 5;
                         else
                             s.border_width[i] = length_px(v, s.font_size, c);
                     },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.border_width[i] = p.border_width[i]; }});
        t.push_back({U"border-" + side + U"-style", false, U"none",
                     keywords({U"none", U"hidden", U"solid", U"dashed", U"dotted", U"double", U"groove", U"ridge",
                               U"inset", U"outset"}),
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         static const std::pair<std::u32string_view, BorderStyle> styles[] = {
                             {U"none", BorderStyle::None}, {U"hidden", BorderStyle::Hidden},
                             {U"solid", BorderStyle::Solid}, {U"dashed", BorderStyle::Dashed},
                             {U"dotted", BorderStyle::Dotted}, {U"double", BorderStyle::Double},
                             {U"groove", BorderStyle::Groove}, {U"ridge", BorderStyle::Ridge},
                             {U"inset", BorderStyle::Inset}, {U"outset", BorderStyle::Outset}};
                         for (auto [name, style] : styles)
                             if (keyword_of(v) == name) s.border_style[i] = style;
                     },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.border_style[i] = p.border_style[i]; }});
        t.push_back({U"border-" + side + U"-color", false, U"currentcolor", [](Cursor& c) { return colour(c); },
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.border_color[i] = to_colour(v, s); },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.border_color[i] = p.border_color[i]; }});
        t.push_back({U"border-" + std::u32string(kCorners[i]) + U"-radius", false, U"0",
                     [](Cursor& c) -> std::optional<Specified> {
                         auto v = length_percentage(c);
                         if (v) length_percentage(c);  // an elliptical corner's second radius, not drawn
                         return v;
                     },
                     [i](const Specified& v, ComputedStyle& s, const ComputeContext& c) { s.border_radius[i] = to_lp(v, s, c); },
                     [i](ComputedStyle& s, const ComputedStyle& p) { s.border_radius[i] = p.border_radius[i]; }});
    }

    auto size = [&](std::u32string name, std::u32string initial, LengthPercentageAuto ComputedStyle::*lpa_field,
                    MaxSize ComputedStyle::*max_field) {
        if (lpa_field) {
            t.push_back({name, false, initial, lp_or({U"auto", U"min-content", U"max-content", U"fit-content"}, false),
                         [lpa_field](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                             s.*lpa_field = to_lpa(v, s, c);
                         },
                         [lpa_field](ComputedStyle& s, const ComputedStyle& p) { s.*lpa_field = p.*lpa_field; }});
        } else {
            t.push_back({name, false, initial, lp_or({U"none", U"min-content", U"max-content", U"fit-content"}, false),
                         [max_field](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                             if (auto* k = std::get_if<Keyword>(&v); k && k->name != U"none")
                                 s.*max_field = std::visit([](auto x) -> MaxSize {
                                     if constexpr (std::is_same_v<decltype(x), Auto>) return None{};
                                     else return x;
                                 }, to_lpa(v, s, c));
                             else if (std::holds_alternative<Keyword>(v)) s.*max_field = None{};
                             else s.*max_field = std::visit([](auto x) -> MaxSize { return x; }, to_lp(v, s, c));
                         },
                         [max_field](ComputedStyle& s, const ComputedStyle& p) { s.*max_field = p.*max_field; }});
        }
    };
    size(U"width", U"auto", &ComputedStyle::width, nullptr);
    size(U"height", U"auto", &ComputedStyle::height, nullptr);
    size(U"min-width", U"auto", &ComputedStyle::min_width, nullptr);
    size(U"min-height", U"auto", &ComputedStyle::min_height, nullptr);
    size(U"max-width", U"none", nullptr, &ComputedStyle::max_width);
    size(U"max-height", U"none", nullptr, &ComputedStyle::max_height);

    t.push_back({U"box-sizing", false, U"content-box", keywords({U"content-box", U"border-box"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.box_sizing = keyword_of(v) == U"border-box" ? BoxSizing::BorderBox : BoxSizing::ContentBox;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.box_sizing = p.box_sizing; }});

    // auto || <ratio>, where a ratio is a number, or two with a slash.
    t.push_back({U"aspect-ratio", false, U"auto",
                 [](Cursor& c) -> std::optional<Specified> {
                     V values = c.rest();
                     if (!parse_aspect_ratio(values)) return std::nullopt;
                     return Raw{values};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.aspect_ratio = *parse_aspect_ratio(std::get<Raw>(v).values);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.aspect_ratio = p.aspect_ratio; }});
    t.push_back({U"object-fit", false, U"fill", keywords({U"fill", U"contain", U"cover", U"none", U"scale-down"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.object_fit = k == U"contain" ? ObjectFit::Contain : k == U"cover" ? ObjectFit::Cover
                                  : k == U"none" ? ObjectFit::None : k == U"scale-down" ? ObjectFit::ScaleDown
                                                                                         : ObjectFit::Fill;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.object_fit = p.object_fit; }});

    t.push_back({U"font-family", true, U"serif",
                 [](Cursor& c) -> std::optional<Specified> {
                     static const std::u32string_view generics[] = {
                         U"serif", U"sans-serif", U"monospace", U"cursive", U"fantasy", U"system-ui",
                         U"ui-serif", U"ui-sans-serif", U"ui-monospace", U"ui-rounded", U"math", U"emoji",
                         U"fangsong"};
                     Families families;
                     for (;;) {
                         const ComponentValue* v = c.peek();
                         if (!v || !v->token()) return std::nullopt;
                         if (v->is(T::String)) {
                             families.list.push_back({v->token()->value, false});
                             c.next();
                         } else if (v->is(T::Ident)) {
                             // Unquoted names: one or more idents, joined by spaces.
                             std::u32string name;
                             int words = 0;
                             while (c.peek() && c.peek()->is(T::Ident)) {
                                 if (words++) name += U" ";
                                 name += c.next()->token()->value;
                             }
                             std::u32string low = lowered(name);
                             bool generic = words == 1 && std::find(std::begin(generics), std::end(generics), low) !=
                                                              std::end(generics);
                             families.list.push_back({generic ? low : name, generic});
                         } else {
                             return std::nullopt;
                         }
                         if (!c.peek()) return families;
                         if (!c.peek()->is(T::Comma)) return std::nullopt;
                         c.next();
                     }
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.font_family = std::get<Families>(v).list; },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.font_family = p.font_family; }});
    t.push_back({U"font-weight", true, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"normal", U"bold", U"bolder", U"lighter"})(c)) return k;
                     const ComponentValue* v = c.peek();
                     if (v && v->is(T::Number) && v->token()->number >= 1 && v->token()->number <= 1000) {
                         c.next();
                         return Number{v->token()->number};
                     }
                     // A math function's out of range result is clamped.
                     if (v && is_math_function(*v))
                         if (auto n = number(c, true)) return Number{std::clamp(*n, 1.0, 1000.0)};
                     return std::nullopt;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     int parent = c.parent.font_weight;
                     if (auto* n = std::get_if<Number>(&v)) {
                         s.font_weight = static_cast<int>(n->value);
                         return;
                     }
                     auto k = keyword_of(v);
                     // CSS Fonts 4's table for bolder and lighter.
                     if (k == U"normal") s.font_weight = 400;
                     else if (k == U"bold") s.font_weight = 700;
                     else if (k == U"bolder")
                         s.font_weight = parent < 350 ? 400 : parent < 550 ? 700 : parent < 900 ? 900 : parent;
                     else
                         s.font_weight = parent < 100 ? parent : parent < 550 ? 100 : parent < 750 ? 400 : 700;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.font_weight = p.font_weight; }});
    t.push_back({U"font-style", true, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     auto k = keywords({U"normal", U"italic", U"oblique"})(c);
                     if (k && keyword_of(*k) == U"oblique") {
                         if (const ComponentValue* v = c.peek(); v && v->is(T::Dimension)) c.next();
                     }
                     return k;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.italic = keyword_of(v) != U"normal"; },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.italic = p.italic; }});
    t.push_back({U"line-height", true, U"normal",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"normal"})(c)) return k;
                     if (auto n = number(c)) return Number{*n};
                     return length_percentage(c);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     if (std::holds_alternative<Keyword>(v)) s.line_height = LineHeightNormal{};
                     else if (auto* n = std::get_if<Number>(&v)) s.line_height = n->value;
                     else if (auto* p = std::get_if<Percentage>(&v)) s.line_height = Px{s.font_size * p->value / 100};
                     else if (auto* m = std::get_if<Math>(&v)) s.line_height = std::get<Px>(computed_math(*m, s.font_size, c, s.font_size));
                     else s.line_height = Px{to_px(std::get<Length>(v), s.font_size, c)};
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.line_height = p.line_height; }});

    t.push_back({U"text-align", true, U"start",
                 keywords({U"start", U"end", U"left", U"right", U"center", U"justify", U"match-parent"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.text_align = k == U"end" ? TextAlign::End : k == U"left" ? TextAlign::Left
                                  : k == U"right" ? TextAlign::Right : k == U"center" ? TextAlign::Center
                                  : k == U"justify" ? TextAlign::Justify : TextAlign::Start;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.text_align = p.text_align; }});
    t.push_back({U"text-decoration-line", false, U"none",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"none"})(c)) return Number{0};
                     unsigned lines = 0;
                     while (auto k = keywords({U"underline", U"overline", U"line-through", U"blink"})(c)) {
                         auto name = keyword_of(*k);
                         unsigned bit = name == U"underline" ? kUnderline : name == U"overline" ? kOverline
                                      : name == U"line-through" ? kLineThrough : 0;
                         if (lines & bit) return std::nullopt;
                         lines |= bit;
                     }
                     if (!lines) return std::nullopt;
                     return Number{static_cast<double>(lines)};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.text_decoration_line = static_cast<unsigned>(std::get<Number>(v).value);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.text_decoration_line = p.text_decoration_line; }});
    t.push_back({U"text-decoration-color", false, U"currentcolor", [](Cursor& c) { return colour(c); },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.text_decoration_color = to_colour(v, s); },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.text_decoration_color = p.text_decoration_color; }});
    t.push_back({U"white-space", true, U"normal",
                 keywords({U"normal", U"pre", U"nowrap", U"pre-wrap", U"pre-line", U"break-spaces"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.white_space = k == U"pre" ? WhiteSpace::Pre : k == U"nowrap" ? WhiteSpace::Nowrap
                                   : k == U"pre-line" ? WhiteSpace::PreLine
                                   : k == U"normal" ? WhiteSpace::Normal : WhiteSpace::PreWrap;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.white_space = p.white_space; }});
    t.push_back({U"list-style-type", true, U"disc",
                 keywords({U"none", U"disc", U"circle", U"square", U"decimal", U"lower-alpha", U"upper-alpha",
                           U"lower-latin", U"upper-latin", U"lower-roman", U"upper-roman"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     using L = ListStyleType;
                     s.list_style_type = k == U"none" ? L::None : k == U"circle" ? L::Circle
                                       : k == U"square" ? L::Square : k == U"decimal" ? L::Decimal
                                       : k == U"lower-alpha" || k == U"lower-latin" ? L::LowerAlpha
                                       : k == U"upper-alpha" || k == U"upper-latin" ? L::UpperAlpha
                                       : k == U"lower-roman" ? L::LowerRoman
                                       : k == U"upper-roman" ? L::UpperRoman : L::Disc;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.list_style_type = p.list_style_type; }});
    t.push_back({U"list-style-position", true, U"outside", keywords({U"outside", U"inside"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.list_style_position =
                         keyword_of(v) == U"inside" ? ListStylePosition::Inside : ListStylePosition::Outside;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.list_style_position = p.list_style_position; }});

    t.push_back({U"flex-direction", false, U"row", keywords({U"row", U"row-reverse", U"column", U"column-reverse"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.flex_direction = k == U"row-reverse" ? FlexDirection::RowReverse
                                      : k == U"column" ? FlexDirection::Column
                                      : k == U"column-reverse" ? FlexDirection::ColumnReverse : FlexDirection::Row;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.flex_direction = p.flex_direction; }});
    t.push_back({U"flex-wrap", false, U"nowrap", keywords({U"nowrap", U"wrap", U"wrap-reverse"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.flex_wrap = k == U"wrap" ? FlexWrap::Wrap : k == U"wrap-reverse" ? FlexWrap::WrapReverse
                                                                                       : FlexWrap::Nowrap;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.flex_wrap = p.flex_wrap; }});
    t.push_back({U"flex-grow", false, U"0", non_negative_number(),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.flex_grow = std::get<Number>(v).value; },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.flex_grow = p.flex_grow; }});
    t.push_back({U"flex-shrink", false, U"1", non_negative_number(),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.flex_shrink = std::get<Number>(v).value; },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.flex_shrink = p.flex_shrink; }});
    t.push_back({U"flex-basis", false, U"auto", lp_or({U"auto", U"content"}, false),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     if (auto* k = std::get_if<Keyword>(&v))
                         s.flex_basis = k->name == U"content" ? FlexBasis{FlexBasisContent{}} : FlexBasis{Auto{}};
                     else
                         s.flex_basis = std::visit([](auto x) -> FlexBasis { return x; }, to_lp(v, s, c));
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.flex_basis = p.flex_basis; }});
    t.push_back({U"order", false, U"0",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto n = integer(c)) return Number{*n};
                     return std::nullopt;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     s.order = static_cast<int>(std::get<Number>(v).value);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.order = p.order; }});

    auto align = [&](std::u32string name, std::u32string initial, Alignment ComputedStyle::*field,
                     std::initializer_list<std::u32string_view> allowed) {
        Parse kw = keywords(allowed);
        t.push_back({name, false, initial,
                     [kw](Cursor& c) -> std::optional<Specified> {
                         // "first baseline" is baseline; "safe" and "unsafe" are accepted and ignored.
                         keywords({U"first", U"safe", U"unsafe"})(c);
                         return kw(c);
                     },
                     [field](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         s.*field = alignment_of(keyword_of(v));
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    align(U"justify-content", U"normal", &ComputedStyle::justify_content,
          {U"normal", U"flex-start", U"flex-end", U"center", U"space-between", U"space-around", U"space-evenly",
           U"start", U"end", U"left", U"right", U"stretch"});
    align(U"align-items", U"normal", &ComputedStyle::align_items,
          {U"normal", U"stretch", U"baseline", U"center", U"flex-start", U"flex-end", U"start", U"end",
           U"self-start", U"self-end"});
    align(U"align-self", U"auto", &ComputedStyle::align_self,
          {U"auto", U"normal", U"stretch", U"baseline", U"center", U"flex-start", U"flex-end", U"start", U"end",
           U"self-start", U"self-end"});
    align(U"align-content", U"normal", &ComputedStyle::align_content,
          {U"normal", U"stretch", U"baseline", U"center", U"flex-start", U"flex-end", U"start", U"end",
           U"space-between", U"space-around", U"space-evenly"});

    auto gap = [&](std::u32string name, std::optional<LengthPercentage> ComputedStyle::*field) {
        t.push_back({name, false, U"normal", lp_or({U"normal"}, false),
                     [field](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                         if (std::holds_alternative<Keyword>(v))
                             s.*field = std::nullopt;
                         else
                             s.*field = to_lp(v, s, c);
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    gap(U"row-gap", &ComputedStyle::row_gap);
    gap(U"column-gap", &ComputedStyle::column_gap);

    align(U"justify-items", U"normal", &ComputedStyle::justify_items,
          {U"normal", U"stretch", U"baseline", U"center", U"start", U"end", U"self-start", U"self-end",
           U"flex-start", U"flex-end", U"left", U"right", U"legacy"});
    align(U"justify-self", U"auto", &ComputedStyle::justify_self,
          {U"auto", U"normal", U"stretch", U"baseline", U"center", U"start", U"end", U"self-start", U"self-end",
           U"flex-start", U"flex-end", U"left", U"right"});

    // Tables (CSS Tables 3 section 3.5, 5.2).
    auto keyword_property = [&](std::u32string name, bool inherited, std::u32string initial,
                                std::initializer_list<std::u32string_view> words,
                                std::function<void(ComputedStyle&, const std::u32string&)> set, Copy copy) {
        t.push_back({name, inherited, initial, keywords(words),
                     [set](const Specified& v, ComputedStyle& s, const ComputeContext&) { set(s, keyword_of(v)); },
                     copy});
    };
    keyword_property(U"table-layout", false, U"auto", {U"auto", U"fixed"},
                     [](ComputedStyle& s, const std::u32string& k) {
                         s.table_layout = k == U"fixed" ? TableLayout::Fixed : TableLayout::Auto;
                     },
                     [](ComputedStyle& s, const ComputedStyle& p) { s.table_layout = p.table_layout; });
    keyword_property(U"border-collapse", true, U"separate", {U"separate", U"collapse"},
                     [](ComputedStyle& s, const std::u32string& k) {
                         s.border_collapse = k == U"collapse" ? BorderCollapse::Collapse : BorderCollapse::Separate;
                     },
                     [](ComputedStyle& s, const ComputedStyle& p) { s.border_collapse = p.border_collapse; });
    keyword_property(U"caption-side", true, U"top", {U"top", U"bottom"},
                     [](ComputedStyle& s, const std::u32string& k) {
                         s.caption_side = k == U"bottom" ? CaptionSide::Bottom : CaptionSide::Top;
                     },
                     [](ComputedStyle& s, const ComputedStyle& p) { s.caption_side = p.caption_side; });
    keyword_property(U"empty-cells", true, U"show", {U"show", U"hide"},
                     [](ComputedStyle& s, const std::u32string& k) {
                         s.empty_cells = k == U"hide" ? EmptyCells::Hide : EmptyCells::Show;
                     },
                     [](ComputedStyle& s, const ComputedStyle& p) { s.empty_cells = p.empty_cells; });
    // One or two lengths, horizontal then vertical, kept as a Raw pair.
    t.push_back({U"border-spacing", true, U"0",
                 [](Cursor& c) -> std::optional<Specified> {
                     V values = c.rest();
                     Cursor inner(values);
                     int count = 0;
                     while (!inner.at_end()) {
                         auto v = length_percentage(inner, false, false);
                         if (!v || ++count > 2) return std::nullopt;
                     }
                     if (count == 0) return std::nullopt;
                     return Raw{values};
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     const V& values = std::get<Raw>(v).values;
                     Cursor inner(values);
                     std::vector<double> px;
                     while (auto l = length_percentage(inner, false, false)) px.push_back(length_px(*l, s.font_size, c));
                     s.border_spacing_horizontal = px[0];
                     s.border_spacing_vertical = px.size() > 1 ? px[1] : px[0];
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) {
                     s.border_spacing_horizontal = p.border_spacing_horizontal;
                     s.border_spacing_vertical = p.border_spacing_vertical;
                 }});
    // vertical-align's whole grammar, so no value is dropped; only what
    // cells use is kept.
    t.push_back({U"vertical-align", false, U"baseline",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (auto k = keywords({U"baseline", U"sub", U"super", U"text-top", U"text-bottom", U"middle",
                                            U"top", U"bottom"})(c))
                         return k;
                     if (length_percentage(c, true)) return Keyword{U"baseline"};
                     return std::nullopt;
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     auto k = keyword_of(v);
                     s.vertical_align = k == U"top" ? VerticalAlign::Top : k == U"middle" ? VerticalAlign::Middle
                                      : k == U"bottom" ? VerticalAlign::Bottom : VerticalAlign::Baseline;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.vertical_align = p.vertical_align; }});

    // Outlines (CSS Basic User Interface 4, section 3).
    t.push_back({U"outline-style", false, U"none",
                 keywords({U"none", U"auto", U"solid", U"dashed", U"dotted", U"double", U"groove", U"ridge", U"inset",
                           U"outset"}),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                     static const std::pair<std::u32string_view, OutlineStyle> styles[] = {
                         {U"none", OutlineStyle::None},     {U"auto", OutlineStyle::Auto},
                         {U"solid", OutlineStyle::Solid},   {U"dashed", OutlineStyle::Dashed},
                         {U"dotted", OutlineStyle::Dotted}, {U"double", OutlineStyle::Double},
                         {U"groove", OutlineStyle::Groove}, {U"ridge", OutlineStyle::Ridge},
                         {U"inset", OutlineStyle::Inset},   {U"outset", OutlineStyle::Outset}};
                     for (auto [name, style] : styles)
                         if (keyword_of(v) == name) s.outline_style = style;
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.outline_style = p.outline_style; }});
    t.push_back({U"outline-width", false, U"medium", prop_parse(t, U"border-top-width"),
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     if (auto* k = std::get_if<Keyword>(&v))
                         s.outline_width = k->name == U"thin" ? 1 : k->name == U"medium" ? 3 : 5;
                     else
                         s.outline_width = length_px(v, s.font_size, c);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.outline_width = p.outline_width; }});
    // auto and invert, which browsers draw as the current colour.
    t.push_back({U"outline-color", false, U"auto",
                 [](Cursor& c) -> std::optional<Specified> {
                     if (keywords({U"auto", U"invert"})(c)) return Keyword{U"currentcolor"};
                     return colour(c);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext&) { s.outline_color = to_colour(v, s); },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.outline_color = p.outline_color; }});
    t.push_back({U"outline-offset", false, U"0",
                 [](Cursor& c) -> std::optional<Specified> {
                     return length_percentage(c, true, false);
                 },
                 [](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                     s.outline_offset = length_px(v, s.font_size, c);
                 },
                 [](ComputedStyle& s, const ComputedStyle& p) { s.outline_offset = p.outline_offset; }});

    // Overflow (CSS Overflow 3): either axis not visible clips both.
    auto overflow = [&](std::u32string name, Overflow ComputedStyle::*field) {
        t.push_back({name, false, U"visible", keywords({U"visible", U"hidden", U"clip", U"scroll", U"auto"}),
                     [field](const Specified& v, ComputedStyle& s, const ComputeContext&) {
                         auto k = keyword_of(v);
                         s.*field = k == U"hidden" ? Overflow::Hidden : k == U"clip" ? Overflow::Clip
                                  : k == U"scroll" ? Overflow::Scroll : k == U"auto" ? Overflow::Auto
                                                                      : Overflow::Visible;
                     },
                     [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; }});
    };
    overflow(U"overflow-x", &ComputedStyle::overflow_x);
    overflow(U"overflow-y", &ComputedStyle::overflow_y);

    keyword_property(U"-webkit-text-security", true, U"none", {U"none", U"disc", U"circle", U"square"},
                     [](ComputedStyle& s, const std::u32string& k) {
                         s.text_security = k == U"disc" ? TextSecurity::Disc : k == U"circle" ? TextSecurity::Circle
                                         : k == U"square" ? TextSecurity::Square : TextSecurity::None;
                     },
                     [](ComputedStyle& s, const ComputedStyle& p) { s.text_security = p.text_security; });

    // The grid properties, kept as tokens until computing (see Raw).
    auto grid = [&](std::u32string name, std::u32string initial,
                    std::function<bool(const V&, const LengthResolver&)> valid,
                    std::function<void(const V&, ComputedStyle&, const LengthResolver&)> set, Copy copy) {
        t.push_back({name, false, initial,
                     [valid](Cursor& c) -> std::optional<Specified> {
                         V values = c.rest();
                         if (!valid(values, resolver_for_checking())) return std::nullopt;
                         return Raw{std::move(values)};
                     },
                     [set](const Specified& v, ComputedStyle& s, const ComputeContext& c) {
                         set(std::get<Raw>(v).values, s, resolver_for(s, c));
                     },
                     copy});
    };
    auto track_list = [&](std::u32string name, TrackList ComputedStyle::*field) {
        grid(name, U"none", [](const V& v, const LengthResolver& r) { return parse_track_list(v, r).has_value(); },
             [field](const V& v, ComputedStyle& s, const LengthResolver& r) { s.*field = *parse_track_list(v, r); },
             [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; });
    };
    track_list(U"grid-template-columns", &ComputedStyle::grid_template_columns);
    track_list(U"grid-template-rows", &ComputedStyle::grid_template_rows);
    grid(U"grid-template-areas", U"none", [](const V& v, const LengthResolver&) { return parse_grid_areas(v).has_value(); },
         [](const V& v, ComputedStyle& s, const LengthResolver&) { s.grid_template_areas = *parse_grid_areas(v); },
         [](ComputedStyle& s, const ComputedStyle& p) { s.grid_template_areas = p.grid_template_areas; });
    auto auto_tracks = [&](std::u32string name, std::vector<TrackSize> ComputedStyle::*field) {
        grid(name, U"auto", [](const V& v, const LengthResolver& r) { return parse_track_sizes(v, r).has_value(); },
             [field](const V& v, ComputedStyle& s, const LengthResolver& r) { s.*field = *parse_track_sizes(v, r); },
             [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; });
    };
    auto_tracks(U"grid-auto-columns", &ComputedStyle::grid_auto_columns);
    auto_tracks(U"grid-auto-rows", &ComputedStyle::grid_auto_rows);
    grid(U"grid-auto-flow", U"row", [](const V& v, const LengthResolver&) { return parse_auto_flow(v).has_value(); },
         [](const V& v, ComputedStyle& s, const LengthResolver&) {
             std::tie(s.grid_auto_flow_column, s.grid_auto_flow_dense) = *parse_auto_flow(v);
         },
         [](ComputedStyle& s, const ComputedStyle& p) {
             s.grid_auto_flow_column = p.grid_auto_flow_column;
             s.grid_auto_flow_dense = p.grid_auto_flow_dense;
         });
    auto line = [&](std::u32string name, GridLine ComputedStyle::*field) {
        grid(name, U"auto", [](const V& v, const LengthResolver&) { return parse_grid_line(v).has_value(); },
             [field](const V& v, ComputedStyle& s, const LengthResolver&) { s.*field = *parse_grid_line(v); },
             [field](ComputedStyle& s, const ComputedStyle& p) { s.*field = p.*field; });
    };
    line(U"grid-row-start", &ComputedStyle::grid_row_start);
    line(U"grid-row-end", &ComputedStyle::grid_row_end);
    line(U"grid-column-start", &ComputedStyle::grid_column_start);
    line(U"grid-column-end", &ComputedStyle::grid_column_end);
    return t;
}

const std::vector<Property>& table() {
    static const std::vector<Property> t = build_table();
    return t;
}

const std::unordered_map<std::u32string, PropertyId>& ids() {
    static const auto map = [] {
        std::unordered_map<std::u32string, PropertyId> m;
        for (size_t i = 0; i < table().size(); i++) m[table()[i].name] = static_cast<PropertyId>(i);
        return m;
    }();
    return map;
}

PropertyId id(std::u32string_view name) { return ids().at(std::u32string(name)); }

// ---- Shorthands ----------------------------------------------------------

using Longhands = std::vector<std::pair<PropertyId, Specified>>;
using ExpandFn = std::function<std::optional<Longhands>(Cursor&)>;

struct Shorthand {
    std::vector<PropertyId> longhands;
    ExpandFn expand;
};

// One to four values for top, right, bottom and left, as margin and
// padding take them.
ExpandFn four_sides(std::vector<std::u32string> names, Parse parse) {
    return [names, parse](Cursor& c) -> std::optional<Longhands> {
        std::vector<Specified> values;
        while (values.size() < 4) {
            auto v = parse(c);
            if (!v) break;
            values.push_back(*v);
        }
        if (values.empty()) return std::nullopt;
        if (values.size() == 1) values = {values[0], values[0], values[0], values[0]};
        else if (values.size() == 2) values = {values[0], values[1], values[0], values[1]};
        else if (values.size() == 3) values = {values[0], values[1], values[2], values[1]};
        Longhands out;
        for (int i = 0; i < 4; i++) out.push_back({id(names[i]), values[i]});
        return out;
    };
}

std::vector<std::u32string> side_names(std::u32string_view prefix, std::u32string_view suffix) {
    std::vector<std::u32string> out;
    for (auto side : kSides) out.push_back(std::u32string(prefix) + std::u32string(side) + std::u32string(suffix));
    return out;
}

const Property& prop(std::u32string_view name) { return table()[id(name)]; }

// width || style || color, each optional but one required; those left
// out are set to their initial values, as shorthands do.
std::optional<std::array<Specified, 3>> border_side(Cursor& c) {
    std::optional<Specified> width, style, colour_value;
    for (;;) {
        if (!width) {
            if ((width = prop(U"border-top-width").parse(c))) continue;
        }
        if (!style) {
            if ((style = prop(U"border-top-style").parse(c))) continue;
        }
        if (!colour_value) {
            if ((colour_value = colour(c))) continue;
        }
        break;
    }
    if (!width && !style && !colour_value) return std::nullopt;
    return std::array<Specified, 3>{width ? *width : Keyword{U"medium"}, style ? *style : Keyword{U"none"},
                                    colour_value ? *colour_value : Keyword{U"currentcolor"}};
}

Token make_ident(std::u32string name) {
    Token t;
    t.type = T::Ident;
    t.value = std::move(name);
    return t;
}
V ident(std::u32string name) { return V{ComponentValue{make_ident(std::move(name))}}; }

// grid-template (section 7.4): none; rows / columns; or rows of area
// strings, each with its line names and size, then / columns.
std::optional<Longhands> grid_template(const V& values) {
    auto check = resolver_for_checking();
    std::vector<const ComponentValue*> items;
    for (const auto& v : values)
        if (!v.is_whitespace()) items.push_back(&v);
    if (items.size() == 1 && items[0]->token() && items[0]->token()->is_ident(U"none"))
        return Longhands{{id(U"grid-template-rows"), Raw{ident(U"none")}},
                         {id(U"grid-template-columns"), Raw{ident(U"none")}},
                         {id(U"grid-template-areas"), Raw{ident(U"none")}}};
    auto parts = split_at_slashes(values);
    bool has_strings = std::any_of(values.begin(), values.end(), [](const auto& v) { return v.is(T::String); });
    if (!has_strings) {
        if (parts.size() != 2 || !parse_track_list(parts[0], check) || !parse_track_list(parts[1], check))
            return std::nullopt;
        return Longhands{{id(U"grid-template-rows"), Raw{parts[0]}},
                         {id(U"grid-template-columns"), Raw{parts[1]}},
                         {id(U"grid-template-areas"), Raw{ident(U"none")}}};
    }
    if (parts.size() > 2) return std::nullopt;
    // Each string is a row: names before it, its size after (auto if
    // none), then names after.
    V rows, areas;
    bool size_seen = true, names_after = false;
    for (const auto& v : parts[0]) {
        if (v.is_whitespace()) continue;
        if (v.is(T::String)) {
            if (!size_seen) rows.push_back({make_ident(U"auto")});
            areas.push_back(v);
            size_seen = false;
            names_after = false;
        } else if (v.block() && v.block()->open == T::LeftSquare) {
            if (areas.empty() && names_after) return std::nullopt;
            if (!areas.empty() && !size_seen) {
                rows.push_back({make_ident(U"auto")});
                size_seen = true;
            }
            rows.push_back(v);
            names_after = true;
        } else {
            if (size_seen || areas.empty()) return std::nullopt;
            rows.push_back(v);
            size_seen = true;
        }
    }
    if (!size_seen) rows.push_back({make_ident(U"auto")});
    V columns = parts.size() == 2 ? parts[1] : ident(U"none");
    // The columns can't use repeat(), so they line up with the strings.
    for (const auto& v : columns)
        if (v.function()) {
            std::u32string name = v.function()->name;
            for (char32_t& c : name) c = lower(c);
            if (name == U"repeat") return std::nullopt;
        }
    if (!parse_grid_areas(areas) || !parse_track_list(rows, check) || !parse_track_list(columns, check))
        return std::nullopt;
    for (const auto& v : rows)
        if (v.function() && lowered(v.function()->name) == U"repeat") return std::nullopt;
    return Longhands{{id(U"grid-template-rows"), Raw{rows}},
                     {id(U"grid-template-columns"), Raw{columns}},
                     {id(U"grid-template-areas"), Raw{areas}}};
}

const std::unordered_map<std::u32string, Shorthand>& shorthands() {
    static const auto map = [] {
        std::unordered_map<std::u32string, Shorthand> m;
        auto ids_of = [](const std::vector<std::u32string>& names) {
            std::vector<PropertyId> out;
            for (const auto& n : names) out.push_back(id(n));
            return out;
        };
        auto add_four = [&](std::u32string name, std::vector<std::u32string> names) {
            m[name] = {ids_of(names), four_sides(names, prop(names[0]).parse)};
        };
        add_four(U"margin", side_names(U"margin-", U""));
        add_four(U"padding", side_names(U"padding-", U""));
        // inset sets the physical longhands, as margin does (CSS
        // Positioned Layout 3 section 3.2).
        add_four(U"inset", {U"top", U"right", U"bottom", U"left"});
        add_four(U"border-width", side_names(U"border-", U"-width"));
        add_four(U"border-style", side_names(U"border-", U"-style"));
        add_four(U"border-color", side_names(U"border-", U"-color"));
        std::vector<std::u32string> corners;
        for (auto corner : kCorners) corners.push_back(U"border-" + std::u32string(corner) + U"-radius");
        m[U"border-radius"] = {ids_of(corners), [corners](Cursor& c) -> std::optional<Longhands> {
                                   auto out = four_sides(corners, [](Cursor& c) { return length_percentage(c); })(c);
                                   // The vertical radii after a slash aren't drawn.
                                   if (out && c.peek() && c.peek()->token() && c.peek()->token()->is_delim('/')) {
                                       c.next();
                                       while (length_percentage(c)) {
                                       }
                                   }
                                   return out;
                               }};

        for (int i = 0; i < 4; i++) {
            std::u32string side(kSides[i]);
            std::vector<std::u32string> names = {U"border-" + side + U"-width", U"border-" + side + U"-style",
                                                 U"border-" + side + U"-color"};
            m[U"border-" + side] = {ids_of(names), [names](Cursor& c) -> std::optional<Longhands> {
                                         auto parts = border_side(c);
                                         if (!parts) return std::nullopt;
                                         return Longhands{{id(names[0]), (*parts)[0]}, {id(names[1]), (*parts)[1]},
                                                          {id(names[2]), (*parts)[2]}};
                                     }};
        }
        std::vector<std::u32string> all_border;
        for (auto side : kSides)
            for (auto part : {U"-width", U"-style", U"-color"})
                all_border.push_back(U"border-" + std::u32string(side) + part);
        m[U"border"] = {ids_of(all_border), [](Cursor& c) -> std::optional<Longhands> {
                            auto parts = border_side(c);
                            if (!parts) return std::nullopt;
                            Longhands out;
                            for (auto side : kSides) {
                                std::u32string s(side);
                                out.push_back({id(U"border-" + s + U"-width"), (*parts)[0]});
                                out.push_back({id(U"border-" + s + U"-style"), (*parts)[1]});
                                out.push_back({id(U"border-" + s + U"-color"), (*parts)[2]});
                            }
                            return out;
                        }};

        // animation and transition (CSS Animations 1 section 4.9, CSS
        // Transitions 1 section 2.5): each item's parts in any order, the
        // first time its duration and the second its delay; a keyword
        // another part takes isn't a name. Each longhand gets its part
        // of each item, or its initial value.
        auto items = [](Cursor& c, const std::vector<std::u32string>& names,
                        const std::vector<std::u32string_view>& initials,
                        const std::function<int(Cursor&, std::vector<bool>&)>& part) -> std::optional<Longhands> {
            static const V comma = parse_component_values(U",");
            std::vector<V> lists(names.size());
            auto parts = split_commas(c.rest());
            for (const V& item : parts) {
                Cursor i(item);
                std::vector<V> got(names.size());
                std::vector<bool> seen(names.size(), false);
                while (!i.at_end()) {
                    size_t from = i.save();
                    int which = part(i, seen);
                    if (which < 0) return std::nullopt;
                    seen[which] = true;
                    got[which] = V(item.begin() + from, item.begin() + i.save());
                }
                for (size_t n = 0; n < names.size(); n++) {
                    if (!lists[n].empty()) lists[n].push_back(comma[0]);
                    V value = seen[n] ? got[n] : parse_component_values(initials[n]);
                    lists[n].insert(lists[n].end(), value.begin(), value.end());
                }
            }
            Longhands out;
            for (size_t n = 0; n < names.size(); n++) out.push_back({id(names[n]), Raw{lists[n]}});
            return out;
        };
        {
            std::vector<std::u32string> names{U"animation-duration", U"animation-timing-function", U"animation-delay",
                                              U"animation-iteration-count", U"animation-direction",
                                              U"animation-fill-mode", U"animation-play-state", U"animation-name"};
            m[U"animation"] = {ids_of(names), [=](Cursor& c) {
                return items(c, names, {U"0s", U"ease", U"0s", U"1", U"normal", U"none", U"running", U"none"},
                             [](Cursor& i, std::vector<bool>& seen) -> int {
                                 if (!seen[0] || !seen[2]) {
                                     if (time_ms(i, !seen[0] ? false : true)) return !seen[0] ? 0 : 2;
                                     // A negative first time is no duration.
                                     if (!seen[0] && !seen[2] && time_ms(i, true)) return -1;
                                 }
                                 if (!seen[1] && easing(i)) return 1;
                                 if (!seen[3] && iteration_count(i)) return 3;
                                 if (!seen[4] && direction(i)) return 4;
                                 if (!seen[5] && fill_mode(i)) return 5;
                                 if (!seen[6] && play_state_paused(i)) return 6;
                                 if (!seen[7] && keyframes_name(i)) return 7;
                                 return -1;
                             });
            }};
        }
        {
            std::vector<std::u32string> names{U"transition-property", U"transition-duration",
                                              U"transition-timing-function", U"transition-delay"};
            m[U"transition"] = {ids_of(names), [=](Cursor& c) -> std::optional<Longhands> {
                auto out = items(c, names, {U"all", U"0s", U"ease", U"0s"}, [](Cursor& i, std::vector<bool>& seen) -> int {
                    if (!seen[1] || !seen[3]) {
                        if (time_ms(i, !seen[1] ? false : true)) return !seen[1] ? 1 : 3;
                        if (!seen[1] && !seen[3] && time_ms(i, true)) return -1;
                    }
                    if (!seen[2] && easing(i)) return 2;
                    if (!seen[0] && transition_property(i)) return 0;
                    return -1;
                });
                // none only as the one item.
                if (out) {
                    const auto& props = std::get<Raw>(out->front().second).values;
                    auto list = item_list<std::u32string>(props, transition_property);
                    if (list && list->size() > 1 && std::count(list->begin(), list->end(), U"none")) return std::nullopt;
                }
                return out;
            }};
        }
        // background (CSS Backgrounds 3 section 3.10): layers of an
        // image, a position with perhaps "/ size", and the repeat,
        // attachment and boxes, read past as there's no longhand for
        // them here; the colour in the last layer.
        m[U"background"] = {ids_of({U"background-color", U"background-image", U"background-position", U"background-size"}),
                            [](Cursor& c) -> std::optional<Longhands> {
                                V images, positions, sizes;
                                std::optional<Specified> colour_value;
                                auto parts = split_commas(c.rest());
                                auto comma = [](V& list) {
                                    static const V comma_token = parse_component_values(U",");
                                    if (!list.empty()) list.push_back(comma_token[0]);
                                };
                                auto space = [] {
                                    static const V whitespace = parse_component_values(U" ");
                                    return whitespace[0];
                                };
                                for (size_t layer = 0; layer < parts.size(); layer++) {
                                    Cursor l(parts[layer]);
                                    std::optional<V> image, position, size;
                                    int repeats = 0, attachments = 0, boxes = 0;
                                    while (!l.at_end()) {
                                        const ComponentValue* v = l.peek();
                                        if (!image && parse_image(*v, {})) {
                                            image = V{*l.next()};
                                            continue;
                                        }
                                        if (keywords({U"repeat-x", U"repeat-y", U"repeat", U"space", U"round", U"no-repeat"})(l)) {
                                            if (++repeats > 2) return std::nullopt;
                                            continue;
                                        }
                                        if (keywords({U"scroll", U"fixed", U"local"})(l)) {
                                            if (++attachments > 1) return std::nullopt;
                                            continue;
                                        }
                                        if (keywords({U"border-box", U"padding-box", U"content-box"})(l)) {
                                            if (++boxes > 2) return std::nullopt;
                                            continue;
                                        }
                                        if (layer + 1 == parts.size() && !colour_value)
                                            if ((colour_value = colour(l))) continue;
                                        if (!position) {
                                            // The longest run of position values that parses.
                                            size_t at = l.save();
                                            V run;
                                            while (const ComponentValue* p = l.peek()) {
                                                if (p->token() && p->token()->is_delim('/')) break;
                                                bool word = p->is(T::Ident) && (p->token()->is_ident(U"left") || p->token()->is_ident(U"right") ||
                                                                                p->token()->is_ident(U"top") || p->token()->is_ident(U"bottom") ||
                                                                                p->token()->is_ident(U"center"));
                                                size_t before = l.save();
                                                if (!word && !Lengths{}.lp(l)) {
                                                    l.restore(before);
                                                    break;
                                                }
                                                if (word) l.next();
                                                run.push_back(*p);
                                                run.push_back(space());
                                            }
                                            if (!run.empty() && parse_position(run, {}, true)) {
                                                position = run;
                                                if (l.peek() && l.peek()->token() && l.peek()->token()->is_delim('/')) {
                                                    l.next();
                                                    V size_run;
                                                    for (int i = 0; i < 2 && l.peek(); i++) {
                                                        size_t b = l.save();
                                                        const ComponentValue* p = l.peek();
                                                        if (keywords({U"cover", U"contain", U"auto"})(l) || Lengths{}.lp(l, false)) {
                                                            size_run.push_back(*p);
                                                            size_run.push_back(space());
                                                        } else {
                                                            l.restore(b);
                                                            break;
                                                        }
                                                    }
                                                    if (size_run.empty() || !parse_size(size_run, {})) return std::nullopt;
                                                    size = size_run;
                                                }
                                                continue;
                                            }
                                            l.restore(at);
                                        }
                                        return std::nullopt;
                                    }
                                    comma(images);
                                    comma(positions);
                                    comma(sizes);
                                    // What a layer leaves out is its longhands'
                                    // initial values.
                                    V i = image ? *image : ident(U"none");
                                    V p = position ? *position : parse_component_values(U"0% 0%");
                                    V z = size ? *size : ident(U"auto");
                                    images.insert(images.end(), i.begin(), i.end());
                                    positions.insert(positions.end(), p.begin(), p.end());
                                    sizes.insert(sizes.end(), z.begin(), z.end());
                                }
                                return Longhands{
                                    {id(U"background-color"), colour_value ? *colour_value : ColorValue{Rgba{0, 0, 0, 0}}},
                                    {id(U"background-image"), Raw{images}},
                                    {id(U"background-position"), Raw{positions}},
                                    {id(U"background-size"), Raw{sizes}}};
                            }};

        m[U"font"] = {ids_of({U"font-style", U"font-weight", U"font-size", U"line-height", U"font-family"}),
                      [](Cursor& c) -> std::optional<Longhands> {
                          std::optional<Specified> style, weight;
                          for (int i = 0; i < 4; i++) {
                              if (keywords({U"normal"})(c)) continue;
                              if (!style && (style = prop(U"font-style").parse(c))) continue;
                              if (!weight) {
                                  size_t at = c.save();
                                  const ComponentValue* v = c.peek();
                                  // A number is a weight; a size would be a dimension.
                                  if (v && (v->is(T::Ident) || v->is(T::Number)) &&
                                      (weight = prop(U"font-weight").parse(c)))
                                      continue;
                                  c.restore(at);
                              }
                              if (keywords({U"small-caps", U"condensed", U"expanded", U"semi-condensed",
                                            U"semi-expanded"})(c))
                                  continue;
                              break;
                          }
                          auto size = prop(U"font-size").parse(c);
                          if (!size) return std::nullopt;
                          std::optional<Specified> line_height;
                          if (c.peek() && c.peek()->token() && c.peek()->token()->is_delim('/')) {
                              c.next();
                              line_height = prop(U"line-height").parse(c);
                              if (!line_height) return std::nullopt;
                          }
                          auto family = prop(U"font-family").parse(c);
                          if (!family) return std::nullopt;
                          return Longhands{{id(U"font-style"), style ? *style : Keyword{U"normal"}},
                                           {id(U"font-weight"), weight ? *weight : Keyword{U"normal"}},
                                           {id(U"font-size"), *size},
                                           {id(U"line-height"), line_height ? *line_height : Keyword{U"normal"}},
                                           {id(U"font-family"), *family}};
                      }};

        m[U"list-style"] = {ids_of({U"list-style-type", U"list-style-position"}),
                            [](Cursor& c) -> std::optional<Longhands> {
                                std::optional<Specified> type, position;
                                bool none = false;
                                while (c.peek()) {
                                    if (keywords({U"none"})(c)) {
                                        none = true;
                                        continue;
                                    }
                                    if (!type && (type = prop(U"list-style-type").parse(c))) continue;
                                    if (!position && (position = prop(U"list-style-position").parse(c))) continue;
                                    return std::nullopt;
                                }
                                if (!type && none) type = Keyword{U"none"};
                                return Longhands{{id(U"list-style-type"), type ? *type : Keyword{U"disc"}},
                                                 {id(U"list-style-position"),
                                                  position ? *position : Keyword{U"outside"}}};
                            }};

        m[U"text-decoration"] = {ids_of({U"text-decoration-line", U"text-decoration-color"}),
                                 [](Cursor& c) -> std::optional<Longhands> {
                                     std::optional<Specified> line, colour_value;
                                     bool any = false;
                                     while (c.peek()) {
                                         if (!line && (line = prop(U"text-decoration-line").parse(c))) {
                                             any = true;
                                             continue;
                                         }
                                         if (!colour_value && (colour_value = colour(c))) {
                                             any = true;
                                             continue;
                                         }
                                         // Styles and thicknesses are accepted; lines are drawn solid.
                                         if (keywords({U"solid", U"double", U"dotted", U"dashed", U"wavy",
                                                       U"from-font", U"auto"})(c) ||
                                             length_percentage(c)) {
                                             any = true;
                                             continue;
                                         }
                                         return std::nullopt;
                                     }
                                     if (!any) return std::nullopt;
                                     return Longhands{{id(U"text-decoration-line"), line ? *line : Number{0}},
                                                      {id(U"text-decoration-color"),
                                                       colour_value ? *colour_value : Keyword{U"currentcolor"}}};
                                 }};

        m[U"flex"] = {ids_of({U"flex-grow", U"flex-shrink", U"flex-basis"}),
                      [](Cursor& c) -> std::optional<Longhands> {
                          if (keywords({U"none"})(c))
                              return Longhands{{id(U"flex-grow"), Number{0}},
                                               {id(U"flex-shrink"), Number{0}},
                                               {id(U"flex-basis"), Keyword{U"auto"}}};
                          std::optional<double> grow, shrink;
                          std::optional<Specified> basis;
                          while (c.peek()) {
                              if (!grow) {
                                  if ((grow = number(c))) {
                                      shrink = number(c);
                                      continue;
                                  }
                              }
                              if (!basis && (basis = prop(U"flex-basis").parse(c))) continue;
                              return std::nullopt;
                          }
                          if (!grow && !basis) return std::nullopt;
                          // Flexbox's rule: a basis left out is 0.
                          return Longhands{{id(U"flex-grow"), Number{grow.value_or(1)}},
                                           {id(U"flex-shrink"), Number{shrink.value_or(1)}},
                                           {id(U"flex-basis"), basis ? *basis : Length{0, Unit::Px}}};
                      }};
        m[U"flex-flow"] = {ids_of({U"flex-direction", U"flex-wrap"}), [](Cursor& c) -> std::optional<Longhands> {
                               std::optional<Specified> direction, wrap;
                               while (c.peek()) {
                                   if (!direction && (direction = prop(U"flex-direction").parse(c))) continue;
                                   if (!wrap && (wrap = prop(U"flex-wrap").parse(c))) continue;
                                   return std::nullopt;
                               }
                               if (!direction && !wrap) return std::nullopt;
                               return Longhands{{id(U"flex-direction"), direction ? *direction : Keyword{U"row"}},
                                                {id(U"flex-wrap"), wrap ? *wrap : Keyword{U"nowrap"}}};
                           }};
        // grid-row and grid-column: start / end, an end left out being
        // the start's name if it's only a name, else auto (section 8.4).
        auto lone_name = [](const V& v) {
            auto line = parse_grid_line(v);
            auto* at = line ? std::get_if<GridLineAt>(&*line) : nullptr;
            return at && at->name_only;
        };
        auto line_pair = [&](std::u32string start, std::u32string end) {
            m[U"grid-" + start.substr(0, start.find('-'))] = {
                ids_of({U"grid-" + start, U"grid-" + end}),
                [start, end, lone_name](Cursor& c) -> std::optional<Longhands> {
                    auto parts = split_at_slashes(c.rest());
                    if (parts.size() > 2) return std::nullopt;
                    for (const auto& part : parts)
                        if (!parse_grid_line(part)) return std::nullopt;
                    V second = parts.size() == 2 ? parts[1] : lone_name(parts[0]) ? parts[0] : ident(U"auto");
                    return Longhands{{id(U"grid-" + start), Raw{parts[0]}}, {id(U"grid-" + end), Raw{second}}};
                }};
        };
        line_pair(U"row-start", U"row-end");
        line_pair(U"column-start", U"column-end");
        m[U"grid-area"] = {ids_of({U"grid-row-start", U"grid-column-start", U"grid-row-end", U"grid-column-end"}),
                           [lone_name](Cursor& c) -> std::optional<Longhands> {
                               auto parts = split_at_slashes(c.rest());
                               if (parts.size() > 4) return std::nullopt;
                               for (const auto& part : parts)
                                   if (!parse_grid_line(part)) return std::nullopt;
                               // Each left out copies the one it pairs with if
                               // that's only a name, else is auto.
                               auto copy_or_auto = [&](const V& from) { return lone_name(from) ? from : ident(U"auto"); };
                               while (parts.size() < 4) {
                                   size_t i = parts.size();
                                   parts.push_back(i == 1 ? copy_or_auto(parts[0]) : copy_or_auto(parts[i - 2]));
                               }
                               return Longhands{{id(U"grid-row-start"), Raw{parts[0]}},
                                                {id(U"grid-column-start"), Raw{parts[1]}},
                                                {id(U"grid-row-end"), Raw{parts[2]}},
                                                {id(U"grid-column-end"), Raw{parts[3]}}};
                           }};

        m[U"grid-template"] = {ids_of({U"grid-template-rows", U"grid-template-columns", U"grid-template-areas"}),
                               [](Cursor& c) -> std::optional<Longhands> { return grid_template(c.rest()); }};
        m[U"grid"] = {ids_of({U"grid-template-rows", U"grid-template-columns", U"grid-template-areas",
                              U"grid-auto-rows", U"grid-auto-columns", U"grid-auto-flow"}),
                      [](Cursor& c) -> std::optional<Longhands> {
                          V values = c.rest();
                          auto defaults = [](Longhands out, V rows, V columns, V flow) {
                              out.push_back({id(U"grid-auto-rows"), Raw{rows}});
                              out.push_back({id(U"grid-auto-columns"), Raw{columns}});
                              out.push_back({id(U"grid-auto-flow"), Raw{flow}});
                              return out;
                          };
                          if (auto t = grid_template(values)) return defaults(*t, ident(U"auto"), ident(U"auto"), ident(U"row"));
                          // rows / auto-flow dense? columns?, or auto-flow
                          // dense? rows? / columns (section 7.8).
                          auto parts = split_at_slashes(values);
                          if (parts.size() != 2) return std::nullopt;
                          for (int side = 0; side < 2; side++) {
                              V flow_part = parts[side];
                              bool auto_flow = false, dense = false;
                              V sizes;
                              for (const auto& v : flow_part) {
                                  if (v.token() && v.token()->is_ident(U"auto-flow") && !auto_flow) auto_flow = true;
                                  else if (v.token() && v.token()->is_ident(U"dense") && !dense) dense = true;
                                  else sizes.push_back(v);
                              }
                              if (!auto_flow) continue;
                              bool column = side == 1;
                              V flow = ident(column ? U"column" : U"row");
                              if (dense) flow.push_back({make_ident(U"dense")});
                              V explicit_tracks = parts[1 - side];
                              bool no_sizes = std::all_of(sizes.begin(), sizes.end(), [](const auto& v) { return v.is_whitespace(); });
                              V auto_sizes = no_sizes ? ident(U"auto") : sizes;
                              if (!parse_track_list(explicit_tracks, resolver_for_checking()) ||
                                  !parse_track_sizes(auto_sizes, resolver_for_checking()))
                                  return std::nullopt;
                              Longhands out{{id(column ? U"grid-template-rows" : U"grid-template-columns"), Raw{explicit_tracks}},
                                            {id(column ? U"grid-template-columns" : U"grid-template-rows"), Raw{ident(U"none")}},
                                            {id(U"grid-template-areas"), Raw{ident(U"none")}}};
                              return column ? defaults(out, ident(U"auto"), auto_sizes, flow)
                                            : defaults(out, auto_sizes, ident(U"auto"), flow);
                          }
                          return std::nullopt;
                      }};

        m[U"outline"] = {ids_of({U"outline-color", U"outline-style", U"outline-width"}),
                         [](Cursor& c) -> std::optional<Longhands> {
                             std::optional<Specified> width, style, colour_value;
                             for (;;) {
                                 if (!width && (width = prop(U"outline-width").parse(c))) continue;
                                 if (!style && (style = prop(U"outline-style").parse(c))) continue;
                                 if (!colour_value && (colour_value = prop(U"outline-color").parse(c))) continue;
                                 break;
                             }
                             if (!width && !style && !colour_value) return std::nullopt;
                             return Longhands{
                                 {id(U"outline-color"), colour_value ? *colour_value : Keyword{U"currentcolor"}},
                                 {id(U"outline-style"), style ? *style : Keyword{U"none"}},
                                 {id(U"outline-width"), width ? *width : Keyword{U"medium"}}};
                         }};
        m[U"overflow"] = {ids_of({U"overflow-x", U"overflow-y"}), [](Cursor& c) -> std::optional<Longhands> {
                              auto x = prop(U"overflow-x").parse(c);
                              if (!x) return std::nullopt;
                              auto y = prop(U"overflow-y").parse(c);
                              return Longhands{{id(U"overflow-x"), *x}, {id(U"overflow-y"), y ? *y : *x}};
                          }};

        m[U"gap"] = {ids_of({U"row-gap", U"column-gap"}), [](Cursor& c) -> std::optional<Longhands> {
                         auto row = prop(U"row-gap").parse(c);
                         if (!row) return std::nullopt;
                         auto column = prop(U"column-gap").parse(c);
                         return Longhands{{id(U"row-gap"), *row}, {id(U"column-gap"), column ? *column : *row}};
                     }};
        return m;
    }();
    return map;
}

}  // namespace

std::optional<Rgba> parse_color(const ComponentValue& v) {
    if (const Token* t = v.token()) {
        if (t->is(T::Hash)) return hex_colour(t->value);
        if (!t->is(T::Ident)) return std::nullopt;
        std::u32string name = lowered(t->value);
        if (name == U"transparent") return Rgba{0, 0, 0, 0};
        for (const auto& c : kNamedColours)
            if (c.name == name) return from_rgb(c.rgb);
        for (const auto& c : kSystemColours)
            if (c.name == name) return from_rgb(c.rgb);
        return std::nullopt;
    }
    if (const Function* f = v.function()) {
        std::u32string name = lowered(f->name);
        if (name == U"rgb" || name == U"rgba") return rgb_function(f->value);
        if (name == U"hsl" || name == U"hsla") return hsl_function(f->value);
    }
    return std::nullopt;
}

std::optional<Rgba> parse_color(std::u32string_view text) {
    auto values = parse_component_values(text);
    Cursor c(values);
    const ComponentValue* v = c.next();
    if (!v || !c.at_end()) return std::nullopt;
    return parse_color(*v);
}

std::optional<EasingFunction> parse_easing(const V& value) {
    Cursor c(value);
    auto e = easing(c);
    if (!e || !c.at_end()) return std::nullopt;
    return e;
}

std::vector<PropertyId> longhands_of(std::u32string_view name) {
    std::u32string n = lowered(name);
    if (auto it = ids().find(n); it != ids().end()) return {it->second};
    if (auto it = shorthands().find(n); it != shorthands().end()) return it->second.longhands;
    return {};
}

std::optional<Longhands> parse_property(std::u32string_view name, const V& value) {
    std::u32string n = lowered(name);
    Cursor c(value);
    if (auto it = ids().find(n); it != ids().end()) {
        auto v = table()[it->second].parse(c);
        if (!v || !c.at_end()) return std::nullopt;
        return Longhands{{it->second, *v}};
    }
    if (auto it = shorthands().find(n); it != shorthands().end()) {
        auto v = it->second.expand(c);
        if (!v || !c.at_end()) return std::nullopt;
        return v;
    }
    return std::nullopt;
}

std::optional<FontFaceRule> parse_font_face(const std::vector<Declaration>& declarations) {
    FontFaceRule face;
    bool has_family = false, has_src = false;
    for (const Declaration& d : declarations) {
        std::u32string name = lowered(d.name);
        Cursor c(d.value);
        if (name == U"font-family") {
            // One family name, not a generic one.
            auto f = prop(U"font-family").parse(c);
            if (!f || !c.at_end()) continue;
            const auto& list = std::get<Families>(*f).list;
            if (list.size() != 1 || list[0].generic) continue;
            face.family = list[0].name;
            has_family = true;
        } else if (name == U"src") {
            // url() [format()] [tech()], or local(), comma-separated; an
            // entry in a format it doesn't read, or local(), is skipped
            // (section 4.3).
            std::vector<std::u32string> sources;
            std::vector<V> entries(1);
            for (const auto& v : d.value) {
                if (v.is(T::Comma)) entries.emplace_back();
                else if (!v.is_whitespace()) entries.back().push_back(v);
            }
            for (const V& e : entries) {
                if (e.empty()) continue;
                std::optional<std::u32string> url;
                if (e[0].is(T::Url)) url = e[0].token()->value;
                else if (const Function* f = e[0].function(); f && lowered(f->name) == U"url")
                    for (const auto& a : f->value)
                        if (a.is(T::String)) url = a.token()->value;
                if (!url) continue;
                bool readable = true;
                for (size_t i = 1; i < e.size(); i++) {
                    const Function* f = e[i].function();
                    if (!f) readable = false;
                    else if (lowered(f->name) == U"format") {
                        static const std::u32string_view formats[] = {
                            U"woff2", U"woff", U"truetype", U"opentype", U"woff2-variations", U"woff-variations",
                            U"truetype-variations", U"opentype-variations"};
                        bool known = false;
                        for (const auto& a : f->value)
                            if (a.token() && (a.is(T::String) || a.is(T::Ident)))
                                known = std::find(std::begin(formats), std::end(formats), lowered(a.token()->value)) !=
                                        std::end(formats);
                        readable = readable && known;
                    }
                }
                if (readable) sources.push_back(*url);
            }
            if (sources.empty()) continue;
            face.sources = std::move(sources);
            has_src = true;
        } else if (name == U"font-weight") {
            // auto, or one or two weights, a reversed range swapped.
            if (keywords({U"auto"})(c) && c.at_end()) {
                face.weight.reset();
                continue;
            }
            std::vector<int> weights;
            while (!c.at_end() && weights.size() < 2) {
                if (auto k = keywords({U"normal", U"bold"})(c)) weights.push_back(keyword_of(*k) == U"bold" ? 700 : 400);
                else if (auto n = number(c); n && *n >= 1 && *n <= 1000) weights.push_back(static_cast<int>(*n));
                else break;
            }
            if (weights.empty() || !c.at_end()) continue;
            int a = weights[0], b = weights.size() > 1 ? weights[1] : weights[0];
            face.weight = std::pair{std::min(a, b), std::max(a, b)};
        } else if (name == U"font-style") {
            auto k = keywords({U"auto", U"normal", U"italic", U"oblique"})(c);
            if (!k) continue;
            // An oblique's angles are read past, not used.
            while (c.peek() && c.peek()->is(T::Dimension)) c.next();
            if (!c.at_end()) continue;
            auto w = keyword_of(*k);
            face.style = w == U"italic" ? FontFaceRule::Style::Italic : w == U"oblique" ? FontFaceRule::Style::Oblique
                                                                                       : FontFaceRule::Style::Normal;
        } else if (name == U"font-display") {
            auto k = keywords({U"auto", U"block", U"swap", U"fallback", U"optional"})(c);
            if (!k || !c.at_end()) continue;
            auto w = keyword_of(*k);
            using D = FontFaceRule::Display;
            face.display = w == U"block" ? D::Block : w == U"swap" ? D::Swap : w == U"fallback" ? D::Fallback
                         : w == U"optional" ? D::Optional : D::Auto;
        }
    }
    if (!has_family || !has_src) return std::nullopt;
    return face;
}

double Calc::resolve(double basis) const { return censor(calc_value(*node, basis), non_negative); }

int property_count() { return static_cast<int>(table().size()); }

bool is_inherited(PropertyId id) { return table()[id].inherited; }

std::u32string_view property_name(PropertyId id) { return table()[id].name; }

void apply(PropertyId id, const Specified& value, ComputedStyle& style, const ComputeContext& context) {
    table()[id].apply(value, style, context);
}

void apply_initial(PropertyId id, ComputedStyle& style, const ComputeContext& context) {
    static const std::vector<Specified> initials = [] {
        std::vector<Specified> out;
        for (const auto& p : table()) {
            auto values = parse_component_values(p.initial);
            Cursor c(values);
            out.push_back(*p.parse(c));
        }
        return out;
    }();
    table()[id].apply(initials[id], style, context);
}

void apply_inherited(PropertyId id, ComputedStyle& style, const ComputedStyle& parent) {
    table()[id].copy(style, parent);
}

bool inherited_equal(const ComputedStyle& a, const ComputedStyle& b) {
    if (!(a.custom == b.custom)) return false;
    ComputedStyle x, y;
    for (PropertyId id = 0; id < property_count(); id++) {
        if (!table()[id].inherited) continue;
        table()[id].copy(x, a);
        table()[id].copy(y, b);
    }
    return x == y;
}

}  // namespace css
