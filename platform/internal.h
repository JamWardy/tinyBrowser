#pragma once

// What the platform/*.mm files share.

#import <CoreText/CoreText.h>

#include <string_view>

#include "paint/display_list.h"

namespace platform {

CTFontRef font_ref(paint::FontId font);
// The browser's copy of an image, or null.
CGImageRef image_ref(paint::ImageId image);
// A line of text in a font, in this colour, or the context's if null.
// The caller releases it.
CTLineRef make_line(std::u32string_view text, paint::FontId font, CGColorRef colour, double letter_spacing = 0);

// Draws the commands that touch the vertical range [top, bottom) into a
// context whose y goes down.
// Draws the part of the page from top to bottom, the window scrolled to
// scroll and this high: fixed and sticky groups are placed for it here,
// as Chrome's compositor places them.
void draw(CGContextRef context, const paint::DisplayList& list, double scroll, double viewport_height, double top,
          double bottom);

}  // namespace platform
