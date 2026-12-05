// ECMA-402's Intl.DateTimeFormat (section 11), and Date's toLocaleString,
// toLocaleDateString and toLocaleTimeString on it (section 20.4). The
// host gives the locale data: patterns from skeletons, as CLDR's
// availableFormats choose them, and formatting with them.

#include <chrono>
#include <cmath>

#include "js/builtins/internal.h"
#include "js/intl.h"

namespace js {

namespace intl {

namespace {
Host* g_host = nullptr;
}

void set_host(Host* host) { g_host = host; }

}  // namespace intl

namespace {

// Table 16's components: the option, its values, and the pattern letter
// each value gives in a skeleton.
struct Component {
    const char16_t* name;
    std::vector<std::pair<const char16_t*, const char*>> values;
};
const std::vector<Component>& components() {
    static const std::vector<Component> table = {
        {u"weekday", {{u"narrow", "EEEEE"}, {u"short", "E"}, {u"long", "EEEE"}}},
        {u"era", {{u"narrow", "GGGGG"}, {u"short", "G"}, {u"long", "GGGG"}}},
        {u"year", {{u"2-digit", "yy"}, {u"numeric", "y"}}},
        {u"month", {{u"2-digit", "MM"}, {u"numeric", "M"}, {u"narrow", "MMMMM"}, {u"short", "MMM"}, {u"long", "MMMM"}}},
        {u"day", {{u"2-digit", "dd"}, {u"numeric", "d"}}},
        {u"dayPeriod", {{u"narrow", "BBBBB"}, {u"short", "B"}, {u"long", "BBBB"}}},
        {u"hour", {{u"2-digit", "jj"}, {u"numeric", "j"}}},
        {u"minute", {{u"2-digit", "mm"}, {u"numeric", "m"}}},
        {u"second", {{u"2-digit", "ss"}, {u"numeric", "s"}}},
        {u"fractionalSecondDigits", {}},
        {u"timeZoneName",
         {{u"short", "z"}, {u"long", "zzzz"}, {u"shortOffset", "O"}, {u"longOffset", "OOOO"}, {u"shortGeneric", "v"},
          {u"longGeneric", "vvvv"}}},
    };
    return table;
}

const char16_t* const kStyles[] = {u"short", u"medium", u"long", u"full"};

class DateTimeFormat : public Object {
public:
    using Object::Object;
    ObjectKind kind() const override { return ObjectKind::DateTimeFormat; }
    std::string locale, time_zone, pattern;
    std::optional<std::u16string> hour_cycle;
    // The components asked for, or given by default, by name.
    std::vector<std::pair<std::u16string, std::u16string>> fields;
    int date_style = 0, time_style = 0;  // 0 for none, else 1 to 4: short to full
    Value bound_format;
    void trace(Tracer& t) override {
        Object::trace(t);
        t.mark(bound_format);
    }
};

intl::Host& the_host() {
    if (!intl::g_host) throw_type_error("Intl isn't available");
    return *intl::g_host;
}

DateTimeFormat* this_format(Value self, const char* what) {
    auto* f = self.is_object() ? dynamic_cast<DateTimeFormat*>(self.as_object()) : nullptr;
    if (!f) throw_type_error(std::string(what) + " called on incompatible receiver");
    return f;
}

// IsStructurallyValidLanguageTag, roughly: letters for the language, then
// subtags of letters and digits.
bool structurally_valid(const std::u16string& tag) {
    if (tag.empty() || tag.front() == '-' || tag.back() == '-') return false;
    size_t start = 0;
    bool first = true;
    while (start <= tag.size()) {
        size_t end = tag.find('-', start);
        if (end == std::u16string::npos) end = tag.size();
        size_t length = end - start;
        if (length == 0 || length > 8) return false;
        for (size_t i = start; i < end; i++) {
            char16_t c = tag[i];
            bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            bool digit = c >= '0' && c <= '9';
            if (first ? !letter : !(letter || digit)) return false;
        }
        if (first && (length < 2 || length == 4)) return false;
        first = false;
        start = end + 1;
    }
    return true;
}

// CanonicalizeLocaleList then LookupMatcher: the first locale asked for
// that the host has, else the host's default.
std::string resolve_locale(Value locales) {
    std::vector<std::u16string> requested;
    if (!locales.is_undefined()) {
        if (locales.is_string()) {
            requested.push_back(locales.as_string()->text);
        } else {
            Object* list = to_object(locales);
            double length = to_number(list->get(PropertyKey(u"length")));
            for (double i = 0; i < length; i++) {
                Value v = list->get(PropertyKey(to_u16string(Value(i))));
                if (!v.is_string() && !v.is_object()) throw_type_error("Locale must be a string or object");
                requested.push_back(to_u16string(v));
            }
        }
    }
    for (const auto& tag : requested)
        if (!structurally_valid(tag)) throw_range_error("Incorrect locale information provided");
    for (const auto& tag : requested)
        if (auto supported = the_host().supported_locale(to_utf8(tag))) return *supported;
    return the_host().default_locale();
}

// GetOption for a string among allowed values: undefined if absent.
std::optional<std::u16string> string_option(Object* options, const char16_t* name,
                                            std::initializer_list<const char16_t*> allowed) {
    Value v = options->get(PropertyKey(name));
    if (v.is_undefined()) return std::nullopt;
    std::u16string s = to_u16string(v);
    if (allowed.size()) {
        bool ok = false;
        for (const char16_t* a : allowed) ok = ok || s == a;
        if (!ok) throw_range_error("Value " + to_utf8(s) + " out of range for Intl.DateTimeFormat options property " + to_utf8(name));
    }
    return s;
}

// CreateDateTimeFormat (11.1.2): required is "date", "time" or "any";
// defaults "date", "time" or "all".
DateTimeFormat* create(Object* prototype, Value locales, Value options_value, const std::u16string& required,
                       const std::u16string& defaults) {
    auto* f = heap().make<DateTimeFormat>(prototype);
    Object* options = options_value.is_undefined() ? make_object() : to_object(options_value);
    f->locale = resolve_locale(locales);
    string_option(options, u"localeMatcher", {u"lookup", u"best fit"});
    // Only the Gregorian calendar and Latin digits here; others asked
    // for are read and left.
    string_option(options, u"calendar", {});
    string_option(options, u"numberingSystem", {});
    Value hour12 = options->get(PropertyKey(u"hour12"));
    auto hour_cycle = string_option(options, u"hourCycle", {u"h11", u"h12", u"h23", u"h24"});
    if (!hour12.is_undefined()) hour_cycle = to_boolean(hour12) ? u"h12" : u"h23";

    Value zone = options->get(PropertyKey(u"timeZone"));
    if (zone.is_undefined()) {
        f->time_zone = the_host().default_time_zone();
    } else {
        auto known = the_host().time_zone(to_utf8(to_u16string(zone)));
        if (!known) throw_range_error("Invalid time zone specified: " + to_utf8(to_u16string(zone)));
        f->time_zone = *known;
    }

    bool explicit_components = false;
    for (const Component& c : components()) {
        if (std::u16string(c.name) == u"fractionalSecondDigits") {
            Value v = options->get(PropertyKey(c.name));
            if (v.is_undefined()) continue;
            double n = to_number(v);
            if (std::isnan(n) || n < 1 || n > 3) throw_range_error("fractionalSecondDigits value is out of range.");
            f->fields.push_back({c.name, to_u16string(Value(std::floor(n)))});
            explicit_components = true;
            continue;
        }
        Value v = options->get(PropertyKey(c.name));
        if (v.is_undefined()) continue;
        std::u16string s = to_u16string(v);
        bool ok = false;
        for (auto& [value, letters] : c.values) ok = ok || s == value;
        if (!ok) throw_range_error("Value " + to_utf8(s) + " out of range for Intl.DateTimeFormat options property " + to_utf8(c.name));
        f->fields.push_back({c.name, s});
        explicit_components = true;
    }
    string_option(options, u"formatMatcher", {u"basic", u"best fit"});
    auto date_style = string_option(options, u"dateStyle", {u"full", u"long", u"medium", u"short"});
    auto time_style = string_option(options, u"timeStyle", {u"full", u"long", u"medium", u"short"});

    auto style_number = [](const std::optional<std::u16string>& s) {
        if (!s) return 0;
        for (int i = 0; i < 4; i++)
            if (*s == kStyles[i]) return i + 1;
        return 0;
    };
    if (date_style || time_style) {
        if (explicit_components) throw_type_error("Can't set option " + std::string(date_style ? "dateStyle" : "timeStyle") + " when other date or time options are set");
        if (required == u"date" && time_style) throw_type_error("Invalid option : timeStyle");
        if (required == u"time" && date_style) throw_type_error("Invalid option : dateStyle");
        f->date_style = style_number(date_style);
        f->time_style = style_number(time_style);
        f->pattern = the_host().pattern_for_styles(f->locale, f->date_style, f->time_style);
    } else {
        // Defaults, unless a component of the kind required was given.
        auto has = [&](std::initializer_list<const char16_t*> names) {
            for (const auto& [name, value] : f->fields)
                for (const char16_t* n : names)
                    if (name == n) return true;
            return false;
        };
        bool need = true;
        if ((required == u"date" || required == u"any") && has({u"weekday", u"year", u"month", u"day"})) need = false;
        if ((required == u"time" || required == u"any") &&
            has({u"dayPeriod", u"hour", u"minute", u"second", u"fractionalSecondDigits"}))
            need = false;
        if (need && (defaults == u"date" || defaults == u"all")) {
            f->fields.push_back({u"year", u"numeric"});
            f->fields.push_back({u"month", u"numeric"});
            f->fields.push_back({u"day", u"numeric"});
        }
        if (need && (defaults == u"time" || defaults == u"all")) {
            f->fields.push_back({u"hour", u"numeric"});
            f->fields.push_back({u"minute", u"numeric"});
            f->fields.push_back({u"second", u"numeric"});
        }
        // The skeleton, in Table 16's order; the hour's letter from the
        // hour cycle asked for, else the locale's (j).
        std::string skeleton;
        for (const Component& c : components())
            for (const auto& [name, value] : f->fields) {
                if (name != c.name) continue;
                if (name == u"fractionalSecondDigits") {
                    skeleton += std::string(static_cast<size_t>(to_number(Value(make_string(value)))), 'S');
                    continue;
                }
                for (auto& [v, letters] : c.values)
                    if (value == v) {
                        std::string l = letters;
                        if (name == u"hour" && hour_cycle) {
                            char h = *hour_cycle == u"h11" ? 'K' : *hour_cycle == u"h12" ? 'h' : *hour_cycle == u"h23" ? 'H' : 'k';
                            for (char& ch : l) ch = h;
                        }
                        skeleton += l;
                    }
            }
        f->pattern = the_host().pattern_for_skeleton(f->locale, skeleton);
    }
    // An hour cycle only where the pattern shows hours, from its letter.
    for (char c : f->pattern) {
        if (c == 'K') f->hour_cycle = u"h11";
        else if (c == 'h') f->hour_cycle = u"h12";
        else if (c == 'H') f->hour_cycle = u"h23";
        else if (c == 'k') f->hour_cycle = u"h24";
        else continue;
        break;
    }
    return f;
}

// FormatDateTime (11.5.6): a time value, clipped; NaN is a RangeError.
std::u16string format(DateTimeFormat* f, double x) {
    if (!std::isfinite(x) || std::fabs(x) > 8.64e15) throw_range_error("Invalid time value");
    x = std::trunc(x) + 0.0;
    return the_host().format(f->locale, f->time_zone, f->pattern, x);
}

double now() {
    return static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count());
}

}  // namespace

