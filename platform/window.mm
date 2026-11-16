// The window: the app and its menus, and a view that draws the page's
// display list, scrolls, and passes on the mouse, typing and going back.

#import <Cocoa/Cocoa.h>

#include "platform/platform.h"
#include "platform/internal.h"
#include "util/utf8.h"

namespace {

platform::Page* g_page = nullptr;
NSWindow* g_window = nil;
std::string g_title = "tinybrowser";

std::u32string from_ns(NSString* s) { return util::utf8_decode(s.UTF8String ? s.UTF8String : ""); }
NSString* to_ns(const std::u32string& s) { return [NSString stringWithUTF8String:util::utf8_encode(s).c_str()]; }

}  // namespace

// Typing reaches the page through Cocoa's text input (NSTextInputClient),
// so the system's key bindings turn keys into text and commands. There's
// no marked text: a dead key's accent isn't shown until its letter is
// typed.
@interface PageView : NSView <NSTextInputClient>
- (void)pageChanged;
- (void)pageUpdated;
- (void)scrollIntoViewFrom:(double)top to:(double)bottom;
- (double)scrollTop;
- (void)scrollTo:(double)y;
@end

@implementation PageView {
    double scroll_;
    NSTimer* blink_;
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

- (void)startBlinking {
    if (blink_) return;
    blink_ = [NSTimer scheduledTimerWithTimeInterval:0.5
                                             repeats:YES
                                               block:^(NSTimer*) {
                                                 g_page->blink();
                                                 [self setNeedsDisplay:YES];
                                               }];
}

- (void)pageChanged {
    scroll_ = 0;
    g_page->layout(self.bounds.size.width, self.bounds.size.height);
    [self setNeedsDisplay:YES];
    [self startBlinking];
}

- (void)pageUpdated {
    g_page->layout(self.bounds.size.width, self.bounds.size.height);
    [self clampScroll];
    [self setNeedsDisplay:YES];
}

- (void)scrollIntoViewFrom:(double)top to:(double)bottom {
    double height = self.bounds.size.height;
    if (top < scroll_) scroll_ = top;
    else if (bottom > scroll_ + height) scroll_ = bottom - height;
    [self clampScroll];
    [self setNeedsDisplay:YES];
}

- (double)scrollTop {
    return scroll_;
}

- (void)scrollTo:(double)y {
    scroll_ = y;
    [self clampScroll];
    [self setNeedsDisplay:YES];
}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    g_page->layout(size.width, size.height);
    [self clampScroll];
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextFillRect(context, NSRectToCGRect(dirty));
    CGContextTranslateCTM(context, 0, -scroll_);
    double top = scroll_ + dirty.origin.y;
    platform::draw(context, g_page->display_list(), top, top + dirty.size.height);
}

- (void)scrollWheel:(NSEvent*)event {
    double dy = event.scrollingDeltaY;
    // A mouse wheel gives lines, a trackpad points.
    if (!event.hasPreciseScrollingDeltas) dy *= 16;
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (g_page->wheel(point.x, point.y + scroll_, dy)) return;
    scroll_ -= dy;
    [self clampScroll];
    [self setNeedsDisplay:YES];
}

- (NSPoint)pagePoint:(NSEvent*)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    return NSMakePoint(point.x, point.y + scroll_);
}

- (void)mouseDown:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_page->mouse_down(p.x, p.y, static_cast<int>(event.clickCount),
                       (event.modifierFlags & NSEventModifierFlagShift) != 0);
}

- (void)mouseDragged:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_page->mouse_dragged(p.x, p.y);
}

- (void)mouseUp:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_page->mouse_up(p.x, p.y);
}

- (void)mouseMoved:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_page->mouse_moved(p.x, p.y);
}

// A key as KeyboardEvent describes it: its key value and its code.
- (platform::Page::Key)keyFor:(NSEvent*)event {
    platform::Page::Key k{};
    NSEventModifierFlags m = event.modifierFlags;
    k.shift = m & NSEventModifierFlagShift;
    k.control = m & NSEventModifierFlagControl;
    k.alt = m & NSEventModifierFlagOption;
    k.meta = m & NSEventModifierFlagCommand;
    k.repeat = event.type == NSEventTypeKeyDown && event.isARepeat;
    static const std::pair<unsigned short, const char16_t*> special[] = {
        {36, u"Enter"},      {76, u"Enter"},     {48, u"Tab"},       {49, u" "},        {51, u"Backspace"},
        {53, u"Escape"},     {117, u"Delete"},   {123, u"ArrowLeft"}, {124, u"ArrowRight"}, {125, u"ArrowDown"},
        {126, u"ArrowUp"},   {115, u"Home"},     {119, u"End"},       {116, u"PageUp"},   {121, u"PageDown"}};
    static const std::pair<unsigned short, const char16_t*> codes[] = {
        {36, u"Enter"},      {76, u"NumpadEnter"}, {48, u"Tab"},       {49, u"Space"},    {51, u"Backspace"},
        {53, u"Escape"},     {117, u"Delete"},     {123, u"ArrowLeft"}, {124, u"ArrowRight"}, {125, u"ArrowDown"},
        {126, u"ArrowUp"},   {115, u"Home"},       {119, u"End"},       {116, u"PageUp"},   {121, u"PageDown"}};
    for (auto [code, name] : special)
        if (event.keyCode == code) k.key = name;
    for (auto [code, name] : codes)
        if (event.keyCode == code) k.code = name;
    if (k.key.empty()) {
        NSString* chars = event.characters;
        std::u16string text(chars.length, u'\0');
        [chars getCharacters:reinterpret_cast<unichar*>(text.data()) range:NSMakeRange(0, chars.length)];
        k.key = text.empty() ? u"Unidentified" : text;
        NSString* plain = event.charactersIgnoringModifiers.uppercaseString;
        if (plain.length == 1) {
            unichar c = [plain characterAtIndex:0];
            if (c >= 'A' && c <= 'Z') k.code = u"Key" + std::u16string(1, c);
            else if (c >= '0' && c <= '9') k.code = u"Digit" + std::u16string(1, c);
        }
    }
    return k;
}

