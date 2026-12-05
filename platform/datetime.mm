// Dates for ECMA-402's Intl.DateTimeFormat, from CoreFoundation's
// locales, time zones and date formatter (ICU underneath).

#import <CoreFoundation/CoreFoundation.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <tuple>

#include "js/intl.h"
#include "platform/platform.h"
#include "util/utf8.h"

namespace platform {

namespace {

CFStringRef cf(const std::string& s) {
    return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()), s.size(), kCFStringEncodingUTF8, false);
}

std::string utf8(CFStringRef s) {
    if (!s) return "";
    CFIndex length = CFStringGetLength(s), size = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string out(size, '\0');
    CFStringGetCString(s, out.data(), size, kCFStringEncodingUTF8);
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::u16string utf16(CFStringRef s) {
    std::u16string out(CFStringGetLength(s), u'\0');
    CFStringGetCharacters(s, CFRangeMake(0, out.size()), reinterpret_cast<UniChar*>(out.data()));
    return out;
}

// A locale, its calendar the Gregorian one, as ECMA-402's default.
CFLocaleRef locale_for(const std::string& tag) {
    std::string id = tag;
    for (char& c : id)
        if (c == '-') c = '_';
    CFStringRef name = cf(id + "@calendar=gregorian");
    CFLocaleRef locale = CFLocaleCreate(nullptr, name);
    CFRelease(name);
    return locale;
}

class CoreFoundationDates : public js::intl::Host {
public:
    std::string locale = "en-US", zone = "UTC";

    std::string default_locale() override { return locale; }
    std::string default_time_zone() override { return zone; }

    std::optional<std::string> supported_locale(const std::string& tag) override {
        CFStringRef t = cf(tag);
        CFStringRef canonical = CFLocaleCreateCanonicalLocaleIdentifierFromString(nullptr, t);
        CFRelease(t);
        if (!canonical) return std::nullopt;
        std::string id = utf8(canonical);
        CFRelease(canonical);
        // Its available identifiers use underscores.
        for (char& c : id)
            if (c == '-') c = '_';
        // Known if CoreFoundation has the language.
        std::string language = id.substr(0, id.find('_'));
        CFArrayRef available = CFLocaleCopyAvailableLocaleIdentifiers();
        bool known = false;
        for (CFIndex i = 0; i < CFArrayGetCount(available) && !known; i++) {
            std::string a = utf8(static_cast<CFStringRef>(CFArrayGetValueAtIndex(available, i)));
            known = a == id || a == language;
        }
        CFRelease(available);
        if (!known) return std::nullopt;
        for (char& c : id)
            if (c == '_') c = '-';
        return id;
    }

    // An IANA name CoreFoundation knows, or an offset as ±HH:MM.
    std::optional<std::string> time_zone(const std::string& name) override {
        if (!name.empty() && (name[0] == '+' || name[0] == '-')) {
            int h = 0, m = 0;
            char sign = name[0];
            if (std::sscanf(name.c_str() + 1, "%2d:%2d", &h, &m) < 1 && std::sscanf(name.c_str() + 1, "%2d%2d", &h, &m) < 1)
                return std::nullopt;
            if (h > 23 || m > 59) return std::nullopt;
            char out[8];
            std::snprintf(out, sizeof out, "%c%02d:%02d", sign, h, m);
            return std::string(out);
        }
        std::string upper = name;
        for (char& c : upper) c = static_cast<char>(std::toupper(c));
        if (upper == "UTC" || upper == "ETC/UTC" || upper == "GMT" || upper == "ETC/GMT") return std::string("UTC");
        CFStringRef n = cf(name);
        CFTimeZoneRef z = CFTimeZoneCreateWithName(nullptr, n, true);
        CFRelease(n);
        if (!z) return std::nullopt;
        std::string out = utf8(CFTimeZoneGetName(z));
        CFRelease(z);
        return out;
    }

    std::string pattern_for_skeleton(const std::string& tag, const std::string& skeleton) override {
        CFLocaleRef locale = locale_for(tag);
        CFStringRef t = cf(skeleton);
        CFStringRef pattern = CFDateFormatterCreateDateFormatFromTemplate(nullptr, t, 0, locale);
        CFRelease(t);
        CFRelease(locale);
        std::string out = pattern ? utf8(pattern) : skeleton;
        if (pattern) CFRelease(pattern);
        return out;
    }

    std::string pattern_for_styles(const std::string& tag, int date_style, int time_style) override {
        static const CFDateFormatterStyle styles[] = {kCFDateFormatterNoStyle, kCFDateFormatterShortStyle,
                                                     kCFDateFormatterMediumStyle, kCFDateFormatterLongStyle,
                                                     kCFDateFormatterFullStyle};
        CFLocaleRef locale = locale_for(tag);
        CFDateFormatterRef f = CFDateFormatterCreate(nullptr, locale, styles[date_style], styles[time_style]);
        std::string out = utf8(CFDateFormatterGetFormat(f));
        CFRelease(f);
        CFRelease(locale);
        return out;
    }

    std::u16string format(const std::string& tag, const std::string& time_zone, const std::string& pattern,
                          double time) override {
        auto key = std::make_tuple(tag, time_zone, pattern);
        auto it = formatters_.find(key);
        if (it == formatters_.end()) {
            CFLocaleRef locale = locale_for(tag);
            CFDateFormatterRef f = CFDateFormatterCreate(nullptr, locale, kCFDateFormatterNoStyle, kCFDateFormatterNoStyle);
            CFRelease(locale);
            CFStringRef p = cf(pattern);
            CFDateFormatterSetFormat(f, p);
            CFRelease(p);
            CFTimeZoneRef z = nullptr;
            if (!time_zone.empty() && (time_zone[0] == '+' || time_zone[0] == '-')) {
                int h = std::stoi(time_zone.substr(1, 2)), m = std::stoi(time_zone.substr(4, 2));
                z = CFTimeZoneCreateWithTimeIntervalFromGMT(nullptr, (time_zone[0] == '-' ? -1 : 1) * (h * 3600 + m * 60));
            } else {
                CFStringRef n = cf(time_zone == "UTC" ? "GMT" : time_zone);
                z = CFTimeZoneCreateWithName(nullptr, n, true);
                CFRelease(n);
            }
            if (z) {
                CFDateFormatterSetProperty(f, kCFDateFormatterTimeZone, z);
                CFRelease(z);
            }
            it = formatters_.emplace(key, f).first;
        }
        CFStringRef s = CFDateFormatterCreateStringWithAbsoluteTime(nullptr, it->second,
                                                                    time / 1000 - kCFAbsoluteTimeIntervalSince1970);
        std::u16string out = utf16(s);
        CFRelease(s);
        return out;
    }

private:
    std::map<std::tuple<std::string, std::string, std::string>, CFDateFormatterRef> formatters_;
};

CoreFoundationDates& dates() {
    static CoreFoundationDates d;
    return d;
}

}  // namespace

void use_dates(const std::string& locale, const std::string& time_zone) {
    dates().locale = locale;
    dates().zone = time_zone;
    js::intl::set_host(&dates());
}

std::pair<std::string, std::string> system_locale_and_time_zone() {
    CFArrayRef languages = CFLocaleCopyPreferredLanguages();
    std::string locale = CFArrayGetCount(languages) ? utf8(static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages, 0))) : "en-US";
    CFRelease(languages);
    CFTimeZoneRef zone = CFTimeZoneCopySystem();
    std::string name = utf8(CFTimeZoneGetName(zone));
    CFRelease(zone);
    return {locale, name};
}

}  // namespace platform