void install_intl(Realm* r) {
    Object* intl = make_object();
    intl->define(PropertyKey(symbols().to_string_tag), Value(make_string("Intl")), kConfigurable);
    r->global_object->define(u"Intl", Value(intl), kWritable | kConfigurable);

    Object* proto = make_object();
    r->date_time_format_prototype = proto;
    NativeFunction* ctor = make_function(u"DateTimeFormat", 0, [](NativeFunction& self, Value, Args a, Object* new_target) -> Value {
        // Called as a function, it constructs, as 11.1.1 allows.
        Object* target = new_target ? new_target : &self;
        Object* prototype = get_prototype_from_constructor(target, &Realm::date_time_format_prototype);
        return Value(create(prototype, arg(a, 0), arg(a, 1), u"any", u"date"));
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor), kWritable | kConfigurable);
    proto->define(PropertyKey(symbols().to_string_tag), Value(make_string("Intl.DateTimeFormat")), kConfigurable);
    intl->define(u"DateTimeFormat", Value(ctor), kWritable | kConfigurable);
    define_method(ctor, u"supportedLocalesOf", 1, [](NativeFunction&, Value, Args a, Object*) -> Value {
        ArrayObject* out = make_array();
        Value locales = arg(a, 0);
        if (locales.is_undefined()) return Value(out);
        std::vector<std::u16string> requested;
        if (locales.is_string()) {
            requested.push_back(locales.as_string()->text);
        } else {
            Object* list = to_object(locales);
            double length = to_number(list->get(PropertyKey(u"length")));
            for (double i = 0; i < length; i++) requested.push_back(to_u16string(list->get(PropertyKey(to_u16string(Value(i))))));
        }
        for (const auto& tag : requested) {
            if (!structurally_valid(tag)) throw_range_error("Incorrect locale information provided");
            if (auto s = the_host().supported_locale(to_utf8(tag))) out->push(Value(make_string(to_u16(*s))));
        }
        return Value(out);
    });

    // format (11.3.3): a function bound to the format, made once.
    define_getter(proto, u"format", [](NativeFunction&, Value self, Args, Object*) -> Value {
        DateTimeFormat* f = this_format(self, "Intl.DateTimeFormat.prototype.format");
        if (f->bound_format.is_undefined()) {
            NativeFunction* bound = make_function(u"", 1, [](NativeFunction& fn, Value, Args a, Object*) -> Value {
                auto* dtf = static_cast<DateTimeFormat*>(fn.keep_alive);
                double x = arg(a, 0).is_undefined() ? now() : to_number(arg(a, 0));
                return Value(make_string(format(dtf, x)));
            });
            bound->keep_alive = f;
            f->bound_format = Value(bound);
        }
        return f->bound_format;
    });

    // resolvedOptions (11.3.2): Table 15's properties, in order.
    define_method(proto, u"resolvedOptions", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        DateTimeFormat* f = this_format(self, "Intl.DateTimeFormat.prototype.resolvedOptions");
        Object* o = make_object();
        auto put = [&](const char16_t* name, Value v) { o->define(PropertyKey(name), v, kWritable | kEnumerable | kConfigurable); };
        put(u"locale", Value(make_string(to_u16(f->locale))));
        put(u"calendar", Value(make_string("gregory")));
        put(u"numberingSystem", Value(make_string("latn")));
        put(u"timeZone", Value(make_string(to_u16(f->time_zone))));
        if (f->hour_cycle) {
            put(u"hourCycle", Value(make_string(*f->hour_cycle)));
            put(u"hour12", Value(*f->hour_cycle == u"h11" || *f->hour_cycle == u"h12"));
        }
        if (!f->date_style && !f->time_style) {
            for (const Component& c : components())
                for (const auto& [name, value] : f->fields)
                    if (name == c.name)
                        put(c.name, name == u"fractionalSecondDigits" ? Value(to_number(Value(make_string(value))))
                                                                    : Value(make_string(value)));
        }
        if (f->date_style) put(u"dateStyle", Value(make_string(kStyles[f->date_style - 1])));
        if (f->time_style) put(u"timeStyle", Value(make_string(kStyles[f->time_style - 1])));
        return Value(o);
    });

    // Date's toLocale*String (ECMA-402 section 20.4): a new format for
    // dates, times or both, and "Invalid Date" for no time.
    Object* date_proto = r->date_prototype;
    auto locale_method = [&](const char16_t* name, const char16_t* required, const char16_t* defaults) {
        std::u16string req = required, def = defaults;
        define_method(date_proto, PropertyKey(name), 0, [req, def](NativeFunction&, Value self, Args a, Object*) -> Value {
            if (!self.is_object() || self.as_object()->kind() != ObjectKind::Date)
                throw_type_error("this is not a Date object.");
            double t = self.as_object()->primitive.as_number();
            if (std::isnan(t)) return Value(make_string("Invalid Date"));
            DateTimeFormat* f = create(current_realm()->date_time_format_prototype, arg(a, 0), arg(a, 1), req, def);
            return Value(make_string(format(f, t)));
        });
    };
    locale_method(u"toLocaleString", u"any", u"all");
    locale_method(u"toLocaleDateString", u"date", u"date");
    locale_method(u"toLocaleTimeString", u"time", u"time");
}

}  // namespace js
