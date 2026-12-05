#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "css/parser.h"
#include "css/style.h"

namespace css {

// Specified values: what a declaration says, before computing.
enum class Unit { Px, Em, Rem, Ex, Ch, Vw, Vh };
struct Length {
    double value;
    Unit unit;
};
struct Keyword {
    std::u32string name;  // lowercased
};
struct Number {
    double value;
};
struct Percentage {
    double value;
};
struct ColorValue {
    Rgba rgba;
};
struct Families {
    std::vector<FontFamily> list;
};
// A value kept as its tokens, checked against its grammar when read and
// parsed again when computing: the grid properties, whose track sizes
// hold lengths that need the element's font size.
struct Raw {
    std::vector<ComponentValue> values;
};
// calc(), min(), max() or clamp() as written (CSS Values 4 section 10),
// its types checked: lengths keep their units until computing.
struct MathNode {
    enum class Op { Number, Length, Percentage, Sum, Product, Invert, Min, Max };
    Op op = Op::Number;
    double value = 0;
    Unit unit = Unit::Px;
    std::vector<MathNode> args;
    explicit MathNode(Op op = Op::Number, double value = 0, Unit unit = Unit::Px, std::vector<MathNode> args = {})
        : op(op), value(value), unit(unit), args(std::move(args)) {}
};
struct Math {
    std::shared_ptr<const MathNode> node;
    bool has_percent;
    bool non_negative;  // the property's range, kept to once computed
};
using Specified = std::variant<Keyword, Length, Percentage, Number, ColorValue, Families, Raw, Math>;

// A longhand property, by its place in the property table.
using PropertyId = int;

// What computing a value needs besides the value.
struct ComputeContext {
    const ComputedStyle& parent;
    double root_font_size;
    double viewport_width;
    double viewport_height;
    // Set when a value used vw, vh or the like.
    bool* used_viewport = nullptr;
};

// The longhands a property name stands for: itself if it's a longhand,
// its longhands if a shorthand, none if unknown.
std::vector<PropertyId> longhands_of(std::u32string_view name);

// A declaration's value for a property, as its longhands' specified
// values, or nullopt if it's invalid. CSS-wide keywords and var() are
// the cascade's, not handled here.
std::optional<std::vector<std::pair<PropertyId, Specified>>> parse_property(
    std::u32string_view name, const std::vector<ComponentValue>& value);

int property_count();
std::u32string_view property_name(PropertyId id);
bool is_inherited(PropertyId id);
void apply(PropertyId id, const Specified& value, ComputedStyle& style, const ComputeContext& context);
void apply_initial(PropertyId id, ComputedStyle& style, const ComputeContext& context);
void apply_inherited(PropertyId id, ComputedStyle& style, const ComputedStyle& parent);
// Whether two styles' inherited properties, custom ones included, are
// the same: whether a change between them reaches the children.
bool inherited_equal(const ComputedStyle& a, const ComputedStyle& b);

// An @font-face rule (CSS Fonts 4 section 4), its descriptors checked:
// the last of each counts, and one that doesn't parse is ignored.
struct FontFaceRule {
    enum class Style { Normal, Italic, Oblique };
    enum class Display { Auto, Block, Swap, Fallback, Optional };
    std::u32string family;
    // The url()s with a format tinybrowser reads, or none, as written.
    std::vector<std::u32string> sources;
    std::optional<std::pair<int, int>> weight;  // nullopt is auto
    Style style = Style::Normal;                // auto is normal
    Display display = Display::Auto;
    bool operator==(const FontFaceRule&) const = default;
};
// Nullopt if it lacks a family or a source it can use, so isn't
// considered.
std::optional<FontFaceRule> parse_font_face(const std::vector<Declaration>& declarations);

// An <easing-function>, as a keyframe's animation-timing-function gives.
std::optional<EasingFunction> parse_easing(const std::vector<ComponentValue>& value);

// Colour values, which presentational hints parse too.
std::optional<Rgba> parse_color(const ComponentValue& value);
std::optional<Rgba> parse_color(std::u32string_view text);

}  // namespace css
