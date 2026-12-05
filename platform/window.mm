// The window: the app and its menus, the URL box, and a view that draws
// the page's display list, scrolls, and passes on the mouse, typing,
// going back and reloading.

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>

#include "platform/platform.h"
#include "platform/internal.h"
#include "util/utf8.h"

namespace {

platform::WindowClient* g_client = nullptr;
NSWindow* g_window = nil;
std::string g_title = "tinybrowser";
NSTextField* g_url_field = nil;
std::string g_url;
// Typed in since it last showed g_url, while it had focus.
bool g_url_edited = false;

std::u32string from_ns(NSString* s) { return util::utf8_decode(s.UTF8String ? s.UTF8String : ""); }
NSString* to_ns(const std::u32string& s) { return [NSString stringWithUTF8String:util::utf8_encode(s).c_str()]; }

}  // namespace

// Typing reaches the page through Cocoa's text input (NSTextInputClient),
// so the system's key bindings turn keys into text and commands. There's
// no marked text: a dead key's accent isn't shown until its letter is
// typed.
@interface PageView : NSView <NSTextInputClient, NSDraggingSource>
- (void)pageChanged;
- (void)pageUpdated;
- (void)scrollIntoViewFrom:(double)top to:(double)bottom;
- (double)scrollTop;
- (void)scrollTo:(double)y;
@end

static PageView* g_view = nil;
@class UrlBox;
// Kept here, as the field and the menu hold it weakly.
static UrlBox* g_url_box = nil;

@implementation PageView {
    double scroll_;
@public
    // The last mouse event, which a drag the page starts begins from.
    NSEvent* last_mouse_;
    // What the page last answered for a drag over it.
    NSDragOperation drag_operation_;
}

// ---- Drags onto the page (NSDraggingDestination) ----

// The page's own drags carry this type, so they're known as its own.
static NSPasteboardType const kPageDragType = @"com.tinybrowser.page-drag";
// A page drag's session keeps the operations it allows under this.
static char kAllowedKey;

- (BOOL)dragHasFiles:(id<NSDraggingInfo>)info {
    return [info.draggingPasteboard canReadObjectForClasses:@[ NSURL.class ]
                                                    options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
}

- (NSDragOperation)dragUpdate:(id<NSDraggingInfo>)info {
    NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    bool from_page = [info.draggingPasteboard.types containsObject:kPageDragType];
    g_client->drag_over(p.x, p.y + scroll_, from_page, [self dragHasFiles:info], info.draggingSourceOperationMask);
    // macOS wants an answer now; the page's comes back later, as Chrome
    // answers with the last one it had.
    return drag_operation_;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    drag_operation_ = NSDragOperationNone;
    return [self dragUpdate:info];
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return [self dragUpdate:info]; }
- (void)draggingExited:(id<NSDraggingInfo>)info { g_client->drag_exited(); }

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    std::vector<std::string> paths;
    NSArray<NSURL*>* urls = [info.draggingPasteboard readObjectsForClasses:@[ NSURL.class ]
                                                                   options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    for (NSURL* url in urls) paths.push_back(url.path.UTF8String);
    g_client->drop(p.x, p.y + scroll_, std::move(paths));
    return drag_operation_ != NSDragOperationNone;
}

// ---- Drags from the page (NSDraggingSource) ----

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    NSNumber* allowed = objc_getAssociatedObject(session, &kAllowedKey);
    return static_cast<NSDragOperation>(allowed.unsignedIntegerValue);
}

- (void)draggingSession:(NSDraggingSession*)session
           endedAtPoint:(NSPoint)point
              operation:(NSDragOperation)operation {
    g_client->drag_ended(static_cast<unsigned>(operation));
}

// Top-left origin, as the page's coordinates have.
- (BOOL)isFlipped {
    return YES;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

// Every change to the scroll position goes through here, so the page
// hears of each.
- (void)setScroll:(double)y {
    double most = std::max(0.0, g_client->height() - self.bounds.size.height);
    y = std::clamp(y, 0.0, most);
    if (y != scroll_) {
        scroll_ = y;
        g_client->scrolled(y);
    }
    [self setNeedsDisplay:YES];
}

- (void)pageChanged {
    g_client->layout(self.bounds.size.width, self.bounds.size.height);
    [self setScroll:0];
}

- (void)pageUpdated {
    g_client->layout(self.bounds.size.width, self.bounds.size.height);
    [self setScroll:scroll_];
}

- (void)scrollIntoViewFrom:(double)top to:(double)bottom {
    double height = self.bounds.size.height;
    if (top < scroll_) [self setScroll:top];
    else if (bottom > scroll_ + height) [self setScroll:bottom - height];
}

- (double)scrollTop {
    return scroll_;
}

- (void)scrollTo:(double)y {
    [self setScroll:y];
}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    g_client->layout(size.width, size.height);
    [self setScroll:scroll_];
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextFillRect(context, NSRectToCGRect(dirty));
    CGContextTranslateCTM(context, 0, -scroll_);
    double top = scroll_ + dirty.origin.y;
    platform::draw(context, g_client->display_list(), scroll_, self.bounds.size.height, top, top + dirty.size.height);
}

