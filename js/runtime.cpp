#include "js/runtime.h"

#include <pthread.h>

#include <charconv>
#include <cmath>
#include <cstring>

namespace js {

namespace {
Realm* g_realm = nullptr;

// How far down the native stack scripts may go before a RangeError.
thread_local uintptr_t t_stack_limit = 0;

void check_stack() {
    char here;
    if (!t_stack_limit) {
        pthread_t self = pthread_self();
        uintptr_t top = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(self));
        size_t size = pthread_get_stacksize_np(self);
        // Leave room for the C++ a deep script's last frames need.
        t_stack_limit = top - size + std::min<size_t>(size / 4, 256 * 1024);
    }
    if (reinterpret_cast<uintptr_t>(&here) < t_stack_limit) throw_range_error("Maximum call stack size exceeded");
}
}  // namespace

Realm* current_realm() { return g_realm; }
void set_current_realm(Realm* realm) { g_realm = realm; }

void Realm::trace(Tracer& t) {
    for (Object* o : {global_object, object_prototype, function_prototype, array_prototype, string_prototype,
                      number_prototype, boolean_prototype, symbol_prototype, iterator_prototype,
                      async_iterator_prototype, array_iterator_prototype, map_iterator_prototype,
                      set_iterator_prototype, string_iterator_prototype, regexp_string_iterator_prototype,
                      generator_function_prototype, generator_prototype, async_function_prototype,
                      async_generator_function_prototype, async_generator_prototype,
                      async_from_sync_iterator_prototype, promise_prototype, promise_constructor, regexp_prototype,
                      regexp_constructor, date_prototype, date_time_format_prototype, map_prototype, set_prototype, weakmap_prototype,
                      weakset_prototype, object_constructor, array_constructor, throw_type_error,
                      array_prototype_values})
        t.mark(o);
    t.mark(reinterpret_cast<Cell*>(global_env));
    for (auto& [k, o] : error_prototypes) t.mark(o);
    for (auto& [k, o] : error_constructors) t.mark(o);
    for (auto& [k, o] : template_registry) t.mark(o);
}

const WellKnownSymbols& symbols() {
    static const WellKnownSymbols s = [] {
        auto make = [](const char16_t* d) {
            Symbol* sym = new Symbol(std::u16string(d));  // never collected
            return sym;
        };
        return WellKnownSymbols{make(u"Symbol.iterator"),    make(u"Symbol.asyncIterator"),
                                make(u"Symbol.hasInstance"), make(u"Symbol.toPrimitive"),
                                make(u"Symbol.toStringTag"), make(u"Symbol.species"),
                                make(u"Symbol.isConcatSpreadable"), make(u"Symbol.unscopables"),
                                make(u"Symbol.match"),       make(u"Symbol.matchAll"),
                                make(u"Symbol.replace"),     make(u"Symbol.search"),
                                make(u"Symbol.split")};
    }();
    return s;
}

// ---- Strings ----

std::u16string to_u16(std::string_view s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        char32_t cp;
        int extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; extra = 1; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; extra = 2; }
        else if ((c >> 3) == 30) { cp = c & 0x07; extra = 3; }
        else { out += u'�'; i++; continue; }
        if (i + extra >= s.size() + (extra ? 0 : 1) && extra) { out += u'�'; break; }
        bool ok = true;
        for (int k = 1; k <= extra; k++) {
            if (i + k >= s.size() || (static_cast<unsigned char>(s[i + k]) >> 6) != 2) { ok = false; break; }
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        }
        if (!ok) { out += u'�'; i++; continue; }
        i += extra + 1;
        if (cp < 0x10000) out += static_cast<char16_t>(cp);
        else {
            cp -= 0x10000;
            out += static_cast<char16_t>(0xD800 + (cp >> 10));
            out += static_cast<char16_t>(0xDC00 + (cp & 0x3FF));
        }
    }
    return out;
}

