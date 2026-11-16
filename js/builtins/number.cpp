// Number and Math (sections 21.1 and 21.3), and parseInt and
// parseFloat.

#include <cmath>
#include <cstdio>
#include <random>

#include "js/builtins/internal.h"

namespace js {

namespace {

double this_number(Value v, const char* method) {
    if (v.is_number()) return v.as_number();
    if (v.is_object() && v.as_object()->kind() == ObjectKind::Number) return v.as_object()->primitive.as_number();
    throw_type_error(std::string("Number.prototype.") + method + " requires that 'this' be a Number");
}

// A double's exact decimal digits and exponent: value = 0.d1d2... ×
// 10^exponent. Doubles have finite decimal expansions, which %e prints
// in full with enough digits.
struct Decimal {
    std::string digits;  // no leading zeros, at least one digit
    int exponent;        // where the point goes: digits[0] is the 10^(exponent-1) place
};
Decimal exact_decimal(double v) {
    std::vector<char> buffer(1200);
    std::snprintf(buffer.data(), buffer.size(), "%.1100e", v);
    std::string s = buffer.data();
    size_t e = s.find('e');
    std::string digits;
    for (size_t i = 0; i < e; i++)
        if (s[i] >= '0' && s[i] <= '9') digits += s[i];
    int exp = std::stoi(s.substr(e + 1)) + 1;
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    return {digits, exp};
}

// Rounds digits to n significant ones, a tie going up, as the spec's
// "the larger n" rule says. The exponent may grow by one.
Decimal round_digits(Decimal d, int n) {
    if (n <= 0) {
        // Rounding everything away: 0, or 1 at the next place up.
        bool up = n == 0 && !d.digits.empty() && d.digits[0] >= '5';
        return up ? Decimal{"1", d.exponent + 1} : Decimal{"0", d.exponent};
    }
    if (static_cast<int>(d.digits.size()) <= n) {
        d.digits.append(n - d.digits.size(), '0');
        return d;
    }
    bool up = d.digits[n] >= '5';
    d.digits.resize(n);
    if (up) {
        int i = n - 1;
        while (i >= 0 && d.digits[i] == '9') d.digits[i--] = '0';
        if (i < 0) {
            d.digits.insert(d.digits.begin(), '1');
            d.digits.pop_back();
            d.exponent++;
        } else {
            d.digits[i]++;
        }
    }
    return d;
}

std::u16string ascii(const std::string& s) { return std::u16string(s.begin(), s.end()); }

// Number.prototype.toFixed (21.1.3.3).
std::u16string to_fixed(double x, int f) {
    if (std::isnan(x)) return u"NaN";
    if (std::abs(x) >= 1e21) return number_to_string(x);
    std::string sign = x < 0 ? "-" : "";
    x = std::abs(x);
    std::string out;
    if (x == 0) {
        out = "0";
        if (f) out += "." + std::string(f, '0');
        return ascii(sign + out);
    }
    Decimal d = exact_decimal(x);
    // Keep the digits down to the 10^-f place.
    Decimal r = round_digits(d, d.exponent + f);
    std::string digits = r.digits == "0" ? "" : r.digits;
    int exponent = r.digits == "0" ? 0 : r.exponent;
    // The integer part and f fraction digits.
    std::string all = digits;
    int int_digits = exponent;
    if (int_digits <= 0) {
        all = std::string(-int_digits, '0') + all;
        int_digits = 0;
    }
    if (static_cast<int>(all.size()) < int_digits + f) all.append(int_digits + f - all.size(), '0');
    std::string integer = int_digits ? all.substr(0, int_digits) : "0";
    std::string fraction = all.substr(int_digits, f);
    out = integer;
    if (f) out += "." + fraction;
    return ascii(sign + out);
}

std::u16string to_exponential(double x, std::optional<int> f) {
    std::string sign = x < 0 ? "-" : "";
    x = std::abs(x);
    Decimal d;
    if (x == 0) {
        d = {std::string(f.value_or(0) + 1, '0'), 1};
    } else {
        d = exact_decimal(x);
        if (f) d = round_digits(d, *f + 1);
    }
    std::string out = d.digits.substr(0, 1);
    if (d.digits.size() > 1) out += "." + d.digits.substr(1);
    int e = x == 0 ? 0 : d.exponent - 1;
    out += std::string("e") + (e < 0 ? "-" : "+") + std::to_string(std::abs(e));
    return ascii(sign + out);
}

std::u16string to_precision(double x, int p) {
    std::string sign = x < 0 ? "-" : "";
    x = std::abs(x);
    Decimal d = x == 0 ? Decimal{std::string(p, '0'), 1} : round_digits(exact_decimal(x), p);
    int e = x == 0 ? 0 : d.exponent - 1;
    std::string m = d.digits;
    std::string out;
    if (e < -6 || e >= p) {
        out = m.substr(0, 1);
        if (p > 1) out += "." + m.substr(1);
        out += std::string("e") + (e < 0 ? "-" : "+") + std::to_string(std::abs(e));
    } else if (e == p - 1) {
        out = m;
    } else if (e >= 0) {
        out = m.substr(0, e + 1) + "." + m.substr(e + 1);
    } else {
        out = "0." + std::string(-(e + 1), '0') + m;
    }
    return ascii(sign + out);
}

bool is_whitespace(char16_t c) {
    return c == '\t' || c == '\n' || c == 0x0B || c == 0x0C || c == '\r' || c == ' ' || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000 || c == 0xFEFF;
}

}  // namespace

Value parse_int(Value string, Value radix_value) {
    std::u16string s = to_u16string(string);
    size_t i = 0;
    while (i < s.size() && is_whitespace(s[i])) i++;
    int sign = 1;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        if (s[i] == '-') sign = -1;
        i++;
    }
    int radix = to_int32(radix_value);
    bool strip_prefix = true;
    if (radix != 0) {
        if (radix < 2 || radix > 36) return Value(NAN);
        if (radix != 16) strip_prefix = false;
    } else {
        radix = 10;
    }
    if (strip_prefix && i + 1 < s.size() && s[i] == '0' && (s[i + 1] | 0x20) == 'x') {
        i += 2;
        radix = 16;
    }
    double v = 0;
    size_t start = i;
    std::string decimal;
    for (; i < s.size(); i++) {
        char16_t c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'z' ? (c | 0x20) - 'a' + 10 : 99;
        if (d >= radix) break;
        v = v * radix + d;
        decimal += static_cast<char>(c);
    }
    if (i == start) return Value(NAN);
    // Base 10 is read exactly, as a decimal string would be.
    if (radix == 10) v = std::strtod(decimal.c_str(), nullptr);
    return Value(sign * v);
}

