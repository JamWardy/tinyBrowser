// Date (21.4): a time value in milliseconds since 1970 UTC, local time
// from the C library's time zone.

#include <chrono>
#include <cmath>
#include <ctime>

#include "js/builtins/internal.h"

namespace js {

namespace {

constexpr double kMsPerDay = 86400000;

double day(double t) { return std::floor(t / kMsPerDay); }
double time_within_day(double t) { return std::fmod(std::fmod(t, kMsPerDay) + kMsPerDay, kMsPerDay); }
double days_in_year(double y) {
    if (std::fmod(y, 4) != 0) return 365;
    if (std::fmod(y, 100) != 0) return 366;
    if (std::fmod(y, 400) != 0) return 365;
    return 366;
}
double day_from_year(double y) {
    return 365 * (y - 1970) + std::floor((y - 1969) / 4) - std::floor((y - 1901) / 100) + std::floor((y - 1601) / 400);
}
double time_from_year(double y) { return kMsPerDay * day_from_year(y); }
double year_from_time(double t) {
    double y = std::floor(t / (kMsPerDay * 365.2425)) + 1970;
    while (time_from_year(y) > t) y--;
    while (time_from_year(y + 1) <= t) y++;
    return y;
}
bool leap(double t) { return days_in_year(year_from_time(t)) == 366; }
double day_within_year(double t) { return day(t) - day_from_year(year_from_time(t)); }
const int kMonthStarts[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
double month_start(int m, bool is_leap) { return kMonthStarts[m] + (is_leap && m >= 2 ? 1 : 0); }
double month_from_time(double t) {
    double d = day_within_year(t);
    bool l = leap(t);
    for (int m = 0; m < 12; m++)
        if (d < month_start(m + 1, l)) return m;
    return 11;
}
double date_from_time(double t) { return day_within_year(t) - month_start(static_cast<int>(month_from_time(t)), leap(t)) + 1; }
double week_day(double t) { return std::fmod(std::fmod(day(t) + 4, 7) + 7, 7); }
double hour_from_time(double t) { return std::floor(time_within_day(t) / 3600000); }
double min_from_time(double t) { return std::fmod(std::floor(time_within_day(t) / 60000), 60); }
double sec_from_time(double t) { return std::fmod(std::floor(time_within_day(t) / 1000), 60); }
double ms_from_time(double t) { return std::fmod(time_within_day(t), 1000); }

double make_time(double h, double m, double s, double ms) {
    if (!std::isfinite(h) || !std::isfinite(m) || !std::isfinite(s) || !std::isfinite(ms)) return NAN;
    return std::trunc(h) * 3600000 + std::trunc(m) * 60000 + std::trunc(s) * 1000 + std::trunc(ms);
}
double make_day(double year, double month, double date) {
    if (!std::isfinite(year) || !std::isfinite(month) || !std::isfinite(date)) return NAN;
    double y = std::trunc(year), m = std::trunc(month), dt = std::trunc(date);
    double ym = y + std::floor(m / 12);
    if (std::abs(ym) > 400000) return NAN;
    int mn = static_cast<int>(std::fmod(std::fmod(m, 12) + 12, 12));
    double t = time_from_year(ym);
    return day(t) + month_start(mn, days_in_year(ym) == 366) + dt - 1;
}
double make_date(double d, double t) {
    if (!std::isfinite(d) || !std::isfinite(t)) return NAN;
    return d * kMsPerDay + t;
}
double time_clip(double t) {
    if (!std::isfinite(t) || std::abs(t) > 8.64e15) return NAN;
    return std::trunc(t) + 0.0;
}

// The local time zone's offset at a UTC time, in milliseconds.
double offset_at_utc(double t) {
    if (!std::isfinite(t)) return 0;
    time_t seconds = static_cast<time_t>(std::floor(t / 1000));
    struct tm local;
    localtime_r(&seconds, &local);
    return static_cast<double>(local.tm_gmtoff) * 1000;
}
double local_time(double t) { return t + offset_at_utc(t); }
// UTC(t) for a local time: the offset that lands back on it.
double utc(double t) {
    if (!std::isfinite(t)) return NAN;
    double guess = t - offset_at_utc(t);
    return t - offset_at_utc(guess);
}

std::string pad(double n, int width) {
    std::string s = std::to_string(static_cast<long long>(std::abs(n)));
    while (static_cast<int>(s.size()) < width) s = "0" + s;
    return (n < 0 ? "-" : "") + s;
}

const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::string year_text(double y) { return y >= 0 ? pad(y, 4) : "-" + pad(-y, 6); }

std::string date_string(double tv) {
    return std::string(kDays[static_cast<int>(week_day(tv))]) + " " + kMonths[static_cast<int>(month_from_time(tv))] + " " +
           pad(date_from_time(tv), 2) + " " + year_text(year_from_time(tv));
}

std::string time_zone_string(double t) {
    double offset = offset_at_utc(t) / 60000;
    std::string sign = offset >= 0 ? "+" : "-";
    offset = std::abs(offset);
    time_t seconds = static_cast<time_t>(std::floor(t / 1000));
    struct tm local;
    localtime_r(&seconds, &local);
    std::string name = local.tm_zone ? local.tm_zone : "";
    return "GMT" + sign + pad(std::floor(offset / 60), 2) + pad(std::fmod(offset, 60), 2) + (name.empty() ? "" : " (" + name + ")");
}

std::string time_string(double tv) {
    return pad(hour_from_time(tv), 2) + ":" + pad(min_from_time(tv), 2) + ":" + pad(sec_from_time(tv), 2);
}

double this_time(Value self) {
    if (self.is_object() && self.as_object()->kind() == ObjectKind::Date) return self.as_object()->primitive.as_number();
    throw_type_error("this is not a Date object.");
}

void set_time(Value self, double t) { self.as_object()->primitive = Value(t); }

// The date time string format (21.4.1.32), and the formats toString and
// toUTCString write.
double parse_date(const std::u16string& text) {
    std::string s = to_utf8(text);
    size_t i = 0;
    auto digits = [&](int n, double& out) {
        if (i + n > s.size()) return false;
        out = 0;
        for (int k = 0; k < n; k++) {
            if (s[i + k] < '0' || s[i + k] > '9') return false;
            out = out * 10 + (s[i + k] - '0');
        }
        i += n;
        return true;
    };
    double year, month = 1, dayn = 1, h = 0, m = 0, sec = 0, ms = 0;
    bool iso = false;
    if (s.size() >= 4 && (s[0] == '+' || s[0] == '-')) {
        int sign = s[0] == '-' ? -1 : 1;
        i = 1;
        if (digits(6, year)) {
            year *= sign;
            iso = true;
        }
    } else if (digits(4, year)) {
        iso = true;
    }
    if (iso) {
        bool date_only = true, has_offset = false;
        double offset = 0;
        if (i < s.size() && s[i] == '-') {
            i++;
            if (!digits(2, month)) return NAN;
            if (i < s.size() && s[i] == '-') {
                i++;
                if (!digits(2, dayn)) return NAN;
            }
        }
        if (i < s.size() && (s[i] == 'T' || s[i] == 't' || s[i] == ' ')) {
            date_only = false;
            i++;
            if (!digits(2, h) || i >= s.size() || s[i] != ':') return NAN;
            i++;
            if (!digits(2, m)) return NAN;
            if (i < s.size() && s[i] == ':') {
                i++;
                if (!digits(2, sec)) return NAN;
                if (i < s.size() && (s[i] == '.' || s[i] == ',')) {
                    i++;
                    double frac = 0, scale = 100;
                    size_t start = i;
                    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                        frac += (s[i] - '0') * scale;
                        scale /= 10;
                        i++;
                    }
                    if (i == start) return NAN;
                    ms = std::floor(frac);
                }
            }
            if (i < s.size() && (s[i] == 'Z' || s[i] == 'z')) {
                has_offset = true;
                i++;
            } else if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
                int sign = s[i] == '-' ? -1 : 1;
                i++;
                double oh, om = 0;
                if (!digits(2, oh)) return NAN;
                if (i < s.size() && s[i] == ':') i++;
                digits(2, om);
                offset = sign * (oh * 60 + om) * 60000;
                has_offset = true;
            }
        }
        if (i != s.size()) return NAN;
        if (month < 1 || month > 12 || dayn < 1 || dayn > 31 || h > 24 || m > 59 || sec > 59) return NAN;
        if (h == 24 && (m || sec || ms)) return NAN;
        double t = make_date(make_day(year, month - 1, dayn), make_time(h, m, sec, ms));
        if (has_offset) return time_clip(t - offset);
        // A date alone is UTC; a date and time without an offset, local.
        return time_clip(date_only ? t : utc(t));
    }
    // "Tue Nov 17 2026 10:00:00 GMT+0000 (...)" or "Tue, 17 Nov 2026 10:00:00 GMT".
    char wd[8] = {}, mon[8] = {};
    int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
    char sign = '+';
    int oh = 0;
    int consumed = 0;
    auto month_index = [&](const char* name) -> int {
        for (int k = 0; k < 12; k++)
            if (std::string(name) == kMonths[k]) return k;
        return -1;
    };
    if (std::sscanf(s.c_str(), "%3s %3s %d %d %d:%d:%d GMT%c%4d%n", wd, mon, &d, &y, &hh, &mm, &ss, &sign, &oh, &consumed) >= 9) {
        int mi = month_index(mon);
        if (mi < 0) return NAN;
        double offset = (sign == '-' ? -1 : 1) * ((oh / 100) * 60 + oh % 100) * 60000.0;
        return time_clip(make_date(make_day(y, mi, d), make_time(hh, mm, ss, 0)) - offset);
    }
    if (std::sscanf(s.c_str(), "%3s, %d %3s %d %d:%d:%d", wd, &d, mon, &y, &hh, &mm, &ss) == 7) {
        int mi = month_index(mon);
        if (mi < 0) return NAN;
        return time_clip(make_date(make_day(y, mi, d), make_time(hh, mm, ss, 0)));
    }
    if (std::sscanf(s.c_str(), "%3s %3s %d %d", wd, mon, &d, &y) == 4) {
        int mi = month_index(mon);
        if (mi < 0) return NAN;
        return time_clip(utc(make_date(make_day(y, mi, d), 0)));
    }
    return NAN;
}

double now() {
    return static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count());
}

}  // namespace