std::string to_utf8(std::u16string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        char32_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// Number::toString (6.1.6.1.20): the shortest digits that read back
// the same, placed by the size of the exponent.
std::u16string number_to_string(double v, int radix) {
    if (std::isnan(v)) return u"NaN";
    if (v == 0) return u"0";
    if (std::isinf(v)) return v < 0 ? u"-Infinity" : u"Infinity";
    if (v < 0) return u"-" + number_to_string(-v, radix);
    if (radix != 10) {
        static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
        double integer = std::floor(v), fraction = v - integer;
        std::string out;
        if (integer == 0) out = "0";
        while (integer > 0) {
            double q = std::floor(integer / radix);
            out.insert(out.begin(), digits[static_cast<int>(integer - q * radix)]);
            integer = q;
        }
        if (fraction > 0) {
            out += '.';
            // As many digits as the double's precision gives.
            double delta = std::max(std::nextafter(v, INFINITY) - v, 0.0) / 2;
            int count = 0;
            do {
                fraction *= radix;
                delta *= radix;
                int d = static_cast<int>(fraction);
                out += digits[d];
                fraction -= d;
                count++;
            } while (fraction >= delta && count < 1100);
        }
        return std::u16string(out.begin(), out.end());
    }
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof buffer, v, std::chars_format::scientific);
    std::string sci(buffer, result.ptr);
    size_t e = sci.find('e');
    std::string digits;
    for (size_t i = 0; i < e; i++)
        if (sci[i] != '.') digits += sci[i];
    int exponent = std::stoi(sci.substr(e + 1));
    int k = static_cast<int>(digits.size());
    int n = exponent + 1;
    std::string out;
    if (k <= n && n <= 21) {
        out = digits + std::string(n - k, '0');
    } else if (0 < n && n <= 21) {
        out = digits.substr(0, n) + "." + digits.substr(n);
    } else if (-6 < n && n <= 0) {
        out = "0." + std::string(-n, '0') + digits;
    } else {
        int exp = n - 1;
        std::string sign = exp < 0 ? "-" : "+";
        out = digits.substr(0, 1);
        if (k > 1) out += "." + digits.substr(1);
        out += "e" + sign + std::to_string(std::abs(exp));
    }
    return std::u16string(out.begin(), out.end());
}

namespace {
bool is_str_white_space(char16_t c) {
    return c == '\t' || c == '\n' || c == 0x0B || c == 0x0C || c == '\r' || c == ' ' || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000 || c == 0xFEFF;
}
}  // namespace

// StringToNumber (7.1.4.1.1).
double string_to_number(std::u16string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && is_str_white_space(s[a])) a++;
    while (b > a && is_str_white_space(s[b - 1])) b--;
    s = s.substr(a, b - a);
    if (s.empty()) return 0;
    if (s.size() > 2 && s[0] == '0') {
        int radix = (s[1] | 0x20) == 'x' ? 16 : (s[1] | 0x20) == 'o' ? 8 : (s[1] | 0x20) == 'b' ? 2 : 0;
        if (radix) {
            double v = 0;
            for (size_t i = 2; i < s.size(); i++) {
                int d = s[i] >= '0' && s[i] <= '9' ? s[i] - '0' : (s[i] | 0x20) >= 'a' && (s[i] | 0x20) <= 'z' ? (s[i] | 0x20) - 'a' + 10 : 99;
                if (d >= radix) return NAN;
                v = v * radix + d;
            }
            return v;
        }
    }
    std::string ascii;
    size_t i = 0;
    if (s[0] == '+' || s[0] == '-') ascii += static_cast<char>(s[i++]);
    std::u16string_view rest = s.substr(i);
    if (rest == u"Infinity") return ascii == "-" ? -INFINITY : INFINITY;
    // StrUnsignedDecimalLiteral: digits, an optional point and digits,
    // an optional exponent.
    size_t j = 0;
    auto digits = [&] {
        size_t start = j;
        while (j < rest.size() && rest[j] >= '0' && rest[j] <= '9') ascii += static_cast<char>(rest[j++]);
        return j > start;
    };
    bool whole = digits();
    bool fraction = false;
    if (j < rest.size() && rest[j] == '.') {
        ascii += '.';
        j++;
        fraction = digits();
    }
    if (!whole && !fraction) return NAN;
    if (j < rest.size() && (rest[j] | 0x20) == 'e') {
        ascii += 'e';
        j++;
        if (j < rest.size() && (rest[j] == '+' || rest[j] == '-')) ascii += static_cast<char>(rest[j++]);
        if (!digits()) return NAN;
    }
    if (j != rest.size()) return NAN;
    return std::strtod(ascii.c_str(), nullptr);
}

// ---- Errors ----

