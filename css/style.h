#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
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
    bool operator==(const Px&) const = default;
};
struct Percent {
    double v;
    bool operator==(const Percent&) const = default;
};
struct Auto {
    bool operator==(const Auto&) const = default;
};
struct None {
    bool operator==(const None&) const = default;
};
// CSS Sizing 3's intrinsic sizes, for widths and grid tracks; as heights
// they're auto.
struct MinContent {
    bool operator==(const MinContent&) const = default;
};
struct MaxContent {
    bool operator==(const MaxContent&) const = default;
};
struct FitContent {
    bool operator==(const FitContent&) const = default;
};

// A math function's computed value where it holds a percentage, which
// only layout can resolve (CSS Values 4 section 10.10): its lengths in
// pixels, kept as a tree. One without percentages computes to Px.
struct CalcNode {
    enum class Op { Value, Sum, Product, Invert, Min, Max };
    Op op = Op::Value;
    // A Value: px, plus percent of the basis. Numbers are in px too, as
    // the types were checked when parsed.
    double px = 0, percent = 0;
    std::vector<CalcNode> args;
    explicit CalcNode(Op op = Op::Value, double px = 0, double percent = 0, std::vector<CalcNode> args = {})
        : op(op), px(px), percent(percent), args(std::move(args)) {}
    bool operator==(const CalcNode&) const = default;
};
struct Calc {
    std::shared_ptr<const CalcNode> node;
    bool non_negative = false;  // the property's range, kept to at use
    double resolve(double basis) const;
    bool operator==(const Calc& o) const { return non_negative == o.non_negative && *node == *o.node; }
};

using LengthPercentage = std::variant<Px, Percent, Calc>;

// A percentage, or a math function holding one: a value layout can
// only resolve against a size.
template <typename V>
bool needs_basis(const V& v) {
    return std::holds_alternative<Percent>(v) || std::holds_alternative<Calc>(v);
}
using LengthPercentageAuto = std::variant<Px, Percent, Auto, Calc, MinContent, MaxContent, FitContent>;
using MaxSize = std::variant<Px, Percent, None, Calc, MinContent, MaxContent, FitContent>;

// Whether a width is one of the intrinsic size keywords.
template <typename V>
bool is_intrinsic(const V& v) {
    return std::holds_alternative<MinContent>(v) || std::holds_alternative<MaxContent>(v) ||
           std::holds_alternative<FitContent>(v);
}

enum class Display {
    None, Block, Inline, InlineBlock, ListItem, Flex, InlineFlex, Grid, InlineGrid, FlowRoot,
    Table, InlineTable, TableRowGroup, TableHeaderGroup, TableFooterGroup, TableRow, TableCell,
    TableColumnGroup, TableColumn, TableCaption,
};
// cursor's keywords (CSS Basic User Interface 4 section 5.1.1).
enum class MouseCursor {
    Auto, Default, None, ContextMenu, Help, Pointer, Progress, Wait, Cell, Crosshair, Text, VerticalText, Alias,
    Copy, Move, NoDrop, NotAllowed, Grab, Grabbing, EResize, NResize, NeResize, NwResize, SResize, SeResize,
    SwResize, WResize, EwResize, NsResize, NeswResize, NwseResize, ColResize, RowResize, AllScroll, ZoomIn, ZoomOut,
};
enum class PointerEvents { Auto, None };

// position (CSS Positioned Layout 3).
enum class Position { Static, Relative, Absolute, Fixed, Sticky };
enum class BorderStyle { None, Hidden, Solid, Dashed, Dotted, Double, Groove, Ridge, Inset, Outset };
enum class BoxSizing { ContentBox, BorderBox };
// outline-style: border-style's values (but hidden) and auto, the
// browser's own focus ring.
enum class OutlineStyle { None, Auto, Solid, Dashed, Dotted, Double, Groove, Ridge, Inset, Outset };
enum class Overflow { Visible, Hidden, Clip, Scroll, Auto };
// Blink's -webkit-text-security: each character drawn as this shape.
enum class TextSecurity { None, Disc, Circle, Square };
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

struct LineHeightNormal {
    bool operator==(const LineHeightNormal&) const = default;
};
using LineHeight = std::variant<LineHeightNormal, double /* a number, times the font size */, Px>;

struct FlexBasisContent {
    bool operator==(const FlexBasisContent&) const = default;
};
using FlexBasis = std::variant<Px, Percent, Auto, FlexBasisContent, Calc>;

