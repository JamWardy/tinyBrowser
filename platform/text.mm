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
    bool hidden;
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

FontMetrics metrics_of(CTFontRef font) {
    return {CTFontGetAscent(font),    CTFontGetDescent(font),
            CTFontGetLeading(font),   CTFontGetXHeight(font),
            // CoreText's y goes up, so this is negative.
            -CTFontGetUnderlinePosition(font), CTFontGetUnderlineThickness(font)};
}

struct WebFont {
    CFDataRef data;
    CTFontDescriptorRef descriptor;
};
std::vector<WebFont>& web_fonts() {
    static std::vector<WebFont> list;
    return list;
}

}  // namespace

CTFontRef font_ref(paint::FontId id) { return fonts()[id].font; }

// font-variant-numeric's OpenType features (CSS Fonts 4 section 6.7).
CTFontRef with_features(CTFontRef font, double size, unsigned features) {
    if (!features) return font;
    static const std::pair<unsigned, const char*> tags[] = {
        {css::kLiningNums, "lnum"}, {css::kOldstyleNums, "onum"}, {css::kProportionalNums, "pnum"},
        {css::kTabularNums, "tnum"}, {css::kDiagonalFractions, "frac"}, {css::kStackedFractions, "afrc"},
        {css::kOrdinal, "ordn"}, {css::kSlashedZero, "zero"}};
    CFMutableArrayRef settings = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    for (auto [bit, tag] : tags) {
        if (!(features & bit)) continue;
        CFStringRef name = CFStringCreateWithCString(nullptr, tag, kCFStringEncodingASCII);
        int one = 1;
        CFNumberRef value = CFNumberCreate(nullptr, kCFNumberIntType, &one);
        const void* keys[] = {kCTFontOpenTypeFeatureTag, kCTFontOpenTypeFeatureValue};
        const void* values[] = {name, value};
        CFDictionaryRef setting = CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                                     &kCFTypeDictionaryValueCallBacks);
        CFArrayAppendValue(settings, setting);
        CFRelease(setting);
        CFRelease(value);
        CFRelease(name);
    }
    const void* keys[] = {kCTFontFeatureSettingsAttribute};
    const void* values[] = {settings};
    CFDictionaryRef attributes =
        CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef descriptor = CTFontDescriptorCreateWithAttributes(attributes);
    CTFontRef featured = CTFontCreateCopyWithAttributes(font, size, nullptr, descriptor);
    CFRelease(descriptor);
    CFRelease(attributes);
    CFRelease(settings);
    CFRelease(font);
    return featured;
}

paint::FontId font_for(const std::vector<css::FontFamily>& families, double size, int weight, bool italic,
                       bool hidden, unsigned features) {
    static std::map<std::tuple<std::vector<std::u32string>, double, int, bool, bool, unsigned>, paint::FontId> cache;
    std::vector<std::u32string> key_families;
    for (const auto& f : families) key_families.push_back((f.generic ? U"g:" : U"n:") + f.name);
    auto key = std::make_tuple(key_families, size, weight >= 600, italic, hidden, features);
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
    font = with_features(font, size, features);
    fonts().push_back({{families, size, weight, italic, std::nullopt, features}, font, hidden, metrics_of(font), {}});
    paint::FontId id = static_cast<paint::FontId>(fonts().size() - 1);
    cache[key] = id;
    return id;
}

bool font_hidden(paint::FontId id) { return fonts()[id].hidden; }

bool family_installed(std::u32string_view name) {
    static std::map<std::u32string, bool> known;
    std::u32string key = lowered(std::u32string(name));
    if (auto it = known.find(key); it != known.end()) return it->second;
    CTFontRef font = family_font(name, 12);
    if (font) CFRelease(font);
    return known[key] = font != nullptr;
}

std::optional<int> add_web_font(std::string data) {
    CFDataRef bytes = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(data.data()), data.size());
    CTFontDescriptorRef descriptor = CTFontManagerCreateFontDescriptorFromData(bytes);
    if (!descriptor) {
        CFRelease(bytes);
        return std::nullopt;
    }
    web_fonts().push_back({bytes, descriptor});
    return static_cast<int>(web_fonts().size() - 1);
}

paint::FontId web_font_for(int web_font, double size, int weight, unsigned features) {
    static std::map<std::tuple<int, double, int, unsigned>, paint::FontId> cache;
    auto key = std::make_tuple(web_font, size, weight, features);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    CTFontRef font = CTFontCreateWithFontDescriptor(web_fonts()[web_font].descriptor, size, nullptr);
    // The weight axis, if it has one, at the weight asked for, which
    // CoreText keeps within the axis's own range.
    constexpr uint32_t kWght = 'wght';
    if (CFArrayRef axes = CTFontCopyVariationAxes(font)) {
        for (CFIndex i = 0; i < CFArrayGetCount(axes); i++) {
            auto axis = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(axes, i));
            auto id = static_cast<CFNumberRef>(CFDictionaryGetValue(axis, kCTFontVariationAxisIdentifierKey));
            uint32_t tag = 0;
            CFNumberGetValue(id, kCFNumberSInt32Type, &tag);
            if (tag != kWght) continue;
            double value = weight;
            CFNumberRef number = CFNumberCreate(nullptr, kCFNumberDoubleType, &value);
            const void* keys[] = {id};
            const void* values[] = {number};
            CFDictionaryRef variation = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
            const void* akeys[] = {kCTFontVariationAttribute};
            const void* avalues[] = {variation};
            CFDictionaryRef attributes = CFDictionaryCreate(nullptr, akeys, avalues, 1, &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
            CTFontDescriptorRef varied = CTFontDescriptorCreateWithAttributes(attributes);
            CTFontRef with_weight = CTFontCreateCopyWithAttributes(font, size, nullptr, varied);
            CFRelease(varied);
            CFRelease(attributes);
            CFRelease(variation);
            CFRelease(number);
            CFRelease(font);
            font = with_weight;
        }
        CFRelease(axes);
    }
    font = with_features(font, size, features);
    fonts().push_back({{{}, size, weight, false, web_font, features}, font, false, metrics_of(font), {}});
    paint::FontId id = static_cast<paint::FontId>(fonts().size() - 1);
    cache[key] = id;
    return id;
}

const FontMetrics& font_metrics(paint::FontId id) { return fonts()[id].metrics; }

const FontRequest& font_request(paint::FontId id) { return fonts()[id].request; }

CTLineRef make_line(std::u32string_view text, paint::FontId font, CGColorRef colour, double letter_spacing) {
    CFStringRef string = cf_string(text);
    // Letter spacing is CoreText's kern, added after each character.
    CFNumberRef kern = CFNumberCreate(nullptr, kCFNumberDoubleType, &letter_spacing);
    const void* keys[] = {kCTFontAttributeName, kCTKernAttributeName, kCTForegroundColorAttributeName};
    const void* values[] = {font_ref(font), kern, colour};
    CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, values, colour ? 3 : 2,
                                                    &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
    CFRelease(kern);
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