Object* make_error(ErrorType type, const std::u16string& message) {
    Realm* realm = current_realm();
    auto* e = heap().make<SlotObject>(realm->error_prototypes.at(type), ObjectKind::Error);
    if (!message.empty()) e->define(u"message", Value(make_string(message)));
    // The stack, as V8 writes it: the error, then a line a frame.
    std::u16string name = to_u16string(e->get(u"name"));
    std::u16string stack = message.empty() ? name : name + u": " + message;
    for (const SourcePosition& p : current_stack()) {
        stack += u"\n    at ";
        std::u16string where = p.url + u":" + number_to_string(p.line) + u":" + number_to_string(p.column);
        stack += p.function.empty() ? where : p.function + u" (" + where + u")";
    }
    e->define(u"stack", Value(make_string(stack)));
    return e;
}

void throw_error(ErrorType type, const std::u16string& message) {
    throw ThrowCompletion{Value(make_error(type, message))};
}
void throw_type_error(const std::string& m) { throw_error(ErrorType::TypeError, to_u16(m)); }
void throw_range_error(const std::string& m) { throw_error(ErrorType::RangeError, to_u16(m)); }
void throw_reference_error(const std::string& m) { throw_error(ErrorType::ReferenceError, to_u16(m)); }
void throw_syntax_error(const std::string& m) { throw_error(ErrorType::SyntaxError, to_u16(m)); }

// ---- Conversions ----

Value to_primitive(Value v, Hint hint) {
    if (!v.is_object()) return v;
    Object* o = v.as_object();
    Value exotic = get_method(v, symbols().to_primitive);
    if (!exotic.is_undefined()) {
        Value h(make_string(hint == Hint::String ? "string" : hint == Hint::Number ? "number" : "default"));
        Value result = call(exotic, v, Args(&h, 1));
        if (result.is_object()) throw_type_error("Cannot convert object to primitive value");
        return result;
    }
    // OrdinaryToPrimitive.
    const char16_t* order[2] = {u"valueOf", u"toString"};
    if (hint == Hint::String) std::swap(order[0], order[1]);
    for (const char16_t* name : order) {
        Value method = o->get(PropertyKey(name), v);
        if (is_callable(method)) {
            Value result = call(method, v);
            if (!result.is_object()) return result;
        }
    }
    throw_type_error("Cannot convert object to primitive value");
}

bool to_boolean(Value v) {
    switch (v.type()) {
    case Value::Type::Undefined:
    case Value::Type::Null:
    case Value::Type::Empty: return false;
    case Value::Type::Boolean: return v.as_boolean();
    case Value::Type::Number: return v.as_number() != 0 && !std::isnan(v.as_number());
    case Value::Type::String: return !v.as_string()->text.empty();
    default: return true;
    }
}

double to_number(Value v) {
    switch (v.type()) {
    case Value::Type::Undefined:
    case Value::Type::Empty: return NAN;
    case Value::Type::Null: return 0;
    case Value::Type::Boolean: return v.as_boolean() ? 1 : 0;
    case Value::Type::Number: return v.as_number();
    case Value::Type::String: return string_to_number(v.as_string()->text);
    case Value::Type::Symbol: throw_type_error("Cannot convert a Symbol value to a number");
    case Value::Type::Object: return to_number(to_primitive(v, Hint::Number));
    }
    return NAN;
}

Value to_numeric(Value v) { return Value(to_number(to_primitive(v, Hint::Number))); }

String* to_string(Value v) {
    switch (v.type()) {
    case Value::Type::Undefined:
    case Value::Type::Empty: return make_string("undefined");
    case Value::Type::Null: return make_string("null");
    case Value::Type::Boolean: return make_string(v.as_boolean() ? "true" : "false");
    case Value::Type::Number: return make_string(number_to_string(v.as_number()));
    case Value::Type::String: return v.as_string();
    case Value::Type::Symbol: throw_type_error("Cannot convert a Symbol value to a string");
    case Value::Type::Object: return to_string(to_primitive(v, Hint::String));
    }
    return make_string("");
}

std::u16string to_u16string(Value v) {
    if (v.is_string()) return v.as_string()->text;
    return to_string(v)->text;
}