struct FontFamily {
    std::u32string name;
    bool generic = false;  // serif, sans-serif and the like, not a quoted name
    bool operator==(const FontFamily&) const = default;
};

enum TextDecorationLine : unsigned { kUnderline = 1, kOverline = 2, kLineThrough = 4 };

// ---- Tables (CSS Tables 3) ----
enum class TableLayout { Auto, Fixed };
enum class BorderCollapse { Separate, Collapse };
enum class CaptionSide { Top, Bottom };
enum class EmptyCells { Show, Hide };
// vertical-align as table cells use it; its other values are baseline
// there.
enum class VerticalAlign { Baseline, Top, Middle, Bottom };

// ---- Grid (CSS Grid Layout 1) ----

struct Fr {
    double v;
    bool operator==(const Fr&) const = default;
};
// One end of a track's size: a length, a percentage, a share of free
// space, or sized by what's in it.
using TrackBreadth = std::variant<Px, Percent, Fr, Auto, MinContent, MaxContent, Calc>;

// A track's min and max sizing functions, as section 11.2 defines them
// from what was written: "100px" is both, "1fr" is auto then 1fr,
// minmax() gives each, and fit-content(x) is auto then max-content
// limited to x.
struct TrackSize {
    TrackBreadth min = Auto{};
    TrackBreadth max = Auto{};
    std::optional<LengthPercentage> fit_content;
    bool operator==(const TrackSize&) const = default;
};

using LineNames = std::vector<std::u32string>;

// repeat(auto-fill, ...) or repeat(auto-fit, ...), repeated at layout.
struct AutoRepeat {
    bool fit;              // auto-fit, whose empty repeated tracks collapse
    size_t before_track;   // where it goes among the other tracks
    std::vector<TrackSize> tracks;
    std::vector<LineNames> names;  // one more than tracks
    bool operator==(const AutoRepeat&) const = default;
};

// A track list, other repeat()s expanded: names[i] are the names of the
// line before tracks[i], names.back() of the last line. "none" has no
// tracks.
struct TrackList {
    std::vector<TrackSize> tracks;
    std::vector<LineNames> names{{}};
    std::optional<AutoRepeat> auto_repeat;
    bool operator==(const TrackList&) const = default;
};

struct GridArea {
    int row_start, row_end, column_start, column_end;  // line indexes from 0
    bool operator==(const GridArea&) const = default;
};
struct GridAreas {
    int rows = 0, columns = 0;
    std::map<std::u32string, GridArea> areas;
    bool operator==(const GridAreas&) const = default;
};

// A grid-row-start and the like: auto, a line, or a span.
struct GridLineAuto {
    bool operator==(const GridLineAuto&) const = default;
};
struct GridLineAt {
    int number;           // never 0; negative counts from the end
    std::u32string name;  // only lines of this name count, if not empty
    bool name_only;       // just a name: tries name-start or name-end first
    bool operator==(const GridLineAt&) const = default;
};
struct GridSpan {
    int count;
    std::u32string name;
    bool operator==(const GridSpan&) const = default;
};
using GridLine = std::variant<GridLineAuto, GridLineAt, GridSpan>;

// aspect-ratio (CSS Box Sizing 4 section 4.1): none is auto. A ratio
// with natural_first is "auto && <ratio>": a replaced element with a
// natural ratio uses that instead. A degenerate ratio is auto.
struct PreferredRatio {
    double value;  // width / height
    bool natural_first;
    bool operator==(const PreferredRatio&) const = default;
};
using AspectRatio = std::optional<PreferredRatio>;

enum class ObjectFit { Fill, Contain, Cover, None, ScaleDown };

// content (CSS Generated Content 3 section 1): normal, none, or a list
// of strings, counter() and counters() (CSS Lists 3 section 4.7), and
// attr(), whose element is only known when the box is built.
struct ContentItem {
    enum class Kind { String, Counter, Counters, Attr };
    Kind kind;
    std::u32string text;       // the string, the counter's name, or the attribute's
    std::u32string separator;  // counters()'
    ListStyleType style = ListStyleType::Decimal;
    bool operator==(const ContentItem&) const = default;
};
struct Content {
    enum class Kind { Normal, None, List };
    Kind kind = Kind::Normal;
    std::vector<ContentItem> items;
    bool operator==(const Content&) const = default;
};
// counter-reset, counter-increment or counter-set: names and values.
using CounterChanges = std::vector<std::pair<std::u32string, int>>;

// ---- Paint effects ----

