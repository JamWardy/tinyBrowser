// Fonts and measuring text, with CoreText.

#import <CoreText/CoreText.h>

#include <map>
#include <unordered_map>

#include "platform/platform.h"
#include "platform/internal.h"
#include "util/utf8.h"

namespace platform {

namespace {

struct LoadedFont {
    FontRequest request;
    CTFontRef font;
    FontMetrics metrics;
    std::unordered_map<std::u32string, double> widths;  // layout measures the same words often
};

std::vector<LoadedFont>& fonts() {
    static std::vector<LoadedFont> list;
    return list;
}

CFStringRef cf_string(std::u32string_view text) {
    std::string utf8 = util::utf8_encode(text);
    return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(utf8.data()), utf8.size(),
                                   kCFStringEncodingUTF8, false);
}

std::u32string lowered(std::u32string s) {
    for (char32_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

// The installed family of this name, or null.
CTFontRef family_font(std::u32string_view family, double size) {
    CFStringRef name = cf_string(family);
    const void* keys[] = {kCTFontFamilyNameAttribute};
    const void* values[] = {name};
    CFDictionaryRef attributes =
        CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef descriptor = CTFontDescriptorCreateWithAttributes(attributes);
    CTFontRef font = CTFontCreateWithFontDescriptor(descriptor, size, nullptr);
    CFRelease(descriptor);
    CFRelease(attributes);
    // CoreText gives a fallback for a name it doesn't have; that isn't a
    // match.
    CFStringRef got = CTFontCopyFamilyName(font);
    bool same = CFStringCompare(got, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    CFRelease(got);
    CFRelease(name);
    if (same) return font;
    CFRelease(font);
    return nullptr;
}

CTFontRef find_font(const std::vector<css::FontFamily>& families, double size) {
    for (const auto& f : families) {
        std::u32string name = f.generic ? f.name : lowered(f.name);
        if ((f.generic && name == U"system-ui") || name == U"-apple-system" || name == U"blinkmacsystemfont")
            return CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, nullptr);
        if (f.generic) {
            const char32_t* mapped = name == U"sans-serif" || name == U"ui-sans-serif" ? U"Helvetica"
                                   : name == U"monospace" || name == U"ui-monospace" ? U"Menlo"
                                   : name == U"cursive" ? U"Apple Chancery"
                                   : name == U"fantasy" ? U"Papyrus" : U"Times";
            if (CTFontRef font = family_font(mapped, size)) return font;
            continue;
        }
        if (CTFontRef font = family_font(f.name, size)) return font;
    }
    return family_font(U"Times", size);
}

}  // namespace

CTFontRef font_ref(paint::FontId id) { return fonts()[id].font; }

paint::FontId font_for(const std::vector<css::FontFamily>& families, double size, int weight, bool italic) {
    static std::map<std::tuple<std::vector<std::u32string>, double, int, bool>, paint::FontId> cache;
    std::vector<std::u32string> key_families;
    for (const auto& f : families) key_families.push_back((f.generic ? U"g:" : U"n:") + f.name);
    auto key = std::make_tuple(key_families, size, weight >= 600, italic);
    if (auto it = cache.find(key); it != cache.end()) return it->second;

    CTFontRef font = find_font(families, size);
    CTFontSymbolicTraits traits = (weight >= 600 ? kCTFontBoldTrait : 0) | (italic ? kCTFontItalicTrait : 0);
    if (traits) {
        // A family without the bold or italic face keeps its regular one.
        if (CTFontRef styled = CTFontCreateCopyWithSymbolicTraits(font, size, nullptr, traits, traits)) {
            CFRelease(font);
            font = styled;
        }
    }
    FontMetrics metrics{CTFontGetAscent(font),    CTFontGetDescent(font),
                        CTFontGetLeading(font),   CTFontGetXHeight(font),
                        // CoreText's y goes up, so this is negative.
                        -CTFontGetUnderlinePosition(font), CTFontGetUnderlineThickness(font)};
    fonts().push_back({{families, size, weight, italic}, font, metrics, {}});
    paint::FontId id = static_cast<paint::FontId>(fonts().size() - 1);
    cache[key] = id;
    return id;
}

const FontMetrics& font_metrics(paint::FontId id) { return fonts()[id].metrics; }

const FontRequest& font_request(paint::FontId id) { return fonts()[id].request; }

CTLineRef make_line(std::u32string_view text, paint::FontId font, CGColorRef colour) {
    CFStringRef string = cf_string(text);
    const void* keys[] = {kCTFontAttributeName, kCTForegroundColorAttributeName};
    const void* values[] = {font_ref(font), colour};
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

double text_width(paint::FontId font, std::u32string_view text) {
    auto& widths = fonts()[font].widths;
    std::u32string key(text);
    if (auto it = widths.find(key); it != widths.end()) return it->second;
    CTLineRef line = make_line(text, font, nullptr);
    double width = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
    CFRelease(line);
    widths.emplace(std::move(key), width);
    return width;
}

}  // namespace platform
