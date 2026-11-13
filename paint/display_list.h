#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace paint {

struct Colour {
    uint8_t r, g, b;
};

// Text in the one font, its baseline starting at (x, baseline).
struct DrawText {
    double x;
    double baseline;
    std::u32string text;
    Colour colour;
};

struct FillRect {
    double x, y, width, height;
    Colour colour;
};

using Command = std::variant<DrawText, FillRect>;
using DisplayList = std::vector<Command>;

}  // namespace paint
