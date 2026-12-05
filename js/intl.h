#pragma once

// What ECMA-402's Intl.DateTimeFormat asks of its host: locales, time
// zones and the patterns dates are formatted with, which tinybrowser's
// platform gives from CoreFoundation (platform/datetime.mm).

#include <optional>
#include <string>

namespace js::intl {

class Host {
public:
    virtual ~Host() = default;
    // The default locale and time zone, as BCP 47 and IANA names.
    virtual std::string default_locale() = 0;
    virtual std::string default_time_zone() = 0;
    // A locale tag the host has data for, canonicalised, or nullopt.
    virtual std::optional<std::string> supported_locale(const std::string& tag) = 0;
    // An IANA time zone name, or an offset such as "+01:00", as the host
    // knows it, or nullopt.
    virtual std::optional<std::string> time_zone(const std::string& name) = 0;
    // A pattern (LDML's) for a skeleton of fields in a locale, as
    // CLDR's availableFormats choose it.
    virtual std::string pattern_for_skeleton(const std::string& locale, const std::string& skeleton) = 0;
    // A pattern for date and time styles, 0 for none and 1 to 4 for
    // short, medium, long and full.
    virtual std::string pattern_for_styles(const std::string& locale, int date_style, int time_style) = 0;
    // A time, in milliseconds since the epoch, formatted with a pattern.
    virtual std::u16string format(const std::string& locale, const std::string& time_zone, const std::string& pattern,
                                  double time) = 0;
};

void set_host(Host* host);

}  // namespace js::intl
