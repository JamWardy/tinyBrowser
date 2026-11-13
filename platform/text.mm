// The font and measuring text, with CoreText.

#import <CoreText/CoreText.h>

#include <unordered_map>

#include "platform/platform.h"
#include "platform/text_internal.h"
#include "util/utf8.h"

namespace platform {

CTFontRef the_font() {
    static CTFontRef font = CTFontCreateWithName(CFSTR("Times"), 16, nullptr);
    return font;
}

CTLineRef make_line(std::u32string_view text, CGColorRef colour) {
    std::string utf8 = util::utf8_encode(text);
    CFStringRef string = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(utf8.data()),
                                                 utf8.size(), kCFStringEncodingUTF8, false);
    const void* keys[] = {kCTFontAttributeName, kCTForegroundColorAttributeName};
    const void* values[] = {the_font(), colour};
    CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, colour ? 2 : 1,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed = CFAttributedStringCreate(nullptr, string, attributes);
    CTLineRef line = CTLineCreateWithAttributedString(attributed);
    CFRelease(attributed);
    CFRelease(attributes);
    CFRelease(string);
    return line;
}

const FontMetrics& font_metrics() {
    static FontMetrics metrics = [] {
        CTFontRef font = the_font();
        // CoreText's y goes up, so the underline's position is negative.
        return FontMetrics{CTFontGetAscent(font), CTFontGetDescent(font), CTFontGetLeading(font),
                           -CTFontGetUnderlinePosition(font), CTFontGetUnderlineThickness(font)};
    }();
    return metrics;
}

double text_width(std::u32string_view text) {
    // Layout measures the same words again on every resize.
    static std::unordered_map<std::u32string, double> cache;
    std::u32string key(text);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    CTLineRef line = make_line(text, nullptr);
    double width = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
    CFRelease(line);
    cache.emplace(std::move(key), width);
    return width;
}

}  // namespace platform