Value parse_float(Value string) {
    std::u16string s = to_u16string(string);
    size_t i = 0;
    while (i < s.size() && is_whitespace(s[i])) i++;
    s = s.substr(i);
    // The longest prefix that's a StrDecimalLiteral.
    std::string text;
    size_t j = 0;
    if (j < s.size() && (s[j] == '+' || s[j] == '-')) text += static_cast<char>(s[j++]);
    if (s.substr(j, 8) == u"Infinity") return Value(text == "-" ? -INFINITY : INFINITY);
    bool digits = false;
    while (j < s.size() && s[j] >= '0' && s[j] <= '9') text += static_cast<char>(s[j++]), digits = true;
    if (j < s.size() && s[j] == '.') {
        text += '.';
        j++;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') text += static_cast<char>(s[j++]), digits = true;
    }
    if (!digits) return Value(NAN);
    if (j < s.size() && (s[j] | 0x20) == 'e') {
        size_t k = j + 1;
        std::string e = "e";
        if (k < s.size() && (s[k] == '+' || s[k] == '-')) e += static_cast<char>(s[k++]);
        size_t start = k;
        while (k < s.size() && s[k] >= '0' && s[k] <= '9') e += static_cast<char>(s[k++]);
        if (k > start) text += e;
    }
    return Value(std::strtod(text.c_str(), nullptr));
}