- (void)scrollWheel:(NSEvent*)event {
    double dy = event.scrollingDeltaY;
    // A mouse wheel gives lines, a trackpad points.
    if (!event.hasPreciseScrollingDeltas) dy *= 16;
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    g_client->wheel(point.x, point.y + scroll_, dy, [self, dy] { [self setScroll:scroll_ - dy]; });
}

- (NSPoint)pagePoint:(NSEvent*)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    return NSMakePoint(point.x, point.y + scroll_);
}

- (void)mouseDown:(NSEvent*)event {
    last_mouse_ = event;
    NSPoint p = [self pagePoint:event];
    g_client->mouse_down(p.x, p.y, static_cast<int>(event.clickCount),
                       (event.modifierFlags & NSEventModifierFlagShift) != 0);
}

- (void)mouseDragged:(NSEvent*)event {
    last_mouse_ = event;
    NSPoint p = [self pagePoint:event];
    g_client->mouse_dragged(p.x, p.y);
}

- (void)mouseUp:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_client->mouse_up(p.x, p.y);
}

- (void)mouseMoved:(NSEvent*)event {
    NSPoint p = [self pagePoint:event];
    g_client->mouse_moved(p.x, p.y);
}

- (void)mouseExited:(NSEvent*)event {
    g_client->mouse_exited();
}

// One tracking area over the whole view, for mouseExited:.
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea* area in self.trackingAreas) [self removeTrackingArea:area];
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                                           NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
}

// A key as KeyboardEvent describes it: its key value and its code.
- (platform::WindowClient::Key)keyFor:(NSEvent*)event {
    platform::WindowClient::Key k{};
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
    g_client->key_event(true, [self keyFor:event], [self, event] { [self interpretKeyEvents:@[ event ]]; });
}

- (void)keyUp:(NSEvent*)event {
    g_client->key_event(false, [self keyFor:event], nullptr);
}

- (void)goBack:(id)sender {
    g_client->back();
}

- (void)reload:(id)sender {
    g_client->reload();
}

// The Edit menu's commands, sent to the view as first responder.
- (void)cut:(id)sender {
    g_client->command("cut:");
}
- (void)copy:(id)sender {
    g_client->command("copy:");
}
- (void)paste:(id)sender {
    g_client->command("paste:");
}
- (void)selectAll:(id)sender {
    g_client->command("selectAll:");
}

// ---- NSTextInputClient ----

- (void)insertText:(id)string replacementRange:(NSRange)range {
    NSString* text = [string isKindOfClass:[NSAttributedString class]] ? [string string] : string;
    g_client->insert_text(from_ns(text));
}