Object* to_object(Value v) {
    Realm* r = current_realm();
    switch (v.type()) {
    case Value::Type::Object: return v.as_object();
    case Value::Type::Boolean: {
        auto* o = heap().make<SlotObject>(r->boolean_prototype, ObjectKind::Boolean);
        o->primitive = v;
        return o;
    }
    case Value::Type::Number: {
        auto* o = heap().make<SlotObject>(r->number_prototype, ObjectKind::Number);
        o->primitive = v;
        return o;
    }
    case Value::Type::String: return heap().make<StringObject>(r->string_prototype, v.as_string());
    case Value::Type::Symbol: {
        auto* o = heap().make<SlotObject>(r->symbol_prototype, ObjectKind::Symbol);
        o->primitive = v;
        return o;
    }
    default: throw_type_error("Cannot convert undefined or null to object");
    }
}

PropertyKey to_property_key(Value v) {
    if (v.is_string()) return PropertyKey(v.as_string()->text);
    if (v.is_number()) {
        double n = v.as_number();
        if (n >= 0 && n < 4294967295.0 && n == std::floor(n)) return PropertyKey(static_cast<uint32_t>(n));
    }
    Value key = to_primitive(v, Hint::String);
    if (key.is_symbol()) return PropertyKey(key.as_symbol());
    return PropertyKey(to_u16string(key));
}

double to_integer_or_infinity(Value v) {
    double n = to_number(v);
    if (std::isnan(n) || n == 0) return 0;
    if (std::isinf(n)) return n;
    return std::trunc(n);
}