// A box-shadow (CSS Backgrounds 3 section 6.1), in pixels.
struct Shadow {
    double x, y, blur, spread;
    Rgba colour;
    bool inset;
    bool operator==(const Shadow&) const = default;
};

// A 2D transform function (CSS Transforms 1 section 9), angles in
// degrees; a translation keeps its percentages, of the border box.
struct TransformFunction {
    enum class Kind { Matrix, Translate, Scale, Rotate, Skew };
    Kind kind;
    std::array<double, 6> values{};  // matrix's a to f, scale's x and y, rotate's angle, skew's two
    LengthPercentage x = Px{0}, y = Px{0};
    bool operator==(const TransformFunction&) const = default;
};

// linear-gradient() or repeating-linear-gradient() (CSS Images 3
// section 3.1): its direction, an angle in degrees or a corner, and its
// colour stops and hints in order.
struct ColorStop {
    std::optional<Rgba> colour;  // none for a hint
    std::optional<LengthPercentage> position;
    bool operator==(const ColorStop&) const = default;
};
struct LinearGradient {
    bool repeating = false;
    double angle = 180;
    // "to" a corner: its sides' signs, x then y, which with the box's
    // size give the angle.
    std::optional<std::pair<int, int>> corner;
    std::vector<ColorStop> stops;
    bool operator==(const LinearGradient&) const = default;
};
// An image tinybrowser doesn't draw: url().
struct UrlImage {
    std::u32string url;
    bool operator==(const UrlImage&) const = default;
};
using BackgroundImage = std::variant<None, LinearGradient, UrlImage>;
// background-size: auto (nullopt) or a size per axis, or cover or
// contain.
struct BackgroundSize {
    enum class Kind { Size, Cover, Contain };
    Kind kind = Kind::Size;
    std::array<std::optional<LengthPercentage>, 2> size;
    bool operator==(const BackgroundSize&) const = default;
};
// background-position: an offset from the left or right, and from the
// top or bottom.
struct BackgroundPosition {
    LengthPercentage x = Percent{0}, y = Percent{0};
    bool from_right = false, from_bottom = false;
    bool operator==(const BackgroundPosition&) const = default;
};

// clip-path: inset() (CSS Shapes 1 section 3.1), its radii as
// border-radius's.
struct ClipInset {
    std::array<LengthPercentage, 4> inset;
    std::array<LengthPercentage, 4> radii{Px{0}, Px{0}, Px{0}, Px{0}};
    bool operator==(const ClipInset&) const = default;
};

// font-variant-numeric's keywords (CSS Fonts 4 section 6.7), as bits.
enum NumericVariant : unsigned {
    kLiningNums = 1, kOldstyleNums = 2, kProportionalNums = 4, kTabularNums = 8, kDiagonalFractions = 16,
    kStackedFractions = 32, kOrdinal = 64, kSlashedZero = 128,
};

enum class Appearance { None, Auto };

// ---- Animations and transitions (CSS Animations 1, CSS Transitions 1) ----

// An <easing-function> (CSS Easing 1): cubic-bezier() (linear and the
// ease keywords are ones) or steps().
struct EasingFunction {
    enum class Kind { CubicBezier, Steps };
    enum class StepPosition { JumpStart, JumpEnd, JumpNone, JumpBoth };
    Kind kind = Kind::CubicBezier;
    double x1 = 0.25, y1 = 0.1, x2 = 0.25, y2 = 1;  // ease
    int steps = 1;
    StepPosition position = StepPosition::JumpEnd;
    // The output progress for an input progress.
    double operator()(double t) const;
    bool operator==(const EasingFunction&) const = default;
};
enum class AnimationDirection { Normal, Reverse, Alternate, AlternateReverse };
enum class AnimationFillMode { None, Forwards, Backwards, Both };
// A transition-property item: all, none, or a property by name, kept
// as written so the other lists still line up with unknown ones.
using TransitionProperty = std::u32string;

// Sides in CSS's order: top, right, bottom, left.
enum Side { kTop, kRight, kBottom, kLeft };

// Custom properties, by name, as their tokens. An element shares its
// parent's until it declares one of its own, as Blink's
// StyleInheritedVariables are shared.
using CustomMap = std::map<std::u32string, std::vector<ComponentValue>>;
struct CustomProperties {
    std::shared_ptr<const CustomMap> map;
    const CustomMap& get() const {
        static const CustomMap empty;
        return map ? *map : empty;
    }
    bool operator==(const CustomProperties& o) const { return map == o.map || get() == o.get(); }
};

