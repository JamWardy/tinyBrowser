#pragma once

// What text.mm shares with window.mm.

#import <CoreText/CoreText.h>

#include <string_view>

namespace platform {

CTFontRef the_font();
// A line of text in the font, in this colour, or the context's if null.
// The caller releases it.
CTLineRef make_line(std::u32string_view text, CGColorRef colour);

}  // namespace platform