namespace {
double modulo_2_32(double n) {
    if (std::isnan(n) || std::isinf(n) || n == 0) return 0;
    double i = std::trunc(n);
    double m = std::fmod(i, 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return m;
}
}  // namespace

int32_t to_int32(Value v) {
    double m = modulo_2_32(to_number(v));
    return static_cast<int32_t>(m >= 2147483648.0 ? m - 4294967296.0 : m);
}
uint32_t to_uint32(Value v) { return static_cast<uint32_t>(modulo_2_32(to_number(v))); }
uint16_t to_uint16(Value v) { return static_cast<uint16_t>(static_cast<uint32_t>(modulo_2_32(to_number(v))) & 0xFFFF); }

double to_length(Value v) {
    double len = to_integer_or_infinity(v);
    if (len <= 0) return 0;
    return std::min(len, 9007199254740991.0);
}

double to_index(Value v) {
    if (v.is_undefined()) return 0;
    double i = to_integer_or_infinity(v);
    if (i < 0 || i > 9007199254740991.0) throw_range_error("Invalid index");
    return i;
}

std::optional<double> canonical_numeric_index(const std::u16string& s) {
    if (s == u"-0") return -0.0;
    double n = string_to_number(s);
    if (number_to_string(n) != s) return std::nullopt;
    return n;
}

// ---- Testing and comparing ----

bool is_callable(Value v) { return v.is_object() && v.as_object()->is_callable(); }
bool is_constructor(Value v) { return v.is_object() && v.as_object()->is_constructor(); }
bool is_array(Value v) { return v.is_object() && v.as_object()->kind() == ObjectKind::Array; }

bool same_value(Value a, Value b) {
    if (a.is_number() && b.is_number()) {
        double x = a.as_number(), y = b.as_number();
        if (std::isnan(x) && std::isnan(y)) return true;
        if (x == 0 && y == 0) return std::signbit(x) == std::signbit(y);
        return x == y;
    }
    return is_strictly_equal(a, b);
}

bool same_value_zero(Value a, Value b) {
    if (a.is_number() && b.is_number() && std::isnan(a.as_number()) && std::isnan(b.as_number())) return true;
    return is_strictly_equal(a, b);
}

bool is_strictly_equal(Value a, Value b) {
    if (a.type() != b.type()) return false;
    switch (a.type()) {
    case Value::Type::Undefined:
    case Value::Type::Null:
    case Value::Type::Empty: return true;
    case Value::Type::Boolean: return a.as_boolean() == b.as_boolean();
    case Value::Type::Number: return a.as_number() == b.as_number();
    case Value::Type::String: return a.as_string() == b.as_string() || a.as_string()->text == b.as_string()->text;
    default: return a.cell() == b.cell();
    }
}

// IsLooselyEqual (7.2.14).
bool is_loosely_equal(Value x, Value y) {
    if (x.type() == y.type()) return is_strictly_equal(x, y);
    if (x.is_nullish() && y.is_nullish()) return true;
    if (x.is_number() && y.is_string()) return x.as_number() == string_to_number(y.as_string()->text);
    if (x.is_string() && y.is_number()) return string_to_number(x.as_string()->text) == y.as_number();
    if (x.is_boolean()) return is_loosely_equal(Value(to_number(x)), y);
    if (y.is_boolean()) return is_loosely_equal(x, Value(to_number(y)));
    if ((x.is_string() || x.is_number() || x.is_symbol()) && y.is_object()) return is_loosely_equal(x, to_primitive(y));
    if (x.is_object() && (y.is_string() || y.is_number() || y.is_symbol())) return is_loosely_equal(to_primitive(x), y);
    return false;
}

std::u16string type_of(Value v) {
    switch (v.type()) {
    case Value::Type::Undefined:
    case Value::Type::Empty: return u"undefined";
    case Value::Type::Null: return u"object";
    case Value::Type::Boolean: return u"boolean";
    case Value::Type::Number: return u"number";
    case Value::Type::String: return u"string";
    case Value::Type::Symbol: return u"symbol";
    case Value::Type::Object: return v.as_object()->is_callable() ? u"function" : u"object";
    }
    return u"undefined";
}

// ---- Objects ----

Value get_v(Value v, const PropertyKey& key) {
    if (v.is_object()) return v.as_object()->get(key, v);
    Object* o = to_object(v);
    return o->get(key, v);
}

Value get_method(Value v, const PropertyKey& key) {
    Value f = get_v(v, key);
    if (f.is_nullish()) return Value();
    if (!is_callable(f)) throw_type_error("property is not a function");
    return f;
}

void set_or_throw(Object* o, const PropertyKey& key, Value value) {
    if (!o->set(key, value, Value(o)))
        throw_type_error("Cannot assign to read only property '" + to_utf8(key.string) + "' of object");
}

bool create_data_property(Object* o, const PropertyKey& key, Value value) {
    return o->define_own_property(key, Descriptor::data(value));
}

void create_data_property_or_throw(Object* o, const PropertyKey& key, Value value) {
    if (!create_data_property(o, key, value)) throw_type_error("Cannot define property " + to_utf8(key.string));
}

void define_property_or_throw(Object* o, const PropertyKey& key, const Descriptor& desc) {
    if (!o->define_own_property(key, desc)) throw_type_error("Cannot redefine property: " + to_utf8(key.string));
}

void delete_property_or_throw(Object* o, const PropertyKey& key) {
    if (!o->delete_property(key)) throw_type_error("Cannot delete property '" + to_utf8(key.string) + "'");
}

bool has_own_property(Object* o, const PropertyKey& key) { return o->get_own_property(key).has_value(); }

Value call(Value f, Value this_value, Args args) {
    if (!is_callable(f)) throw_type_error(to_utf8(type_of(f)) + " is not a function");
    check_stack();
    return f.as_object()->call(this_value, args);
}

Value construct(Value f, Args args, Object* new_target) {
    if (!is_constructor(f)) throw_type_error("object is not a constructor");
    check_stack();
    return f.as_object()->construct(args, new_target ? new_target : f.as_object());
}

Value invoke(Value v, const PropertyKey& key, Args args) { return call(get_v(v, key), v, args); }

double length_of_array_like(Object* o) { return to_length(o->get(u"length")); }

ValueList create_list_from_array_like(Value v) {
    if (!v.is_object()) throw_type_error("CreateListFromArrayLike called on non-object");
    Object* o = v.as_object();
    double len = length_of_array_like(o);
    ValueList list;
    for (double i = 0; i < len; i++) list.push_back(o->get(PropertyKey(static_cast<uint32_t>(i))));
    return list;
}

bool ordinary_has_instance(Value c, Value o) {
    if (!is_callable(c)) return false;
    if (auto* bound = dynamic_cast<BoundFunction*>(c.as_object())) return instance_of(o, Value(bound->target));
    if (!o.is_object()) return false;
    Value p = c.as_object()->get(u"prototype");
    if (!p.is_object()) throw_type_error("Function has non-object prototype in instanceof check");
    for (Object* proto = o.as_object()->get_prototype_of(); proto; proto = proto->get_prototype_of())
        if (proto == p.as_object()) return true;
    return false;
}

bool instance_of(Value v, Value target) {
    if (!target.is_object()) throw_type_error("Right-hand side of 'instanceof' is not an object");
    Value handler = get_method(target, symbols().has_instance);
    if (!handler.is_undefined()) return to_boolean(call(handler, target, Args(&v, 1)));
    if (!is_callable(target)) throw_type_error("Right-hand side of 'instanceof' is not callable");
    return ordinary_has_instance(target, v);
}

Object* species_constructor(Object* o, Object* default_constructor) {
    Value c = o->get(u"constructor");
    if (c.is_undefined()) return default_constructor;
    if (!c.is_object()) throw_type_error("object.constructor is not an object");
    Value s = c.as_object()->get(symbols().species);
    if (s.is_nullish()) return default_constructor;
    if (is_constructor(s)) return s.as_object();
    throw_type_error("object.constructor[Symbol.species] is not a constructor");
}

Object* get_prototype_from_constructor(Object* constructor, Object* Realm::*fallback) {
    Value proto = constructor->get(u"prototype");
    if (proto.is_object()) return proto.as_object();
    Realm* realm = current_realm();
    if (auto* f = dynamic_cast<FunctionObject*>(constructor)) realm = f->realm;
    return realm->*fallback;
}

std::optional<Descriptor> to_property_descriptor(Value v) {
    if (!v.is_object()) throw_type_error("Property description must be an object");
    Object* o = v.as_object();
    Descriptor d;
    auto field = [&](const char16_t* name) -> std::optional<Value> {
        if (!o->has_property(PropertyKey(name))) return std::nullopt;
        return o->get(PropertyKey(name));
    };
    if (auto e = field(u"enumerable")) d.enumerable = to_boolean(*e);
    if (auto c = field(u"configurable")) d.configurable = to_boolean(*c);
    if (auto val = field(u"value")) d.value = *val;
    if (auto w = field(u"writable")) d.writable = to_boolean(*w);
    if (auto g = field(u"get")) {
        if (!g->is_undefined() && !is_callable(*g)) throw_type_error("Getter must be a function");
        d.get = *g;
    }
    if (auto s = field(u"set")) {
        if (!s->is_undefined() && !is_callable(*s)) throw_type_error("Setter must be a function");
        d.set = *s;
    }
    if (d.is_accessor() && d.is_data())
        throw_type_error("Invalid property descriptor. Cannot both specify accessors and a value or writable attribute");
    return d;
}

Value from_property_descriptor(const std::optional<Descriptor>& desc) {
    if (!desc) return Value();
    Object* o = make_object();
    if (desc->value) create_data_property(o, u"value", *desc->value);
    if (desc->writable) create_data_property(o, u"writable", Value(*desc->writable));
    if (desc->get) create_data_property(o, u"get", *desc->get);
    if (desc->set) create_data_property(o, u"set", *desc->set);
    if (desc->enumerable) create_data_property(o, u"enumerable", Value(*desc->enumerable));
    if (desc->configurable) create_data_property(o, u"configurable", Value(*desc->configurable));
    return Value(o);
}

bool set_integrity_level(Object* o, bool frozen) {
    if (!o->prevent_extensions()) return false;
    for (const PropertyKey& k : o->own_property_keys()) {
        Descriptor d;
        d.configurable = false;
        if (frozen) {
            auto current = o->get_own_property(k);
            if (current && current->is_data()) d.writable = false;
        }
        define_property_or_throw(o, k, d);
    }
    return true;
}

bool test_integrity_level(Object* o, bool frozen) {
    if (o->is_extensible()) return false;
    for (const PropertyKey& k : o->own_property_keys()) {
        auto d = o->get_own_property(k);
        if (!d) continue;
        if (d->configurable.value_or(false)) return false;
        if (frozen && d->is_data() && d->writable.value_or(false)) return false;
    }
    return true;
}

// ---- Making things ----

Object* make_object(Object* prototype) {
    return heap().make<Object>(prototype ? prototype : current_realm()->object_prototype);
}

ArrayObject* make_array(Args values) {
    auto* a = heap().make<ArrayObject>(current_realm()->array_prototype);
    a->elements.assign(values.begin(), values.end());
    a->length = static_cast<uint32_t>(values.size());
    return a;
}

void set_function_length(Object* f, double length) {
    define_property_or_throw(f, u"length", Descriptor::data(Value(length), kConfigurable));
}

void set_function_name(Object* f, const PropertyKey& name, const std::u16string& prefix) {
    std::u16string text;
    if (name.is_symbol()) {
        auto& d = name.symbol->description;
        text = d ? u"[" + *d + u"]" : u"";
    } else {
        text = name.string;
    }
    if (!prefix.empty()) text = prefix + u" " + text;
    define_property_or_throw(f, u"name", Descriptor::data(Value(make_string(text)), kConfigurable));
}

NativeFunction* make_function(const std::u16string& name, int length, NativeFunction::Behaviour behaviour,
                              bool constructor, Object* prototype) {
    Realm* realm = current_realm();
    auto* f = heap().make<NativeFunction>(realm, prototype ? prototype : realm->function_prototype,
                                          std::move(behaviour), constructor);
    f->define(u"length", Value(length), kConfigurable);
    f->define(u"name", Value(make_string(name)), kConfigurable);
    return f;
}

NativeFunction* define_method(Object* o, const PropertyKey& key, int length, NativeFunction::Behaviour behaviour) {
    std::u16string name = key.is_symbol() ? u"[" + key.symbol->description.value_or(u"") + u"]" : key.string;
    NativeFunction* f = make_function(name, length, std::move(behaviour));
    o->define(key, Value(f));
    return f;
}

void define_getter(Object* o, const PropertyKey& key, NativeFunction::Behaviour behaviour) {
    std::u16string name = key.is_symbol() ? u"[" + key.symbol->description.value_or(u"") + u"]" : key.string;
    NativeFunction* f = make_function(u"get " + name, 0, std::move(behaviour));
    o->define_accessor(key, Value(f), Value(), kConfigurable);
}

Symbol* make_symbol(std::optional<std::u16string> description) { return heap().make<Symbol>(std::move(description)); }

// ---- Iteration ----

IteratorRecord get_iterator_from_method(Value v, Value method) {
    Value iterator = call(method, v);
    if (!iterator.is_object()) throw_type_error("Result of the Symbol.iterator method is not an object");
    return {iterator.as_object(), iterator.as_object()->get(u"next"), false};
}

Object* make_async_from_sync_iterator(const IteratorRecord& sync);  // in builtins

IteratorRecord get_iterator(Value v, bool async) {
    if (async) {
        Value method = get_method(v, symbols().async_iterator);
        if (method.is_undefined()) {
            Value sync_method = get_method(v, symbols().iterator);
            if (sync_method.is_undefined()) throw_type_error(to_utf8(type_of(v)) + " is not async iterable");
            IteratorRecord sync = get_iterator_from_method(v, sync_method);
            Object* wrapper = make_async_from_sync_iterator(sync);
            return {wrapper, wrapper->get(u"next"), false};
        }
        return get_iterator_from_method(v, method);
    }
    Value method = get_method(v, symbols().iterator);
    if (method.is_undefined()) {
        std::u16string what = v.is_object() ? u"object" : to_u16string(v.is_symbol() ? Value(make_string("symbol")) : v);
        throw_type_error(to_utf8(what) + " is not iterable");
    }
    return get_iterator_from_method(v, method);
}

std::optional<Value> iterator_step_value(IteratorRecord& r) {
    Value result = call(r.next_method, Value(r.iterator));
    if (!result.is_object()) {
        r.done = true;
        throw_type_error("Iterator result " + to_utf8(to_u16string(result)) + " is not an object");
    }
    if (to_boolean(result.as_object()->get(u"done"))) {
        r.done = true;
        return std::nullopt;
    }
    return result.as_object()->get(u"value");
}

void iterator_close(IteratorRecord& r) {
    Value ret = get_method(Value(r.iterator), u"return");
    if (ret.is_undefined()) return;
    Value result = call(ret, Value(r.iterator));
    if (!result.is_object()) throw_type_error("iterator.return() did not return an object");
}

void iterator_close_on_throw(IteratorRecord& r) {
    try {
        Value ret = get_method(Value(r.iterator), u"return");
        if (!ret.is_undefined()) call(ret, Value(r.iterator));
    } catch (const ThrowCompletion&) {
        // The original throw wins.
    }
}

Object* create_iter_result(Value value, bool done) {
    Object* o = make_object();
    o->define(u"value", value, kDefaultAttributes);
    o->define(u"done", Value(done), kDefaultAttributes);
    return o;
}

ValueList iterate_to_list(Value iterable) {
    IteratorRecord r = get_iterator(iterable);
    ValueList out;
    while (auto v = iterator_step_value(r)) out.push_back(*v);
    return out;
}

}  // namespace js