void install_date(Realm* r) {
    auto* proto = make_object();
    r->date_prototype = proto;
    NativeFunction* ctor = make_class(r, u"Date", 7, proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) {
            double t = now();
            return Value(make_string(to_u16(date_string(local_time(t)) + " " + time_string(local_time(t)) + " " + time_zone_string(t))));
        }
        double tv;
        if (a.empty()) {
            tv = now();
        } else if (a.size() == 1) {
            Value v = a[0];
            if (v.is_object() && v.as_object()->kind() == ObjectKind::Date) {
                tv = v.as_object()->primitive.as_number();
            } else {
                v = to_primitive(v);
                tv = v.is_string() ? parse_date(v.as_string()->text) : time_clip(to_number(v));
            }
        } else {
            double nums[7] = {0, 0, 1, 0, 0, 0, 0};
            for (size_t k = 0; k < 7 && k < a.size(); k++) nums[k] = to_number(a[k]);
            double y = nums[0];
            if (std::isfinite(y) && std::trunc(y) >= 0 && std::trunc(y) <= 99) y = 1900 + std::trunc(y);
            tv = time_clip(utc(make_date(make_day(y, nums[1], nums[2]), make_time(nums[3], nums[4], nums[5], nums[6]))));
        }
        auto* d = heap().make<SlotObject>(get_prototype_from_constructor(new_target, &Realm::date_prototype), ObjectKind::Date);
        d->primitive = Value(tv);
        return Value(d);
    });
    // Date's species getter isn't in the spec.
    ctor->delete_property(symbols().species);
    define_method(ctor, u"now", 0, [](NativeFunction&, Value, Args, Object*) { return Value(now()); });
    define_method(ctor, u"parse", 1, [](NativeFunction&, Value, Args a, Object*) {
        return Value(parse_date(to_u16string(arg(a, 0))));
    });
    define_method(ctor, u"UTC", 7, [](NativeFunction&, Value, Args a, Object*) {
        double nums[7] = {NAN, 0, 1, 0, 0, 0, 0};
        for (size_t k = 0; k < 7 && k < a.size(); k++) nums[k] = to_number(a[k]);
        double y = nums[0];
        if (std::isfinite(y) && std::trunc(y) >= 0 && std::trunc(y) <= 99) y = 1900 + std::trunc(y);
        return Value(time_clip(make_date(make_day(y, nums[1], nums[2]), make_time(nums[3], nums[4], nums[5], nums[6]))));
    });

    // The getters, local and UTC.
    struct Getter {
        const char16_t* local;
        const char16_t* universal;
        double (*f)(double);
    };
    Getter getters[] = {
        {u"getFullYear", u"getUTCFullYear", year_from_time}, {u"getMonth", u"getUTCMonth", month_from_time},
        {u"getDate", u"getUTCDate", date_from_time},          {u"getDay", u"getUTCDay", week_day},
        {u"getHours", u"getUTCHours", hour_from_time},        {u"getMinutes", u"getUTCMinutes", min_from_time},
        {u"getSeconds", u"getUTCSeconds", sec_from_time},     {u"getMilliseconds", u"getUTCMilliseconds", ms_from_time},
    };
    for (const Getter& g : getters) {
        auto f = g.f;
        define_method(proto, PropertyKey(g.local), 0, [f](NativeFunction&, Value self, Args, Object*) -> Value {
            double t = this_time(self);
            return Value(std::isnan(t) ? NAN : f(local_time(t)));
        });
        define_method(proto, PropertyKey(g.universal), 0, [f](NativeFunction&, Value self, Args, Object*) -> Value {
            double t = this_time(self);
            return Value(std::isnan(t) ? NAN : f(t));
        });
    }
    define_method(proto, u"getTime", 0, [](NativeFunction&, Value self, Args, Object*) { return Value(this_time(self)); });
    define_method(proto, u"valueOf", 0, [](NativeFunction&, Value self, Args, Object*) { return Value(this_time(self)); });
    define_method(proto, u"getTimezoneOffset", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        double t = this_time(self);
        return Value(std::isnan(t) ? NAN : (t - local_time(t)) / 60000);
    });
    define_method(proto, u"setTime", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        this_time(self);
        double t = time_clip(to_number(arg(a, 0)));
        set_time(self, t);
        return Value(t);
    });

    // The setters: which fields they set, from which argument on.
    // Fields: 0 year, 1 month, 2 date, 3 hours, 4 minutes, 5 seconds, 6 ms.
    struct Setter {
        const char16_t* name;
        int first, count;
        bool local;
    };
    Setter setters[] = {
        {u"setMilliseconds", 6, 1, true}, {u"setUTCMilliseconds", 6, 1, false}, {u"setSeconds", 5, 2, true},
        {u"setUTCSeconds", 5, 2, false},  {u"setMinutes", 4, 3, true},          {u"setUTCMinutes", 4, 3, false},
        {u"setHours", 3, 4, true},        {u"setUTCHours", 3, 4, false},        {u"setDate", 2, 1, true},
        {u"setUTCDate", 2, 1, false},     {u"setMonth", 1, 2, true},            {u"setUTCMonth", 1, 2, false},
        {u"setFullYear", 0, 3, true},     {u"setUTCFullYear", 0, 3, false},
    };
    for (const Setter& s : setters) {
        Setter setter = s;
        define_method(proto, PropertyKey(s.name), s.count, [setter](NativeFunction&, Value self, Args a, Object*) -> Value {
            double t = this_time(self);
            if (std::isnan(t) && setter.first != 0) {
                for (size_t k = 0; k < a.size() && k < static_cast<size_t>(setter.count); k++) to_number(a[k]);
                return Value(NAN);
            }
            if (std::isnan(t)) t = 0;
            else if (setter.local) t = local_time(t);
            double fields[7] = {year_from_time(t), month_from_time(t), date_from_time(t), hour_from_time(t),
                                min_from_time(t), sec_from_time(t), ms_from_time(t)};
            for (int k = 0; k < setter.count && static_cast<size_t>(k) < std::max<size_t>(a.size(), 1); k++)
                fields[setter.first + k] = to_number(arg(a, k));
            double nt = make_date(make_day(fields[0], fields[1], fields[2]), make_time(fields[3], fields[4], fields[5], fields[6]));
            if (setter.local) nt = utc(nt);
            nt = time_clip(nt);
            set_time(self, nt);
            return Value(nt);
        });
    }

    auto string_method = [&](const char16_t* name, std::string (*format)(double)) {
        define_method(proto, PropertyKey(name), 0, [format](NativeFunction&, Value self, Args, Object*) -> Value {
            double t = this_time(self);
            if (std::isnan(t)) return Value(make_string("Invalid Date"));
            return Value(make_string(to_u16(format(t))));
        });
    };
    string_method(u"toString", [](double t) { return date_string(local_time(t)) + " " + time_string(local_time(t)) + " " + time_zone_string(t); });
    string_method(u"toDateString", [](double t) { return date_string(local_time(t)); });
    string_method(u"toTimeString", [](double t) { return time_string(local_time(t)) + " " + time_zone_string(t); });
    string_method(u"toLocaleString", [](double t) { return date_string(local_time(t)) + " " + time_string(local_time(t)); });
    string_method(u"toLocaleDateString", [](double t) { return date_string(local_time(t)); });
    string_method(u"toLocaleTimeString", [](double t) { return time_string(local_time(t)); });
    string_method(u"toUTCString", [](double t) {
        return std::string(kDays[static_cast<int>(week_day(t))]) + ", " + pad(date_from_time(t), 2) + " " +
               kMonths[static_cast<int>(month_from_time(t))] + " " + year_text(year_from_time(t)) + " " + time_string(t) + " GMT";
    });
    define_method(proto, u"toISOString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        double t = this_time(self);
        if (std::isnan(t)) throw_range_error("Invalid time value");
        double y = year_from_time(t);
        std::string year = y >= 0 && y <= 9999 ? pad(y, 4) : (y < 0 ? "-" : "+") + pad(std::abs(y), 6);
        std::string s = year + "-" + pad(month_from_time(t) + 1, 2) + "-" + pad(date_from_time(t), 2) + "T" + time_string(t) +
                        "." + pad(ms_from_time(t), 3) + "Z";
        return Value(make_string(to_u16(s)));
    });
    define_method(proto, u"toJSON", 1, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        Value tv = to_primitive(Value(o), Hint::Number);
        if (tv.is_number() && !std::isfinite(tv.as_number())) return Value::null();
        return invoke(Value(o), u"toISOString");
    });
    proto->define(u"toGMTString", proto->get(u"toUTCString"));
    NativeFunction* to_prim = make_function(u"[Symbol.toPrimitive]", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        if (!self.is_object()) throw_type_error("Date.prototype[Symbol.toPrimitive] called on non-object");
        std::u16string hint = arg(a, 0).is_string() ? arg(a, 0).as_string()->text : u"";
        bool string_first;
        if (hint == u"string" || hint == u"default") string_first = true;
        else if (hint == u"number") string_first = false;
        else throw_type_error("Invalid hint: " + to_utf8(hint));
        const char16_t* order[2] = {u"toString", u"valueOf"};
        if (!string_first) std::swap(order[0], order[1]);
        for (const char16_t* name : order) {
            Value m = self.as_object()->get(PropertyKey(name));
            if (is_callable(m)) {
                Value v = call(m, self);
                if (!v.is_object()) return v;
            }
        }
        throw_type_error("Cannot convert object to primitive value");
    });
    proto->define(symbols().to_primitive, Value(to_prim), kConfigurable);
}

}  // namespace js
