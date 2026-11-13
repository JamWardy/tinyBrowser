#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "css/parser.h"

namespace css {

struct Rgba {
    uint8_t r = 0, g = 0, b = 0;
    double a = 1;
    bool operator==(const Rgba&) const = default;
};

struct Px {
    double v;
};
struct Percent {
    double v;
};
struct Auto {};
struct None {};

using LengthPercentage = std::variant<Px, Percent>;
using LengthPercentageAuto = std::variant<Px, Percent, Auto>;
using MaxSize = std::variant<Px, Percent, None>;

enum class Display { None, Block, Inline, InlineBlock, ListItem, Flex, InlineFlex, FlowRoot };
enum class BorderStyle { None, Hidden, Solid, Dashed, Dotted, Double, Groove, Ridge, Inset, Outset };
enum class BoxSizing { ContentBox, BorderBox };
enum class TextAlign { Start, End, Left, Right, Center, Justify };
enum class WhiteSpace { Normal, Pre, Nowrap, PreWrap, PreLine };
enum class ListStyleType { None, Disc, Circle, Square, Decimal, LowerAlpha, UpperAlpha, LowerRoman, UpperRoman };
enum class ListStylePosition { Outside, Inside };
enum class FlexDirection { Row, RowReverse, Column, ColumnReverse };
enum class FlexWrap { Nowrap, Wrap, WrapReverse };
// justify-content, align-items, align-self and align-content share
// these; each accepts its own subset.
enum class Alignment {
    Auto, Normal, Stretch, Baseline, Start, End, FlexStart, FlexEnd, Center, Left, Right,
    SpaceBetween, SpaceAround, SpaceEvenly,
};

struct LineHeightNormal {};
using LineHeight = std::variant<LineHeightNormal, double /* a number, times the font size */, Px>;

struct FlexBasisContent {};
using FlexBasis = std::variant<Px, Percent, Auto, FlexBasisContent>;

struct FontFamily {
    std::u32string name;
    bool generic = false;  // serif, sans-serif and the like, not a quoted name
};

enum TextDecorationLine : unsigned { kUnderline = 1, kOverline = 2, kLineThrough = 4 };

// Sides in CSS's order: top, right, bottom, left.
enum Side { kTop, kRight, kBottom, kLeft };

// An element's computed values, as CSS Cascade's value stages leave
// them; each initial value is the property's.
struct ComputedStyle {
    Display display = Display::Inline;
    Rgba color;
    Rgba background_color{0, 0, 0, 0};
    double opacity = 1;

    std::array<LengthPercentageAuto, 4> margin{Px{0}, Px{0}, Px{0}, Px{0}};
    std::array<LengthPercentage, 4> padding{Px{0}, Px{0}, Px{0}, Px{0}};
    // In pixels, and 0 where the style is none or hidden.
    std::array<double, 4> border_width{0, 0, 0, 0};
    std::array<BorderStyle, 4> border_style{BorderStyle::None, BorderStyle::None, BorderStyle::None,
                                            BorderStyle::None};
    std::array<Rgba, 4> border_color;
    // Top-left, top-right, bottom-right, bottom-left, as CSS orders
    // corners.
    std::array<LengthPercentage, 4> border_radius{Px{0}, Px{0}, Px{0}, Px{0}};

    LengthPercentageAuto width = Auto{}, height = Auto{};
    LengthPercentageAuto min_width = Auto{}, min_height = Auto{};
    MaxSize max_width = None{}, max_height = None{};
    BoxSizing box_sizing = BoxSizing::ContentBox;

    std::vector<FontFamily> font_family{{U"serif", true}};
    double font_size = 16;
    int font_weight = 400;
    bool italic = false;
    LineHeight line_height = LineHeightNormal{};

    TextAlign text_align = TextAlign::Start;
    unsigned text_decoration_line = 0;
    Rgba text_decoration_color;
    WhiteSpace white_space = WhiteSpace::Normal;
    ListStyleType list_style_type = ListStyleType::Disc;
    ListStylePosition list_style_position = ListStylePosition::Outside;

    FlexDirection flex_direction = FlexDirection::Row;
    FlexWrap flex_wrap = FlexWrap::Nowrap;
    double flex_grow = 0, flex_shrink = 1;
    FlexBasis flex_basis = Auto{};
    int order = 0;
    Alignment justify_content = Alignment::Normal;
    Alignment align_items = Alignment::Normal;
    Alignment align_self = Alignment::Auto;
    Alignment align_content = Alignment::Normal;
    // nullopt is "normal", which is 0 in flex containers.
    std::optional<LengthPercentage> row_gap, column_gap;

    // Custom properties, by name, as their tokens.
    std::map<std::u32string, std::vector<ComponentValue>> custom;
};

}  // namespace css