- (void)doCommandBySelector:(SEL)selector {
    g_client->command(NSStringFromSelector(selector).UTF8String);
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

// The URL box's Enter and Escape, and ⌘L.
@interface UrlBox : NSObject <NSTextFieldDelegate>
@property(weak) NSView* page;
- (void)focusLocation:(id)sender;
@end

@implementation UrlBox

- (void)showUrl {
    g_url_edited = false;
    g_url_field.stringValue = [NSString stringWithUTF8String:g_url.c_str()];
    g_url_field.textColor = NSColor.labelColor;
}

- (void)focusLocation:(id)sender {
    // Focusing a text field selects all its text.
    [g_window makeFirstResponder:g_url_field];
}

- (void)controlTextDidChange:(NSNotification*)note {
    g_url_edited = true;
    g_url_field.textColor = NSColor.labelColor;
}

// Leaving the box keeps what was typed, but the next URL replaces it.
- (void)controlTextDidEndEditing:(NSNotification*)note {
    g_url_edited = false;
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*)view doCommandBySelector:(SEL)command {
    if (command == @selector(insertNewline:)) {
        if (!g_client->open_typed(g_url_field.stringValue.UTF8String)) {
            g_url_field.textColor = NSColor.systemRedColor;
            return YES;
        }
        [g_window makeFirstResponder:self.page];
        return YES;
    }
    if (command == @selector(cancelOperation:)) {
        [self showUrl];
        [g_window makeFirstResponder:self.page];
        return YES;
    }
    return NO;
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

bool prefers_reduced_motion() { return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion; }

void run(WindowClient& client) {
    g_client = &client;
    @autoreleasepool {
        [NSWorkspace.sharedWorkspace.notificationCenter
            addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                        object:nil
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification*) { g_client->display_options_changed(); }];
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
        UrlBox* url_box = g_url_box = [UrlBox new];
        NSMenuItem* file_item = [NSMenuItem new];
        NSMenu* file_menu = [[NSMenu alloc] initWithTitle:@"File"];
        [file_menu addItemWithTitle:@"Open Location" action:@selector(focusLocation:) keyEquivalent:@"l"].target = url_box;
        file_item.submenu = file_menu;
        [menu addItem:file_item];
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
        // Sent to the page's view even while the URL box has focus.
        NSMenuItem* back = [go_menu addItemWithTitle:@"Back" action:@selector(goBack:) keyEquivalent:@"["];
        NSMenuItem* reload = [go_menu addItemWithTitle:@"Reload" action:@selector(reload:) keyEquivalent:@"r"];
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
        // The toolbar with the URL box along the top, the page below it.
        constexpr double kToolbar = 36;
        NSView* content = [[NSView alloc] initWithFrame:frame];
        g_window.contentView = content;
        PageView* view = [[PageView alloc]
            initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height - kToolbar)];
        view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [content addSubview:view];
        g_view = view;
        [view registerForDraggedTypes:@[ NSPasteboardTypeFileURL, kPageDragType ]];
        back.target = view;
        reload.target = view;
        NSBox* line = [[NSBox alloc] initWithFrame:NSMakeRect(0, frame.size.height - kToolbar, frame.size.width, 1)];
        line.boxType = NSBoxSeparator;
        line.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [content addSubview:line];
        g_url_field = [[NSTextField alloc]
            initWithFrame:NSMakeRect(8, frame.size.height - kToolbar + 6, frame.size.width - 16, 24)];
        g_url_field.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        g_url_field.bezelStyle = NSTextFieldRoundedBezel;
        g_url_field.placeholderString = @"URL";
        g_url_field.stringValue = [NSString stringWithUTF8String:g_url.c_str()];
        url_box.page = view;
        g_url_field.delegate = url_box;
        [content addSubview:g_url_field];
        [g_window makeFirstResponder:view];
        [view pageChanged];
        [g_window center];
        [g_window makeKeyAndOrderFront:nil];
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
}

void set_url(const std::string& url) {
    g_url = url;
    if (g_url_field && !g_url_edited) {
        g_url_field.stringValue = [NSString stringWithUTF8String:url.c_str()];
        g_url_field.textColor = NSColor.labelColor;
    }
}

namespace {
NSCursor* g_cursor = nil;

// macOS's own cursors for CSS's; those it has none for are the arrow.
NSCursor* ns_cursor(css::MouseCursor c) {
    using C = css::MouseCursor;
    switch (c) {
    case C::Pointer: return NSCursor.pointingHandCursor;
    case C::Text: return NSCursor.IBeamCursor;
    case C::VerticalText: return NSCursor.IBeamCursorForVerticalLayout;
    case C::Crosshair: return NSCursor.crosshairCursor;
    case C::NotAllowed:
    case C::NoDrop: return NSCursor.operationNotAllowedCursor;
    case C::Grab: return NSCursor.openHandCursor;
    case C::Grabbing: return NSCursor.closedHandCursor;
    case C::Copy: return NSCursor.dragCopyCursor;
    case C::Alias: return NSCursor.dragLinkCursor;
    case C::ContextMenu: return NSCursor.contextualMenuCursor;
    case C::EResize: return NSCursor.resizeRightCursor;
    case C::WResize: return NSCursor.resizeLeftCursor;
    case C::EwResize:
    case C::ColResize: return NSCursor.resizeLeftRightCursor;
    case C::NResize: return NSCursor.resizeUpCursor;
    case C::SResize: return NSCursor.resizeDownCursor;
    case C::NsResize:
    case C::RowResize: return NSCursor.resizeUpDownCursor;
    case C::None: {
        // A cursor with no pixels.
        static NSCursor* none = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(1, 1)]
                                                        hotSpot:NSZeroPoint];
        return none;
    }
    default: return NSCursor.arrowCursor;
    }
}
}  // namespace

void set_cursor(css::MouseCursor cursor) {
    g_cursor = ns_cursor(cursor);
    [g_cursor set];
}

void set_tooltip(const std::u16string& text) {
    if (!g_window) return;
    NSString* s = [[NSString alloc] initWithCharacters:reinterpret_cast<const unichar*>(text.data()) length:text.size()];
    g_view.toolTip = text.empty() ? nil : s;
}

void set_title(const std::string& title) {
    g_title = title;
    if (g_window) g_window.title = [NSString stringWithUTF8String:title.c_str()];
}

void page_changed() {
    if (g_window) [g_view pageChanged];
}

void page_updated() {
    if (g_window) [g_view pageUpdated];
}

void scroll_into_view(double top, double bottom) {
    if (g_window) [g_view scrollIntoViewFrom:top to:bottom];
}

