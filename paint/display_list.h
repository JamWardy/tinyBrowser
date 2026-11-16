#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "css/style.h"

namespace paint {

using Colour = css::Rgba;
using FontId = int;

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

// Text in a font, its baseline starting at (x, baseline).
struct DrawText {
    double x;
    double baseline;
    std::u32string text;
    FontId font;
    Colour colour;
};

// What's drawn between these is drawn as a group, then blended at this
// opacity.
struct BeginOpacity {
    double opacity;
};
struct EndOpacity {};

// What's drawn between these is clipped to the rectangle.
struct BeginClip {
    Rect rect;
};
struct EndClip {};

// A control the platform draws, as Chrome's theme draws them.
struct DrawControl {
    enum class Kind { Checkbox, Radio, SelectArrow };
    Kind kind;
    Rect rect;
    bool checked;
    bool disabled;
    Colour colour;  // the arrow's
};

// outline: auto, a ring around the rectangle in the system's focus
// colour.
struct DrawFocusRing {
    Rect rect;
    Radii radii{};
};

using Command = std::variant<FillRect, DrawBorder, DrawText, BeginOpacity, EndOpacity, BeginClip, EndClip, DrawControl,
                             DrawFocusRing>;
using DisplayList = std::vector<Command>;

}  // namespace paint
