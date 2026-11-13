#pragma once

// What the rest of tinybrowser needs from macOS, in plain C++. Only
// platform/*.mm include Cocoa.

#include <string>
#include <string_view>
#include <vector>

#include "css/style.h"
#include "paint/display_list.h"

namespace platform {

struct FontMetrics {
    double ascent;
    double descent;
    double line_gap;
    double x_height;
    double underline_position;  // below the baseline
    double underline_thickness;
};

// A font found for a computed style: the first of its families macOS
// has, in its size, weight and style. The same request gives the same
// id.
paint::FontId font_for(const std::vector<css::FontFamily>& families, double size, int weight, bool italic);
const FontMetrics& font_metrics(paint::FontId font);
double text_width(paint::FontId font, std::u32string_view text);

// What the window shows, which the browser provides.
class Page {
public:
    virtual ~Page() = default;
    // Lays the page out for a viewport of this size, in points.
    virtual void layout(double width, double height) = 0;
    virtual double height() const = 0;
    virtual const paint::DisplayList& display_list() const = 0;
    // A click, at a point on the page (scrolling already added).
    virtual void click(double x, double y) = 0;
    virtual void back() = 0;
};

// Opens the window on page and runs until the user quits.
void run(Page& page);

void set_title(const std::string& title);

// The page has changed: lays it out again at the window's size, scrolls
// to the top and redraws.
void page_changed();

}  // namespace platform
