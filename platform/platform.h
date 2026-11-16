#pragma once

// What the rest of tinybrowser needs from macOS, in plain C++. Only
// platform/*.mm include Cocoa.

#include <functional>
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

    // The mouse, at points on the page (scrolling already added).
    // clicks is 2 for a double click, 3 for a triple.
    virtual void mouse_down(double x, double y, int clicks, bool shift) = 0;
    virtual void mouse_dragged(double x, double y) = 0;
    virtual void mouse_up(double x, double y) = 0;
    virtual void mouse_moved(double x, double y) = 0;
    // The wheel over a point: true if the page scrolled something of
    // its own with it, such as a textarea.
    virtual bool wheel(double x, double y, double dy) = 0;

    // A key going down or up, before Cocoa's text input sees it: false
    // if the page cancelled it, which stops the typing it would do.
    struct Key {
        std::u16string key, code;
        bool shift, control, alt, meta, repeat;
    };
    virtual bool key_event(bool down, const Key& key) = 0;
    // Typing, as Cocoa's text input gives it: text to insert, or a
    // standard command such as "moveLeft:" or "copy:".
    virtual void insert_text(const std::u32string& text) = 0;
    virtual void command(const std::string& name) = 0;

    // Half a second has passed: the caret blinks.
    virtual void blink() = 0;
    virtual void back() = 0;
};

// Opens the window on page and runs until the user quits.
void run(Page& page);

void set_title(const std::string& title);

// A new page: lays it out at the window's size, scrolls to the top and
// redraws.
void page_changed();
// The same page has changed: lays it out again and redraws, keeping
// the scroll position.
void page_updated();
// Runs a function on the main thread's run loop after a delay, in
// seconds; the event loop's tasks and timers run this way.
void schedule(double delay, std::function<void()> task);

// Scrolls the window so this part of the page is in view.
void scroll_into_view(double top, double bottom);
// The page's y at the window's top.
double scroll_top();
// Scrolls the window so the page's y is at its top, as far as it can.
void scroll_to(double y);

std::u32string clipboard_text();
void set_clipboard_text(const std::u32string& text);

// Asks the user, with a button to go ahead and one to cancel: true to
// go ahead.
bool confirm(const std::string& title, const std::string& message, const std::string& go_ahead);
// A message with an OK button, as window.alert shows it.
void alert(const std::string& title, const std::string& message);

}  // namespace platform