// An element's computed values, as CSS Cascade's value stages leave
// them; each initial value is the property's.
struct ComputedStyle {
    Display display = Display::Inline;
    // Its display before position blockified it, as Blink's
    // OriginalDisplay, for an absolutely positioned box's static position.
    Display original_display = Display::Inline;
    Position position = Position::Static;
    // top, right, bottom and left.
    std::array<LengthPercentageAuto, 4> inset{Auto{}, Auto{}, Auto{}, Auto{}};
    std::optional<int> z_index;  // nullopt is auto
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
    AspectRatio aspect_ratio;
    ObjectFit object_fit = ObjectFit::Fill;

    // In pixels, and 0 where the style is none.
    double outline_width = 3;
    OutlineStyle outline_style = OutlineStyle::None;
    Rgba outline_color;
    double outline_offset = 0;
    Overflow overflow_x = Overflow::Visible, overflow_y = Overflow::Visible;
    TextSecurity text_security = TextSecurity::None;
    MouseCursor cursor = MouseCursor::Auto;
    PointerEvents pointer_events = PointerEvents::Auto;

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

    TrackList grid_template_columns, grid_template_rows;
    GridAreas grid_template_areas;
    std::vector<TrackSize> grid_auto_columns{TrackSize{}}, grid_auto_rows{TrackSize{}};
    bool grid_auto_flow_column = false;  // else row
    bool grid_auto_flow_dense = false;
    GridLine grid_row_start = GridLineAuto{}, grid_row_end = GridLineAuto{};
    GridLine grid_column_start = GridLineAuto{}, grid_column_end = GridLineAuto{};
    // justify-items' legacy, its initial value, is normal here, as it is
    // for anything but old align attributes.
    Alignment justify_items = Alignment::Normal;
    Alignment justify_self = Alignment::Auto;

    TableLayout table_layout = TableLayout::Auto;
    BorderCollapse border_collapse = BorderCollapse::Separate;
    double border_spacing_horizontal = 0, border_spacing_vertical = 0;
    CaptionSide caption_side = CaptionSide::Top;
    EmptyCells empty_cells = EmptyCells::Show;
    VerticalAlign vertical_align = VerticalAlign::Baseline;

    Content content;
    CounterChanges counter_reset, counter_increment, counter_set;

    std::vector<Shadow> box_shadow;
    std::vector<TransformFunction> transform;
    std::array<LengthPercentage, 2> transform_origin{Percent{50}, Percent{50}};
    // The background's layers, the first on top; sizes and positions
    // repeat to match the images.
    std::vector<BackgroundImage> background_image{None{}};
    std::vector<BackgroundSize> background_size{BackgroundSize{}};
    std::vector<BackgroundPosition> background_position{BackgroundPosition{}};
    std::optional<ClipInset> clip_path;
    double letter_spacing = 0;
    std::optional<double> text_underline_offset;  // nullopt is auto
    unsigned font_variant_numeric = 0;
    std::optional<Rgba> accent_color;  // nullopt is auto
    Appearance appearance = Appearance::None;

    // SVG's painting (SVG 2 section 13): nullopt is none.
    std::optional<Rgba> fill = Rgba{0, 0, 0, 1};
    std::optional<Rgba> stroke;
    LengthPercentage stroke_width = Px{1};
    double fill_opacity = 1, stroke_opacity = 1;

    // Each animation-* and transition-* longhand's list, as computed:
    // matched up by index when used. A name of "none" is no animation;
    // times are in ms; an iteration count is infinity for infinite.
    std::vector<std::u32string> animation_name{U"none"};
    std::vector<double> animation_duration{0}, animation_delay{0}, animation_iteration_count{1};
    std::vector<EasingFunction> animation_timing_function{EasingFunction{}};
    std::vector<AnimationDirection> animation_direction{AnimationDirection::Normal};
    std::vector<AnimationFillMode> animation_fill_mode{AnimationFillMode::None};
    std::vector<bool> animation_paused{false};
    std::vector<TransitionProperty> transition_property{U"all"};
    std::vector<double> transition_duration{0}, transition_delay{0};
    std::vector<EasingFunction> transition_timing_function{EasingFunction{}};

    CustomProperties custom;
    // Computed from the viewport's size, as Blink's HasViewportUnits
    // marks it: a new size restyles it.
    bool has_viewport_units = false;
    bool operator==(const ComputedStyle&) const = default;
};

}  // namespace css
