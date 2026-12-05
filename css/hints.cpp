// Presentational hints, as the HTML spec's Rendering section maps old
// attributes to CSS, for the ones DESIGN.md lists.

#include "css/hints.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "css/properties.h"

namespace css {

namespace {

bool is_space(char32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }
bool is_digit(char32_t c) { return c >= '0' && c <= '9'; }

std::u32string lowered(std::u32string s) {
    for (char32_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

std::u32string number_text(double n) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%g", n);
    std::u32string out;
    for (char* p = buffer; *p; p++) out += static_cast<char32_t>(*p);
    return out;
}

Declaration declaration(std::u32string name, std::u32string value) {
    return {std::move(name), parse_component_values(value), false};
}

// The HTML spec's rules for parsing non-negative integers: leading
// whitespace, an optional +, then digits, ignoring what follows.
std::optional<int> non_negative_integer(const std::u32string& s) {
    size_t i = 0;
    while (i < s.size() && is_space(s[i])) i++;
    if (i < s.size() && s[i] == '+') i++;
    if (i == s.size() || !is_digit(s[i])) return std::nullopt;
    long value = 0;
    while (i < s.size() && is_digit(s[i]) && value < 1'000'000) value = value * 10 + (s[i++] - '0');
    return static_cast<int>(value);
}

// The rules for parsing dimension values: a number, then % for a
// percentage, else pixels.
std::optional<std::u32string> dimension(const std::u32string& s, bool ignore_zero) {
    size_t i = 0;
    while (i < s.size() && is_space(s[i])) i++;
    size_t start = i;
    while (i < s.size() && (is_digit(s[i]) || s[i] == '.')) i++;
    if (i == start) return std::nullopt;
    std::string digits;
    for (size_t j = start; j < i; j++) digits += static_cast<char>(s[j]);
    double value = std::strtod(digits.c_str(), nullptr);
    if (ignore_zero && value == 0) return std::nullopt;
    bool percent = i < s.size() && s[i] == '%';
    return number_text(value) + (percent ? U"%" : U"px");
}

// A colour attribute: as CSS, or bare hex digits as old pages write
// them. The HTML spec's full legacy colour rules, which make sense of
// almost any string, wait.
std::optional<std::u32string> legacy_colour(const std::u32string& s) {
    if (parse_color(s)) return s;
    std::u32string trimmed = s;
    while (!trimmed.empty() && is_space(trimmed.back())) trimmed.pop_back();
    if ((trimmed.size() == 3 || trimmed.size() == 6) && parse_color(U"#" + trimmed)) return U"#" + trimmed;
    return std::nullopt;
}

const dom::Element* body_of(const dom::Document& document) {
    const dom::Element* html = document.document_element();
    if (!html) return nullptr;
    for (const dom::Node* child : html->children())
        if (const dom::Element* e = child->as_element(); e && e->is_html(U"body")) return e;
    return nullptr;
}

const dom::Element* enclosing_table(const dom::Element& e) {
    for (const dom::Node* n = e.parent(); n; n = n->parent())
        if (const dom::Element* a = n->as_element(); a && a->is_html(U"table")) return a;
    return nullptr;
}

}  // namespace

std::vector<Declaration> presentational_hints(const dom::Element& e) {
    std::vector<Declaration> hints;
    if (e.ns() == dom::Namespace::Svg) {
        // SVG's presentation attributes (SVG 2 section 6.6), at the same
        // level as HTML's hints; a number alone is in pixels.
        for (std::u32string_view name : {U"fill", U"stroke", U"stroke-width", U"fill-opacity", U"stroke-opacity"})
            if (auto v = e.attribute(name)) hints.push_back(declaration(std::u32string(name), *v));
        bool outermost = e.local_name() == U"svg" && !(e.parent() && e.parent()->as_element() &&
                                                       e.parent()->as_element()->ns() == dom::Namespace::Svg);
        if (outermost)
            for (std::u32string_view name : {U"width", U"height"})
                if (auto v = e.attribute(name)) {
                    std::u32string value = *v;
                    bool number = !value.empty() && std::all_of(value.begin(), value.end(), [](char32_t c) {
                        return is_digit(c) || c == '.';
                    });
                    hints.push_back(declaration(std::u32string(name), number ? value + U"px" : value));
                }
        return hints;
    }
    if (e.ns() != dom::Namespace::Html) return hints;
    const std::u32string& n = e.local_name();
    auto attr = [&](std::u32string_view name) { return e.attribute(name); };

    if (n == U"body") {
        // The body's margins default to 8px, which is where pages get
        // their 8px margin from.
        auto first_integer = [&](std::u32string_view a, std::u32string_view b) -> int {
            for (auto name : {a, b})
                if (auto v = attr(name))
                    if (auto i = non_negative_integer(*v)) return *i;
            return 8;
        };
        std::u32string vertical = number_text(first_integer(U"marginheight", U"topmargin")) + U"px";
        std::u32string horizontal = number_text(first_integer(U"marginwidth", U"leftmargin")) + U"px";
        hints.push_back(declaration(U"margin-top", vertical));
        hints.push_back(declaration(U"margin-bottom", vertical));
        hints.push_back(declaration(U"margin-left", horizontal));
        hints.push_back(declaration(U"margin-right", horizontal));
        if (auto v = attr(U"bgcolor"))
            if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"background-color", *c));
        if (auto v = attr(U"text"))
            if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"color", *c));
    }

    if ((n == U"a" || n == U"area") && e.has_attribute(U"href")) {
        if (const dom::Element* body = body_of(e.document()))
            if (auto v = body->attribute(U"link"))
                if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"color", *c));
    }

    bool table_part = n == U"thead" || n == U"tbody" || n == U"tfoot" || n == U"tr" || n == U"td" || n == U"th";
    if (auto v = attr(U"align")) {
        std::u32string a = lowered(*v);
        bool heading = n.size() == 2 && n[0] == 'h' && n[1] >= '1' && n[1] <= '6';
        if ((n == U"div" || table_part) && (a == U"center" || a == U"middle"))
            hints.push_back(declaration(U"text-align", U"center"));
        else if ((n == U"div" || n == U"p" || heading || table_part) &&
                 (a == U"left" || a == U"right" || a == U"center" || a == U"justify"))
            hints.push_back(declaration(U"text-align", a));
        else if (table_part && a == U"absmiddle")
            hints.push_back(declaration(U"text-align", U"center"));
        // align=left and right on a table float it, which waits for floats.
        if (n == U"table" && a == U"center") {
            hints.push_back(declaration(U"margin-left", U"auto"));
            hints.push_back(declaration(U"margin-right", U"auto"));
        }
        if (n == U"caption" && a == U"bottom") hints.push_back(declaration(U"caption-side", U"bottom"));
    }
    if (auto v = attr(U"valign"); v && table_part) {
        std::u32string a = lowered(*v);
        if (a == U"top" || a == U"middle" || a == U"bottom" || a == U"baseline")
            hints.push_back(declaration(U"vertical-align", a));
    }
    if (e.has_attribute(U"nowrap") && (n == U"td" || n == U"th"))
        hints.push_back(declaration(U"white-space", U"nowrap"));
    if (auto v = attr(U"bgcolor"); v && (table_part || n == U"table"))
        if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"background-color", *c));

    // Widths and heights, as section 15.3.8 maps each: some as dimension
    // properties ignoring zero, the rest as plain dimension properties.
    auto size_hint = [&](std::u32string_view attribute, std::u32string_view property, bool ignore_zero) {
        if (auto v = attr(attribute))
            if (auto d = dimension(*v, ignore_zero)) hints.push_back(declaration(std::u32string(property), *d));
    };
    if (n == U"table") {
        size_hint(U"width", U"width", true);
        size_hint(U"height", U"height", false);
        if (auto v = attr(U"cellspacing"))
            if (auto i = non_negative_integer(*v)) hints.push_back(declaration(U"border-spacing", number_text(*i) + U"px"));
        if (auto v = attr(U"bordercolor"))
            if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"border-color", *c));
    } else if (n == U"td" || n == U"th") {
        size_hint(U"width", U"width", true);
        size_hint(U"height", U"height", true);
        // The table's cellpadding is each of its cells' padding.
        if (const dom::Element* table = enclosing_table(e))
            if (auto v = table->attribute(U"cellpadding"))
                if (auto i = non_negative_integer(*v)) hints.push_back(declaration(U"padding", number_text(*i) + U"px"));
    } else if (n == U"col") {
        size_hint(U"width", U"width", false);
    } else if (table_part) {
        size_hint(U"height", U"height", false);
    } else if (n == U"img") {
        size_hint(U"width", U"width", false);
        size_hint(U"height", U"height", false);
        // Both, as integers, are its ratio until it loads (HTML 15.4.3).
        auto w = attr(U"width"), h = attr(U"height");
        if (w && h)
            if (auto wi = non_negative_integer(*w), hi = non_negative_integer(*h); wi && hi)
                hints.push_back(declaration(U"aspect-ratio", U"auto " + number_text(*wi) + U" / " + number_text(*hi)));
    }

    // A table's border attribute is its border width, 1px if it doesn't
    // parse; a non-zero one makes the table's border outset and its
    // cells' 1px inset. (The spec puts those styles in its default
    // style sheet; they're here as they hang on the attribute's value.)
    if (n == U"table") {
        if (auto v = attr(U"border")) {
            int width = non_negative_integer(*v).value_or(1);
            hints.push_back(declaration(U"border-width", number_text(width) + U"px"));
            if (width > 0) hints.push_back(declaration(U"border-style", U"outset"));
        }
    }
    if (n == U"td" || n == U"th") {
        if (const dom::Element* table = enclosing_table(e)) {
            if (auto v = table->attribute(U"border"); v && non_negative_integer(*v).value_or(1) > 0) {
                hints.push_back(declaration(U"border-width", U"1px"));
                hints.push_back(declaration(U"border-style", U"inset"));
            }
        }
    }

    if (n == U"font") {
        if (auto v = attr(U"color"))
            if (auto c = legacy_colour(*v)) hints.push_back(declaration(U"color", *c));
        if (auto v = attr(U"size")) {
            // The legacy font size: 1 to 7, or relative to 3 with + or -.
            std::u32string s = *v;
            size_t i = 0;
            while (i < s.size() && is_space(s[i])) i++;
            int mode = 0;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) mode = s[i++] == '+' ? 1 : -1;
            if (i < s.size() && is_digit(s[i])) {
                int value = 0;
                while (i < s.size() && is_digit(s[i]) && value < 100) value = value * 10 + (s[i++] - '0');
                if (mode) value = 3 + mode * value;
                value = std::max(1, std::min(7, value));
                static const char32_t* sizes[] = {U"x-small", U"small", U"medium", U"large", U"x-large",
                                                  U"xx-large", U"xxx-large"};
                hints.push_back(declaration(U"font-size", sizes[value - 1]));
            }
        }
    }
    return hints;
}

}  // namespace css