void install_number_and_math(Realm* r) {
    auto* proto = heap().make<SlotObject>(r->object_prototype, ObjectKind::Number);
    proto->primitive = Value(0);
    r->number_prototype = proto;
    NativeFunction* ctor = make_function(u"Number", 1, [](NativeFunction&, Value, Args args, Object* new_target) -> Value {
        double n = args.empty() ? 0 : to_number(to_numeric(args[0]));
        if (!new_target) return Value(n);
        auto* o = heap().make<SlotObject>(get_prototype_from_constructor(new_target, &Realm::number_prototype), ObjectKind::Number);
        o->primitive = Value(n);
        return Value(o);
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));
    ctor->define(u"EPSILON", Value(std::pow(2.0, -52)), 0);
    ctor->define(u"MAX_SAFE_INTEGER", Value(9007199254740991.0), 0);
    ctor->define(u"MIN_SAFE_INTEGER", Value(-9007199254740991.0), 0);
    ctor->define(u"MAX_VALUE", Value(1.7976931348623157e308), 0);
    ctor->define(u"MIN_VALUE", Value(5e-324), 0);
    ctor->define(u"NaN", Value(NAN), 0);
    ctor->define(u"NEGATIVE_INFINITY", Value(-INFINITY), 0);
    ctor->define(u"POSITIVE_INFINITY", Value(INFINITY), 0);
    auto is_integral = [](Value v) {
        if (!v.is_number() || !std::isfinite(v.as_number())) return false;
        return std::trunc(v.as_number()) == v.as_number();
    };
    define_method(ctor, u"isFinite", 1, [](NativeFunction&, Value, Args a, Object*) {
        return Value(arg(a, 0).is_number() && std::isfinite(arg(a, 0).as_number()));
    });
    define_method(ctor, u"isNaN", 1, [](NativeFunction&, Value, Args a, Object*) {
        return Value(arg(a, 0).is_number() && std::isnan(arg(a, 0).as_number()));
    });
    define_method(ctor, u"isInteger", 1, [is_integral](NativeFunction&, Value, Args a, Object*) { return Value(is_integral(arg(a, 0))); });
    define_method(ctor, u"isSafeInteger", 1, [is_integral](NativeFunction&, Value, Args a, Object*) {
        return Value(is_integral(arg(a, 0)) && std::abs(arg(a, 0).as_number()) <= 9007199254740991.0);
    });
    Object* global = r->global_object;
    ctor->define(u"parseFloat", global->get(u"parseFloat"));
    ctor->define(u"parseInt", global->get(u"parseInt"));

    define_method(proto, u"toString", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        double x = this_number(self, "toString");
        int radix = arg(a, 0).is_undefined() ? 10 : static_cast<int>(to_integer_or_infinity(arg(a, 0)));
        if (radix < 2 || radix > 36) throw_range_error("toString() radix must be between 2 and 36");
        return Value(make_string(number_to_string(x, radix)));
    });
    define_method(proto, u"toLocaleString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(number_to_string(this_number(self, "toLocaleString"))));
    });
    define_method(proto, u"valueOf", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(this_number(self, "valueOf"));
    });
    define_method(proto, u"toFixed", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        double x = this_number(self, "toFixed");
        double f = to_integer_or_infinity(arg(a, 0));
        if (!std::isfinite(f) || f < 0 || f > 100) throw_range_error("toFixed() digits argument must be between 0 and 100");
        if (!std::isfinite(x)) return Value(make_string(number_to_string(x)));
        return Value(make_string(to_fixed(x, static_cast<int>(f))));
    });
    define_method(proto, u"toExponential", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        double x = this_number(self, "toExponential");
        double f = to_integer_or_infinity(arg(a, 0));
        if (!std::isfinite(x)) return Value(make_string(number_to_string(x)));
        if (!std::isfinite(f) || f < 0 || f > 100) throw_range_error("toExponential() argument must be between 0 and 100");
        std::optional<int> digits;
        if (!arg(a, 0).is_undefined()) digits = static_cast<int>(f);
        return Value(make_string(to_exponential(x, digits)));
    });
    define_method(proto, u"toPrecision", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        double x = this_number(self, "toPrecision");
        if (arg(a, 0).is_undefined()) return Value(make_string(number_to_string(x)));
        double p = to_integer_or_infinity(arg(a, 0));
        if (!std::isfinite(x)) return Value(make_string(number_to_string(x)));
        if (!std::isfinite(p) || p < 1 || p > 100) throw_range_error("toPrecision() argument must be between 1 and 100");
        return Value(make_string(to_precision(x, static_cast<int>(p))));
    });
    global->define(u"Number", Value(ctor));

    // Math (21.3).
    Object* math = make_object();
    math->define(symbols().to_string_tag, Value(make_string("Math")), kConfigurable);
    std::pair<const char16_t*, double> constants[] = {
        {u"E", M_E}, {u"LN10", M_LN10}, {u"LN2", M_LN2}, {u"LOG10E", M_LOG10E}, {u"LOG2E", M_LOG2E},
        {u"PI", M_PI}, {u"SQRT1_2", M_SQRT1_2}, {u"SQRT2", M_SQRT2}};
    for (auto [name, v] : constants) math->define(PropertyKey(name), Value(v), 0);
    auto unary = [&](const char16_t* name, double (*f)(double)) {
        define_method(math, PropertyKey(name), 1, [f](NativeFunction&, Value, Args a, Object*) {
            return Value(f(to_number(arg(a, 0))));
        });
    };
    unary(u"abs", [](double x) { return std::fabs(x); });
    unary(u"acos", [](double x) { return std::acos(x); });
    unary(u"acosh", [](double x) { return std::acosh(x); });
    unary(u"asin", [](double x) { return std::asin(x); });
    unary(u"asinh", [](double x) { return std::asinh(x); });
    unary(u"atan", [](double x) { return std::atan(x); });
    unary(u"atanh", [](double x) { return std::atanh(x); });
    unary(u"cbrt", [](double x) { return std::cbrt(x); });
    unary(u"ceil", [](double x) { return std::ceil(x); });
    unary(u"cos", [](double x) { return std::cos(x); });
    unary(u"cosh", [](double x) { return std::cosh(x); });
    unary(u"exp", [](double x) { return std::exp(x); });
    unary(u"expm1", [](double x) { return std::expm1(x); });
    unary(u"floor", [](double x) { return std::floor(x); });
    unary(u"fround", [](double x) { return static_cast<double>(static_cast<float>(x)); });
    unary(u"log", [](double x) { return std::log(x); });
    unary(u"log1p", [](double x) { return std::log1p(x); });
    unary(u"log10", [](double x) { return std::log10(x); });
    unary(u"log2", [](double x) { return std::log2(x); });
    unary(u"sin", [](double x) { return std::sin(x); });
    unary(u"sinh", [](double x) { return std::sinh(x); });
    unary(u"sqrt", [](double x) { return std::sqrt(x); });
    unary(u"tan", [](double x) { return std::tan(x); });
    unary(u"tanh", [](double x) { return std::tanh(x); });
    unary(u"trunc", [](double x) { return std::trunc(x); });
    unary(u"sign", [](double x) { return std::isnan(x) ? x : x > 0 ? 1.0 : x < 0 ? -1.0 : x; });
    // Math.round: the nearest integer, a half going towards +∞.
    unary(u"round", [](double x) {
        if (!std::isfinite(x) || x == 0) return x;
        if (x > 0 && x < 0.5) return 0.0;
        if (x < 0 && x >= -0.5) return -0.0;
        double f = std::floor(x);
        return x - f >= 0.5 ? f + 1 : f;
    });
    unary(u"clz32", [](double x) {
        uint32_t n = static_cast<uint32_t>(std::isfinite(x) ? static_cast<int64_t>(std::trunc(std::fmod(x, 4294967296.0))) : 0);
        return n == 0 ? 32.0 : static_cast<double>(__builtin_clz(n));
    });
    define_method(math, u"atan2", 2, [](NativeFunction&, Value, Args a, Object*) {
        return Value(std::atan2(to_number(arg(a, 0)), to_number(arg(a, 1))));
    });
    define_method(math, u"pow", 2, [](NativeFunction&, Value, Args a, Object*) {
        double b = to_number(arg(a, 0)), e = to_number(arg(a, 1));
        if (std::isnan(e) || ((b == 1 || b == -1) && std::isinf(e))) return Value(NAN);
        return Value(std::pow(b, e));
    });
    define_method(math, u"imul", 2, [](NativeFunction&, Value, Args a, Object*) {
        return Value(static_cast<double>(static_cast<int32_t>(static_cast<uint32_t>(to_int32(arg(a, 0))) *
                                                              static_cast<uint32_t>(to_int32(arg(a, 1))))));
    });
    auto extreme = [](bool max) {
        return [max](NativeFunction&, Value, Args a, Object*) -> Value {
            std::vector<double> xs;
            for (const Value& v : a) xs.push_back(to_number(v));
            double best = max ? -INFINITY : INFINITY;
            for (double x : xs) {
                if (std::isnan(x)) return Value(NAN);
                if (max ? (x > best || (x == 0 && best == 0 && !std::signbit(x))) : (x < best || (x == 0 && best == 0 && std::signbit(x))))
                    best = x;
            }
            return Value(best);
        };
    };
    define_method(math, u"max", 2, extreme(true));
    define_method(math, u"min", 2, extreme(false));
    define_method(math, u"hypot", 2, [](NativeFunction&, Value, Args a, Object*) {
        std::vector<double> xs;
        for (const Value& v : a) xs.push_back(to_number(v));
        double sum = 0;
        bool nan = false;
        for (double x : xs) {
            if (std::isinf(x)) return Value(INFINITY);
            if (std::isnan(x)) nan = true;
            sum += x * x;
        }
        return Value(nan ? NAN : std::sqrt(sum));
    });
    define_method(math, u"random", 0, [](NativeFunction&, Value, Args, Object*) {
        static std::mt19937_64 engine{std::random_device{}()};
        return Value(std::uniform_real_distribution<double>(0, 1)(engine));
    });
    global->define(u"Math", Value(math));
}

}  // namespace js
