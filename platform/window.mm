// The window: the app and its menu, and a view that draws the page's
// display list, scrolls, and passes on clicks and going back.

#import <Cocoa/Cocoa.h>

#include "platform/platform.h"
#include "platform/text_internal.h"

namespace {

platform::Page* g_page = nullptr;
NSWindow* g_window = nil;
std::string g_title = "tinybrowser";

}  // namespace

@interface PageView : NSView
- (void)pageChanged;
@end

@implementation PageView {
    double scroll_;
}

// Top-left origin, as the page's coordinates have.
- (BOOL)isFlipped {
    return YES;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)clampScroll {
    double most = std::max(0.0, g_page->height() - self.bounds.size.height);
    scroll_ = std::clamp(scroll_, 0.0, most);
}

- (void)pageChanged {
    scroll_ = 0;
    g_page->layout(self.bounds.size.width);
    [self setNeedsDisplay:YES];
}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    g_page->layout(size.width);
    [self clampScroll];
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextFillRect(context, NSRectToCGRect(dirty));
    CGContextTranslateCTM(context, 0, -scroll_);
    // The view is flipped, so text would come out upside down without
    // flipping it back.
    CGContextSetTextMatrix(context, CGAffineTransformMakeScale(1, -1));

    double top = scroll_ + dirty.origin.y, bottom = top + dirty.size.height;
    for (const paint::Command& command : g_page->display_list()) {
        if (auto* text = std::get_if<paint::DrawText>(&command)) {
            if (text->baseline + 20 < top || text->baseline - 20 > bottom) continue;
            CGColorRef colour =
                CGColorCreateSRGB(text->colour.r / 255.0, text->colour.g / 255.0, text->colour.b / 255.0, 1);
            CTLineRef line = platform::make_line(text->text, colour);
            CGContextSetTextPosition(context, text->x, text->baseline);
            CTLineDraw(line, context);
            CFRelease(line);
            CGColorRelease(colour);
        } else {
            const auto& rect = std::get<paint::FillRect>(command);
            CGContextSetRGBFillColor(context, rect.colour.r / 255.0, rect.colour.g / 255.0,
                                     rect.colour.b / 255.0, 1);
            CGContextFillRect(context, CGRectMake(rect.x, rect.y, rect.width, rect.height));
        }
    }
}

- (void)scrollWheel:(NSEvent*)event {
    double dy = event.scrollingDeltaY;
    // A mouse wheel gives lines, a trackpad points.
    if (!event.hasPreciseScrollingDeltas) dy *= 16;
    scroll_ -= dy;
    [self clampScroll];
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent*)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    g_page->click(point.x, point.y + scroll_);
}

- (void)goBack:(id)sender {
    g_page->back();
}

@end

@interface AppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation AppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app {
    return YES;
}
@end

namespace platform {

void run(Page& page) {
    g_page = &page;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate* delegate = [AppDelegate new];
        app.delegate = delegate;

        NSMenu* menu = [NSMenu new];
        NSMenuItem* app_item = [NSMenuItem new];
        NSMenu* app_menu = [NSMenu new];
        [app_menu addItemWithTitle:@"Quit tinybrowser" action:@selector(terminate:) keyEquivalent:@"q"];
        app_item.submenu = app_menu;
        [menu addItem:app_item];
        NSMenuItem* go_item = [NSMenuItem new];
        NSMenu* go_menu = [[NSMenu alloc] initWithTitle:@"Go"];
        [go_menu addItemWithTitle:@"Back" action:@selector(goBack:) keyEquivalent:@"["];
        go_item.submenu = go_menu;
        [menu addItem:go_item];
        app.mainMenu = menu;

        NSRect frame = NSMakeRect(0, 0, 1000, 750);
        g_window = [[NSWindow alloc]
            initWithContentRect:frame
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        g_window.title = [NSString stringWithUTF8String:g_title.c_str()];
        PageView* view = [[PageView alloc] initWithFrame:frame];
        g_window.contentView = view;
        [g_window makeFirstResponder:view];
        [view pageChanged];
        [g_window center];
        [g_window makeKeyAndOrderFront:nil];
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
}

void set_title(const std::string& title) {
    g_title = title;
    if (g_window) g_window.title = [NSString stringWithUTF8String:title.c_str()];
}

void page_changed() {
    if (g_window) [(PageView*)g_window.contentView pageChanged];
}

}  // namespace platform