- (void)keyDown:(NSEvent*)event {
    if (g_page->key_event(true, [self keyFor:event])) [self interpretKeyEvents:@[ event ]];
}

- (void)keyUp:(NSEvent*)event {
    g_page->key_event(false, [self keyFor:event]);
}

- (void)goBack:(id)sender {
    g_page->back();
}

// The Edit menu's commands, sent to the view as first responder.
- (void)cut:(id)sender {
    g_page->command("cut:");
}
- (void)copy:(id)sender {
    g_page->command("copy:");
}
- (void)paste:(id)sender {
    g_page->command("paste:");
}
- (void)selectAll:(id)sender {
    g_page->command("selectAll:");
}

// ---- NSTextInputClient ----

- (void)insertText:(id)string replacementRange:(NSRange)range {
    NSString* text = [string isKindOfClass:[NSAttributedString class]] ? [string string] : string;
    g_page->insert_text(from_ns(text));
}

- (void)doCommandBySelector:(SEL)selector {
    g_page->command(NSStringFromSelector(selector).UTF8String);
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selected replacementRange:(NSRange)range {
}
- (void)unmarkText {
}
- (NSRange)selectedRange {
    return NSMakeRange(NSNotFound, 0);
}
- (NSRange)markedRange {
    return NSMakeRange(NSNotFound, 0);
}
- (BOOL)hasMarkedText {
    return NO;
}
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual {
    return nil;
}
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText {
    return @[];
}
- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual {
    return NSZeroRect;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)point {
    return NSNotFound;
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
        NSMenuItem* edit_item = [NSMenuItem new];
        NSMenu* edit_menu = [[NSMenu alloc] initWithTitle:@"Edit"];
        [edit_menu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
        [edit_menu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
        [edit_menu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
        [edit_menu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
        edit_item.submenu = edit_menu;
        [menu addItem:edit_item];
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
        g_window.acceptsMouseMovedEvents = YES;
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

void page_updated() {
    if (g_window) [(PageView*)g_window.contentView pageUpdated];
}

void scroll_into_view(double top, double bottom) {
    if (g_window) [(PageView*)g_window.contentView scrollIntoViewFrom:top to:bottom];
}

void schedule(double delay, std::function<void()> task) {
    auto* shared = new std::function<void()>(std::move(task));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        (*shared)();
        delete shared;
    });
}

double scroll_top() { return g_window ? [(PageView*)g_window.contentView scrollTop] : 0; }

void scroll_to(double y) {
    if (g_window) [(PageView*)g_window.contentView scrollTo:y];
}

std::u32string clipboard_text() {
    NSString* text = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    return text ? from_ns(text) : U"";
}

void set_clipboard_text(const std::u32string& text) {
    NSPasteboard* board = [NSPasteboard generalPasteboard];
    [board clearContents];
    [board setString:to_ns(text) forType:NSPasteboardTypeString];
}

void alert(const std::string& title, const std::string& message) {
    NSAlert* alert = [NSAlert new];
    alert.messageText = [NSString stringWithUTF8String:title.c_str()];
    alert.informativeText = [NSString stringWithUTF8String:message.c_str()];
    [alert addButtonWithTitle:@"OK"];
    [alert runModal];
}

bool confirm(const std::string& title, const std::string& message, const std::string& go_ahead) {
    NSAlert* alert = [NSAlert new];
    alert.messageText = [NSString stringWithUTF8String:title.c_str()];
    alert.informativeText = [NSString stringWithUTF8String:message.c_str()];
    [alert addButtonWithTitle:[NSString stringWithUTF8String:go_ahead.c_str()]];
    [alert addButtonWithTitle:@"Cancel"];
    return [alert runModal] == NSAlertFirstButtonReturn;
}

}  // namespace platform
