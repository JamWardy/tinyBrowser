#pragma once

// What the rest of tinybrowser needs from macOS, in plain C++. Only
// platform/*.mm include Cocoa.

#include <functional>
#include <optional>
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
// id. A hidden one is the same font under another id, for text drawn
// invisible while a web font loads.
// `features` are font-variant-numeric's bits, set as OpenType features.
paint::FontId font_for(const std::vector<css::FontFamily>& families, double size, int weight, bool italic,
                       bool hidden = false, unsigned features = 0);
bool font_hidden(paint::FontId font);
// Whether macOS has a family of this name.
bool family_installed(std::u32string_view name);

// A web font's bytes, read by CoreText (WOFF2, WOFF, TrueType or
// OpenType): its id, or nullopt if CoreText can't read them.
std::optional<int> add_web_font(std::string data);
// A web font in a size, its weight axis, if it has one, set to weight.
paint::FontId web_font_for(int web_font, double size, int weight, unsigned features = 0);
const FontMetrics& font_metrics(paint::FontId font);

// What font_for or web_font_for was asked for a font, so another process
// can make it too.
struct FontRequest {
    std::vector<css::FontFamily> families;
    double size;
    int weight;
    bool italic;
    std::optional<int> web_font;
    unsigned features = 0;
};
const FontRequest& font_request(paint::FontId font);
double text_width(paint::FontId font, std::u32string_view text);

// An image decoded with ImageIO, in the renderer as Blink decodes there:
// a frame's pixels, 8-bit RGBA premultiplied, row by row.
struct DecodedImage {
    int width = 0, height = 0;
    std::string pixels;
};
// All its frames, each with how long it shows in ms: one for a still
// image, or an animated GIF's, played `plays` times, 0 for forever (as
// Chromium's cc: no loop extension once, loop count 0 forever, N N+1
// times). Null if ImageIO can't read the bytes.
struct DecodedFrames {
    struct Frame {
        DecodedImage image;
        double duration;
    };
    std::vector<Frame> frames;
    int plays = 1;
};
std::optional<DecodedFrames> decode_image(std::string_view bytes);
// The browser's copy of a renderer's image, to draw DrawImage with.
paint::ImageId add_image(const DecodedImage& image);
void remove_image(paint::ImageId image);

// What the window shows, which the browser provides.
class WindowClient {
public:
    virtual ~WindowClient() = default;
    // The viewport's size, in points; the page is laid out for it.
    virtual void layout(double width, double height) = 0;
    virtual double height() const = 0;
    virtual const paint::DisplayList& display_list() const = 0;

    // The mouse, at points on the page (scrolling already added).
    // clicks is 2 for a double click, 3 for a triple.
    virtual void mouse_down(double x, double y, int clicks, bool shift) = 0;
    virtual void mouse_dragged(double x, double y) = 0;
    virtual void mouse_up(double x, double y) = 0;
    virtual void mouse_moved(double x, double y) = 0;
    virtual void mouse_exited() = 0;
    // The wheel over a point: scroll_window runs if the page didn't
    // scroll something of its own with it, such as a textarea.
    virtual void wheel(double x, double y, double dy, std::function<void()> scroll_window) = 0;

    // A key going down or up, before Cocoa's text input sees it: type
    // gives it to Cocoa's text input unless the page cancelled it.
    struct Key {
        std::u16string key, code;
        bool shift, control, alt, meta, repeat;
    };
    virtual void key_event(bool down, const Key& key, std::function<void()> type) = 0;
    // Typing, as Cocoa's text input gives it: text to insert, or a
    // standard command such as "moveLeft:" or "copy:".
    virtual void insert_text(const std::u32string& text) = 0;
    virtual void command(const std::string& name) = 0;

    // The window scrolled, by the user or as asked.
    virtual void scrolled(double y) = 0;
    // macOS's accessibility display options changed, Reduce motion
    // among them.
    virtual void display_options_changed() = 0;
    virtual void back() = 0;
    virtual void reload() = 0;
    // Enter in the URL box: false if the text isn't a URL, even fixed up.
    virtual bool open_typed(const std::string& text) = 0;

    // Something dragged over the page, at a point on it: from the page's
    // own drag, or from elsewhere with files or without; the operations
    // its source allows (NSDragOperation's bits). The answer comes later,
    // through set_drag_operation.
    virtual void drag_over(double x, double y, bool from_page, bool has_files, unsigned allowed) = 0;
    virtual void drag_exited() = 0;
    // Dropped: the paths of the files dropped from elsewhere.
    virtual void drop(double x, double y, std::vector<std::string> paths) = 0;
    // The page's own drag ended, with the operation the target did.
    virtual void drag_ended(unsigned operation) = 0;
};

// Opens the window on page and runs until the user quits.
void run(WindowClient& client);
// A file picker for a file input, as a sheet on the window: the paths
// chosen, or none if it was cancelled. accept is the input's tokens
// (MIME types, image/* and the like, and .extensions).
void choose_files(bool multiple, const std::vector<std::u16string>& accept,
                  std::function<void(std::vector<std::string>)> done);
// Starts a drag from the page, as the last mouse event goes: its image
// drawn from a display list in bounds, the pointer at (x, y) on the page.
void start_drag(const paint::DisplayList& image, paint::Rect bounds, double x, double y, unsigned allowed);
// The page's answer to the latest drag_over, which macOS is told next.
void set_drag_operation(unsigned operation);
// A file's MIME type, from its extension, or empty.
std::string mime_type_for(const std::string& path);

// Dates (datetime.mm): Intl.DateTimeFormat's host, for this locale and
// time zone; and the system's, which the browser reads.
void use_dates(const std::string& locale, const std::string& time_zone);
std::pair<std::string, std::string> system_locale_and_time_zone();

// Whether macOS's Reduce motion is on.
bool prefers_reduced_motion();

void set_title(const std::string& title);
// The cursor over the page, a resolved one (never auto).
void set_cursor(css::MouseCursor cursor);
// The page's tooltip, shown when the pointer rests; empty for none.
void set_tooltip(const std::u16string& text);
// What the URL box shows, unless it's being edited.
void set_url(const std::string& url);

// A new page: scrolls to the top and redraws.
void page_changed();
// The same page has changed: redraws, keeping the scroll position.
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
