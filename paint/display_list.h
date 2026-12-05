#pragma once

#include <array>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "css/style.h"

namespace paint {

using Colour = css::Rgba;
using FontId = int;
using ImageId = int;

struct Rect {
    double x, y, width, height;
};

// Each corner's radius: top-left, top-right, bottom-right, bottom-left.
using Radii = std::array<double, 4>;

struct FillRect {
    Rect rect;
    Colour colour;
    Radii radii{};
};

struct DrawBorder {
    Rect rect;  // the border box
    std::array<double, 4> widths;
    std::array<Colour, 4> colours;
    std::array<css::BorderStyle, 4> styles;
    Radii radii{};
};

// Text in a font, its baseline starting at (x, baseline), with
// letter_spacing added after each character.
struct DrawText {
    double x;
    double baseline;
    std::u32string text;
    FontId font;
    Colour colour;
    double letter_spacing = 0;
};

// A box-shadow (CSS Backgrounds 3 section 6.1) of a border box with
// these radii: outside it, or for an inset one inside its padding box,
// whose border widths these are.
struct DrawShadow {
    Rect rect;
    Radii radii;
    std::array<double, 4> border;
    double x, y, blur, spread;
    Colour colour;
    bool inset;
};

// A linear gradient's stop: where it is along the gradient line, from 0
// to 1.
struct GradientStop {
    double offset;
    Colour colour;
};
// A gradient image tiled over a painting area with rounded corners: the
// tile at one place, the gradient line's ends in it, relative to its
// corner, and its stops (CSS Images 3 section 3.1).
struct DrawGradient {
    Rect clip;
    Radii radii;
    Rect tile;
    std::array<double, 4> line;  // x0, y0, x1, y1
    std::vector<GradientStop> stops;
};

// A straight line of a width, with butt ends: an SVG line's stroke.
struct DrawLine {
    double x1, y1, x2, y2, width;
    Colour colour;
};

// What's drawn between these is transformed by the matrix: x' = a x + c
// y + e, y' = b x + d y + f.
struct BeginTransform {
    std::array<double, 6> matrix;
};
struct EndTransform {};

// What's drawn between these is drawn as a group, then blended at this
// opacity.
struct BeginOpacity {
    double opacity;
};
struct EndOpacity {};

// What's drawn between these is clipped to the rectangle, its corners
// rounded by the radii.
struct BeginClip {
    Rect rect;
    Radii radii{};
};
struct EndClip {};

// A control the platform draws, as Chrome's theme draws them.
struct DrawControl {
    // BrokenImage is the icon an img that can't be shown has.
    enum class Kind { Checkbox, Radio, SelectArrow, BrokenImage };
    Kind kind;
    Rect rect;
    bool checked;
    bool disabled;
    Colour colour;  // the arrow's
    std::optional<Colour> accent;  // a checked box's or radio's fill, else the system's
};

// outline: auto, a ring around the rectangle in the system's focus
// colour.
struct DrawFocusRing {
    Rect rect;
    Radii radii{};
};

// A decoded image, scaled to fill the rectangle.
struct DrawImage {
    Rect rect;
    ImageId image;
};

// What's drawn between these stays in place in the window as the page
// scrolls: position: fixed. Its coordinates are the window's.
struct BeginFixed {};
struct EndFixed {};

// A sticky box in one axis (CSS Positioned Layout 3 section 3.4): where
// its border box is in flow, its insets, and how far it may move and
// stay within its containing block.
struct Sticky {
    double start, end;
    std::optional<double> start_inset, end_inset;
    double min_offset, max_offset;
    bool operator==(const Sticky&) const = default;

    // How far it moves for a scrollport running from view_start to
    // view_end: as little as brings it inside the scrollport less its
    // insets. A box too big for that keeps only its start inset.
    double offset(double view_start, double view_end) const {
        double offset = 0;
        if (start_inset && start + offset < view_start + *start_inset) offset = view_start + *start_inset - start;
        bool fits = !start_inset || view_end - view_start - *start_inset - end_inset.value_or(0) >= end - start;
        if (end_inset && fits && end + offset > view_end - *end_inset) offset = view_end - *end_inset - end;
        if (offset > 0) return std::min(offset, std::max(0.0, max_offset));
        return std::max(offset, std::min(0.0, min_offset));
    }
};

// What's drawn between these moves down or up as the sticky box's
// offset for the window's scroll position says.
struct BeginSticky {
    Sticky vertical;
};
struct EndSticky {};

using Command = std::variant<FillRect, DrawBorder, DrawText, BeginOpacity, EndOpacity, BeginClip, EndClip, DrawControl,
                             DrawFocusRing, DrawImage, BeginFixed, EndFixed, BeginSticky, EndSticky, DrawShadow,
                             DrawGradient, BeginTransform, EndTransform, DrawLine>;
using DisplayList = std::vector<Command>;

}  // namespace paint
