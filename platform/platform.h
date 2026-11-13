#pragma once

// What the rest of tinybrowser needs from macOS, in plain C++. Only
// platform/*.mm include Cocoa.

#include <string>
#include <string_view>

#include "paint/display_list.h"

namespace platform {

// The one font until CSS: Times, 16px.
struct FontMetrics {
    double ascent;
    double descent;
    double line_gap;
    double underline_position;  // below the baseline
    double underline_thickness;
};
const FontMetrics& font_metrics();
double text_width(std::u32string_view text);

// What the window shows, which the browser provides.
class Page {
public:
    virtual ~Page() = default;
    // Lays the page out at this width, in points.
    virtual void layout(double width) = 0;
    virtual double height() const = 0;
    virtual const paint::DisplayList& display_list() const = 0;
    // A click, at a point on the page (scrolling already added).
    virtual void click(double x, double y) = 0;
    virtual void back() = 0;
};

// Opens the window on page and runs until the user quits.
void run(Page& page);

void set_title(const std::string& title);

// The page has changed: lays it out again at the window's width, scrolls
// to the top and redraws.
void page_changed();

}  // namespace platform