void schedule(double delay, std::function<void()> task) {
    auto* shared = new std::function<void()>(std::move(task));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        (*shared)();
        delete shared;
    });
}

double scroll_top() { return g_window ? [g_view scrollTop] : 0; }

void scroll_to(double y) {
    if (g_window) [g_view scrollTo:y];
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

void choose_files(bool multiple, const std::vector<std::u16string>& accept,
                  std::function<void(std::vector<std::string>)> done) {
    if (!g_window) return done({});
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = multiple;
    // accept's tokens as types: a MIME type, image/* and the like, or an
    // extension. Ones macOS doesn't know are left out; none known means
    // any file.
    NSMutableArray<UTType*>* types = [NSMutableArray array];
    for (const std::u16string& token : accept) {
        NSString* t = [[NSString stringWithCharacters:reinterpret_cast<const unichar*>(token.data()) length:token.size()]
            stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet].lowercaseString;
        UTType* type = nil;
        if ([t isEqualToString:@"image/*"]) type = UTTypeImage;
        else if ([t isEqualToString:@"audio/*"]) type = UTTypeAudio;
        else if ([t isEqualToString:@"video/*"]) type = UTTypeMovie;
        else if ([t hasPrefix:@"."]) type = [UTType typeWithFilenameExtension:[t substringFromIndex:1]];
        else type = [UTType typeWithMIMEType:t];
        if (type) [types addObject:type];
    }
    if (types.count) panel.allowedContentTypes = types;
    auto shared = std::make_shared<std::function<void(std::vector<std::string>)>>(std::move(done));
    [panel beginSheetModalForWindow:g_window
                  completionHandler:^(NSModalResponse result) {
                      std::vector<std::string> paths;
                      if (result == NSModalResponseOK)
                          for (NSURL* url in panel.URLs) paths.push_back(url.path.UTF8String);
                      (*shared)(std::move(paths));
                  }];
}

std::string mime_type_for(const std::string& path) {
    NSString* extension = [NSString stringWithUTF8String:path.c_str()].pathExtension;
    UTType* type = [UTType typeWithFilenameExtension:extension];
    NSString* mime = type.preferredMIMEType;
    return mime ? mime.UTF8String : "";
}

void start_drag(const paint::DisplayList& image, paint::Rect bounds, double x, double y, unsigned allowed) {
    if (!g_view || !g_view->last_mouse_) return;
    // The image, drawn as the window would draw that part of the page,
    // at the screen's scale, three quarters opaque as Blink's drag images
    // are.
    double scale = g_window.backingScaleFactor;
    size_t w = std::max<size_t>(1, static_cast<size_t>(std::ceil(bounds.width * scale)));
    size_t h = std::max<size_t>(1, static_cast<size_t>(std::ceil(bounds.height * scale)));
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(nullptr, w, h, 8, 0, space, kCGImageAlphaPremultipliedLast);
    CGContextTranslateCTM(context, 0, h);
    CGContextScaleCTM(context, scale, -scale);
    CGContextTranslateCTM(context, -bounds.x, -bounds.y);
    CGContextSetAlpha(context, 0.75);
    CGContextBeginTransparencyLayer(context, nullptr);
    draw(context, image, 0, bounds.height, -1e300, 1e300);
    CGContextEndTransparencyLayer(context);
    CGImageRef cg = CGBitmapContextCreateImage(context);
    NSImage* picture = [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(bounds.width, bounds.height)];
    CGImageRelease(cg);
    CGContextRelease(context);
    CGColorSpaceRelease(space);

    NSPasteboardItem* item = [NSPasteboardItem new];
    [item setString:@"" forType:kPageDragType];
    NSDraggingItem* dragging = [[NSDraggingItem alloc] initWithPasteboardWriter:item];
    // The image where the element is under the pointer, in the view's
    // flipped coordinates.
    double top = bounds.y - [g_view scrollTop];
    dragging.draggingFrame = NSMakeRect(bounds.x, top, bounds.width, bounds.height);
    dragging.imageComponentsProvider = ^NSArray<NSDraggingImageComponent*>* {
        NSDraggingImageComponent* c = [NSDraggingImageComponent draggingImageComponentWithKey:NSDraggingImageComponentIconKey];
        c.contents = picture;
        c.frame = NSMakeRect(0, 0, bounds.width, bounds.height);
        return @[ c ];
    };
    (void)x;
    (void)y;
    NSDraggingSession* session = [g_view beginDraggingSessionWithItems:@[ dragging ] event:g_view->last_mouse_ source:g_view];
    objc_setAssociatedObject(session, &kAllowedKey, @(allowed), OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    session.animatesToStartingPositionsOnCancelOrFail = YES;
}

void set_drag_operation(unsigned operation) {
    if (g_view) g_view->drag_operation_ = operation;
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
