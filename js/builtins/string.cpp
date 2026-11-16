// String (22.1) and its iterator.

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <xlocale.h>

#include "js/builtins/internal.h"
#include "js/lexer.h"

namespace js {

namespace {

const std::pair<char32_t, char32_t> kFolding[] = {
#include "js/case_folding.inc"
};

String* this_string(Value self, const char* method) {
    if (self.is_nullish())
        throw_type_error(std::string("String.prototype.") + method + " called on null or undefined");
    return to_string(self);
}

bool is_trim_space(char16_t c) {
    return c == '\t' || c == '\n' || c == 0x0B || c == 0x0C || c == '\r' || c == ' ' || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000 || c == 0xFEFF;
}

std::u16string trim(const std::u16string& s, bool start, bool end) {
    size_t a = 0, b = s.size();
    if (start)
        while (a < b && is_trim_space(s[a])) a++;
    if (end)
        while (b > a && is_trim_space(s[b - 1])) b--;
    return s.substr(a, b - a);
}

// A relative index argument, clamped to [0, len].
size_t relative_index(Value v, size_t len, size_t if_undefined) {
    if (v.is_undefined()) return if_undefined;
    double i = to_integer_or_infinity(v);
    if (i < 0) return static_cast<size_t>(std::max(0.0, static_cast<double>(len) + i));
    return static_cast<size_t>(std::min(i, static_cast<double>(len)));
}

bool is_regexp(Value v) {
    if (!v.is_object()) return false;
    Value m = v.as_object()->get(symbols().match);
    if (!m.is_undefined()) return to_boolean(m);
    return v.as_object()->kind() == ObjectKind::RegExp;
}

locale_t utf8_locale() {
    static locale_t l = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", nullptr);
    return l;
}

}  // namespace

char32_t simple_fold(char32_t c) {
    auto it = std::lower_bound(std::begin(kFolding), std::end(kFolding), std::make_pair(c, char32_t(0)));
    if (it != std::end(kFolding) && it->first == c) return it->second;
    return c;
}

CodePoint code_point_at(const std::u16string& s, size_t i) {
    char16_t first = s[i];
    if (first < 0xD800 || first > 0xDFFF) return {first, 1, false};
    if (first >= 0xDC00 || i + 1 == s.size()) return {first, 1, true};
    char16_t second = s[i + 1];
    if (second < 0xDC00 || second > 0xDFFF) return {first, 1, true};
    return {static_cast<char32_t>(0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00)), 2, false};
}

// toLowerCase and toUpperCase by the C library's Unicode tables, and
// German ß upper-cased to SS.
std::u16string to_lower(const std::u16string& s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        CodePoint cp = code_point_at(s, i);
        i += cp.units;
        append_code_point(out, static_cast<char32_t>(towlower_l(static_cast<wint_t>(cp.code_point), utf8_locale())));
    }
    return out;
}

std::u16string to_upper(const std::u16string& s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        CodePoint cp = code_point_at(s, i);
        i += cp.units;
        if (cp.code_point == 0xDF) {
            out += u"SS";
            continue;
        }
        append_code_point(out, static_cast<char32_t>(towupper_l(static_cast<wint_t>(cp.code_point), utf8_locale())));
    }
    return out;
}

void install_string(Realm* r) {
    auto* proto = heap().make<StringObject>(r->object_prototype, make_string(""));
    r->string_prototype = proto;
    NativeFunction* ctor = make_function(u"String", 1, [](NativeFunction&, Value, Args args, Object* new_target) -> Value {
        String* s;
        if (args.empty()) s = make_string("");
        else if (!new_target && args[0].is_symbol()) s = make_string(u"Symbol(" + args[0].as_symbol()->description.value_or(u"") + u")");
        else s = to_string(args[0]);
        if (!new_target) return Value(s);
        return Value(heap().make<StringObject>(get_prototype_from_constructor(new_target, &Realm::string_prototype), s));
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));

    define_method(ctor, u"fromCharCode", 1, [](NativeFunction&, Value, Args a, Object*) -> Value {
        std::u16string s;
        for (const Value& v : a) s += static_cast<char16_t>(to_uint16(v));
        return Value(make_string(s));
    });
    define_method(ctor, u"fromCodePoint", 1, [](NativeFunction&, Value, Args a, Object*) -> Value {
        std::u16string s;
        for (const Value& v : a) {
            double n = to_number(v);
            if (n != std::trunc(n) || n < 0 || n > 0x10FFFF) throw_range_error("Invalid code point " + to_utf8(to_u16string(v)));
            append_code_point(s, static_cast<char32_t>(n));
        }
        return Value(make_string(s));
    });
    define_method(ctor, u"raw", 1, [](NativeFunction&, Value, Args a, Object*) -> Value {
        Object* cooked = to_object(arg(a, 0));
        Object* raw = to_object(cooked->get(u"raw"));
        double len = length_of_array_like(raw);
        std::u16string out;
        for (double i = 0; i < len; i++) {
            out += to_u16string(raw->get(PropertyKey(static_cast<uint32_t>(i))));
            if (i + 1 < len && i + 1 < a.size()) out += to_u16string(a[static_cast<size_t>(i) + 1]);
        }
        return Value(make_string(out));
    });

    auto method = [&](const char16_t* name, int length, auto body) {
        define_method(proto, PropertyKey(name), length, body);
    };
    method(u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        if (self.is_string()) return self;
        if (self.is_object() && self.as_object()->kind() == ObjectKind::String) return self.as_object()->primitive;
        throw_type_error("String.prototype.toString requires that 'this' be a String");
    });
    proto->define(u"valueOf", proto->get(u"toString"));
    method(u"at", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "at")->text;
        double k = to_integer_or_infinity(arg(a, 0));
        if (k < 0) k += static_cast<double>(s.size());
        if (k < 0 || k >= static_cast<double>(s.size())) return Value();
        return Value(make_string(std::u16string(1, s[static_cast<size_t>(k)])));
    });
    method(u"charAt", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "charAt")->text;
        double k = to_integer_or_infinity(arg(a, 0));
        if (k < 0 || k >= static_cast<double>(s.size())) return Value(make_string(""));
        return Value(make_string(std::u16string(1, s[static_cast<size_t>(k)])));
    });
    method(u"charCodeAt", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "charCodeAt")->text;
        double k = to_integer_or_infinity(arg(a, 0));
        if (k < 0 || k >= static_cast<double>(s.size())) return Value(NAN);
        return Value(static_cast<double>(s[static_cast<size_t>(k)]));
    });
    method(u"codePointAt", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "codePointAt")->text;
        double k = to_integer_or_infinity(arg(a, 0));
        if (k < 0 || k >= static_cast<double>(s.size())) return Value();
        return Value(static_cast<double>(code_point_at(s, static_cast<size_t>(k)).code_point));
    });
    method(u"concat", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        std::u16string s = this_string(self, "concat")->text;
        for (const Value& v : a) s += to_u16string(v);
        return Value(make_string(s));
    });
    auto search_string = [](const char* name, int mode) {
        // 0 includes, 1 startsWith, 2 endsWith
        return [name, mode](NativeFunction&, Value self, Args a, Object*) -> Value {
            const auto& s = this_string(self, name)->text;
            if (is_regexp(arg(a, 0)))
                throw_type_error(std::string("First argument to String.prototype.") + name + " must not be a regular expression");
            std::u16string search = to_u16string(arg(a, 0));
            if (mode == 2) {
                size_t end = arg(a, 1).is_undefined() ? s.size() : static_cast<size_t>(std::clamp(to_integer_or_infinity(arg(a, 1)), 0.0, static_cast<double>(s.size())));
                if (search.size() > end) return Value(false);
                return Value(s.compare(end - search.size(), search.size(), search) == 0);
            }
            size_t start = static_cast<size_t>(std::clamp(to_integer_or_infinity(arg(a, 1)), 0.0, static_cast<double>(s.size())));
            if (mode == 1) return Value(s.compare(start, search.size(), search) == 0 && start + search.size() <= s.size());
            return Value(s.find(search, start) != std::u16string::npos);
        };
    };
    method(u"includes", 1, search_string("includes", 0));
    method(u"startsWith", 1, search_string("startsWith", 1));
    method(u"endsWith", 1, search_string("endsWith", 2));
    method(u"indexOf", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "indexOf")->text;
        std::u16string search = to_u16string(arg(a, 0));
        size_t start = static_cast<size_t>(std::clamp(to_integer_or_infinity(arg(a, 1)), 0.0, static_cast<double>(s.size())));
        size_t i = s.find(search, start);
        return Value(i == std::u16string::npos ? -1.0 : static_cast<double>(i));
    });
    method(u"lastIndexOf", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "lastIndexOf")->text;
        std::u16string search = to_u16string(arg(a, 0));
        double pos = to_number(arg(a, 1));
        size_t start = std::isnan(pos) ? s.size() : static_cast<size_t>(std::clamp(std::trunc(pos), 0.0, static_cast<double>(s.size())));
        size_t i = s.rfind(search, start);
        return Value(i == std::u16string::npos ? -1.0 : static_cast<double>(i));
    });
    method(u"localeCompare", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "localeCompare")->text;
        std::u16string that = to_u16string(arg(a, 0));
        return Value(s < that ? -1.0 : s > that ? 1.0 : 0.0);
    });
    method(u"normalize", 0, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        String* s = this_string(self, "normalize");
        std::u16string form = arg(a, 0).is_undefined() ? u"NFC" : to_u16string(arg(a, 0));
        if (form != u"NFC" && form != u"NFD" && form != u"NFKC" && form != u"NFKD")
            throw_range_error("The normalization form should be one of NFC, NFD, NFKC, NFKD.");
        return Value(s);
    });
    auto pad = [](bool at_start) {
        return [at_start](NativeFunction&, Value self, Args a, Object*) -> Value {
            const auto& s = this_string(self, at_start ? "padStart" : "padEnd")->text;
            double max = to_length(arg(a, 0));
            if (max <= static_cast<double>(s.size())) return Value(make_string(s));
            std::u16string filler = arg(a, 1).is_undefined() ? u" " : to_u16string(arg(a, 1));
            if (filler.empty()) return Value(make_string(s));
            size_t fill_len = static_cast<size_t>(max) - s.size();
            std::u16string fill;
            while (fill.size() < fill_len) fill += filler;
            fill.resize(fill_len);
            return Value(make_string(at_start ? fill + s : s + fill));
        };
    };
    method(u"padStart", 1, pad(true));
    method(u"padEnd", 1, pad(false));
    method(u"repeat", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "repeat")->text;
        double n = to_integer_or_infinity(arg(a, 0));
        if (n < 0 || std::isinf(n)) throw_range_error("Invalid count value: " + to_utf8(to_u16string(arg(a, 0))));
        if (s.empty() || n == 0) return Value(make_string(""));
        if (n * static_cast<double>(s.size()) > (1 << 29)) throw_range_error("Invalid string length");
        std::u16string out;
        for (double i = 0; i < n; i++) out += s;
        return Value(make_string(out));
    });
    method(u"slice", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "slice")->text;
        size_t from = relative_index(arg(a, 0), s.size(), 0), to = relative_index(arg(a, 1), s.size(), s.size());
        return Value(make_string(from < to ? s.substr(from, to - from) : u""));
    });
    method(u"substring", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "substring")->text;
        double len = static_cast<double>(s.size());
        double start = std::clamp(to_integer_or_infinity(arg(a, 0)), 0.0, len);
        double end = arg(a, 1).is_undefined() ? len : std::clamp(to_integer_or_infinity(arg(a, 1)), 0.0, len);
        size_t from = static_cast<size_t>(std::min(start, end)), to = static_cast<size_t>(std::max(start, end));
        return Value(make_string(s.substr(from, to - from)));
    });
    method(u"substr", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        const auto& s = this_string(self, "substr")->text;
        size_t start = relative_index(arg(a, 0), s.size(), 0);
        double len = arg(a, 1).is_undefined() ? INFINITY : to_integer_or_infinity(arg(a, 1));
        double end = std::min(static_cast<double>(start) + len, static_cast<double>(s.size()));
        if (end <= static_cast<double>(start)) return Value(make_string(""));
        return Value(make_string(s.substr(start, static_cast<size_t>(end) - start)));
    });
    method(u"toLowerCase", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(to_lower(this_string(self, "toLowerCase")->text)));
    });
    method(u"toUpperCase", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(to_upper(this_string(self, "toUpperCase")->text)));
    });
    proto->define(u"toLocaleLowerCase", proto->get(u"toLowerCase"));
    proto->define(u"toLocaleUpperCase", proto->get(u"toUpperCase"));
    method(u"trim", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(trim(this_string(self, "trim")->text, true, true)));
    });
    method(u"trimStart", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(trim(this_string(self, "trimStart")->text, true, false)));
    });
    method(u"trimEnd", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(trim(this_string(self, "trimEnd")->text, false, true)));
    });
    method(u"isWellFormed", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        const auto& s = this_string(self, "isWellFormed")->text;
        for (size_t i = 0; i < s.size();) {
            CodePoint cp = code_point_at(s, i);
            if (cp.unpaired) return Value(false);
            i += cp.units;
        }
        return Value(true);
    });
    method(u"toWellFormed", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        std::u16string s = this_string(self, "toWellFormed")->text;
        for (size_t i = 0; i < s.size();) {
            CodePoint cp = code_point_at(s, i);
            if (cp.unpaired) s[i] = 0xFFFD;
            i += cp.units;
        }
        return Value(make_string(s));
    });
    method(u"split", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        if (self.is_nullish()) throw_type_error("String.prototype.split called on null or undefined");
        Value separator = arg(a, 0), limit = arg(a, 1);
        if (!separator.is_nullish()) {
            Value splitter = get_method(separator, symbols().split);
            if (!splitter.is_undefined()) {
                ValueList args{self, limit};
                return call(splitter, separator, args);
            }
        }
        std::u16string s = to_u16string(self);
        double lim = limit.is_undefined() ? 4294967295.0 : static_cast<double>(to_uint32(limit));
        std::u16string sep = to_u16string(separator);
        ArrayObject* out = make_array();
        if (lim == 0) return Value(out);
        if (separator.is_undefined()) {
            out->push(Value(make_string(s)));
            return Value(out);
        }
        if (sep.empty()) {
            for (size_t i = 0; i < s.size() && out->length < lim; i++) out->push(Value(make_string(std::u16string(1, s[i]))));
            return Value(out);
        }
        size_t start = 0;
        for (;;) {
            size_t at = s.find(sep, start);
            if (at == std::u16string::npos) break;
            out->push(Value(make_string(s.substr(start, at - start))));
            if (out->length >= lim) return Value(out);
            start = at + sep.size();
        }
        out->push(Value(make_string(s.substr(start))));
        return Value(out);
    });
    // The methods that take a regular expression delegate to its
    // symbol-named method.
    auto delegating = [](const char* name, Symbol* (*symbol)(), bool global_check) {
        return [name, symbol, global_check](NativeFunction&, Value self, Args a, Object*) -> Value {
            if (self.is_nullish()) throw_type_error(std::string("String.prototype.") + name + " called on null or undefined");
            Value regexp = arg(a, 0);
            if (!regexp.is_nullish()) {
                if (global_check && is_regexp(regexp)) {
                    std::u16string flags = to_u16string(regexp.as_object()->get(u"flags"));
                    if (flags.find(u'g') == std::u16string::npos)
                        throw_type_error(std::string("String.prototype.") + name + " called with a non-global RegExp argument");
                }
                Value m = get_method(regexp, symbol());
                if (!m.is_undefined()) {
                    Value s = self;
                    return call(m, regexp, Args(&s, 1));
                }
            }
            std::u16string s = to_u16string(self);
            std::u16string n = to_u16(name);
            Value rx = regexp_create(regexp, n == u"matchAll" ? Value(make_string("g")) : Value());
            Value sv(make_string(s));
            return invoke(rx, symbol(), Args(&sv, 1));
        };
    };
    method(u"match", 1, delegating("match", [] { return symbols().match; }, false));
    method(u"matchAll", 1, delegating("matchAll", [] { return symbols().match_all; }, true));
    method(u"search", 1, delegating("search", [] { return symbols().search; }, false));
    auto replace = [](bool all) {
        return [all](NativeFunction&, Value self, Args a, Object*) -> Value {
            const char* name = all ? "replaceAll" : "replace";
            if (self.is_nullish()) throw_type_error(std::string("String.prototype.") + name + " called on null or undefined");
            Value search = arg(a, 0), replacement = arg(a, 1);
            if (!search.is_nullish()) {
                if (all && is_regexp(search)) {
                    std::u16string flags = to_u16string(search.as_object()->get(u"flags"));
                    if (flags.find(u'g') == std::u16string::npos)
                        throw_type_error("replaceAll must be called with a global RegExp");
                }
                Value replacer = get_method(search, symbols().replace);
                if (!replacer.is_undefined()) {
                    ValueList args{self, replacement};
                    return call(replacer, search, args);
                }
            }
            std::u16string s = to_u16string(self);
            std::u16string pattern = to_u16string(search);
            bool functional = is_callable(replacement);
            std::u16string replace_text = functional ? u"" : to_u16string(replacement);
            std::vector<size_t> positions;
            size_t advance = std::max<size_t>(1, pattern.size());
            for (size_t p = s.find(pattern, 0); p != std::u16string::npos; p = p + advance > s.size() ? std::u16string::npos : s.find(pattern, p + advance)) {
                positions.push_back(p);
                if (!all) break;
            }
            std::u16string out;
            size_t end = 0;
            for (size_t p : positions) {
                std::u16string replaced;
                if (functional) {
                    ValueList args{Value(make_string(pattern)), Value(static_cast<double>(p)), Value(make_string(s))};
                    replaced = to_u16string(call(replacement, Value(), args));
                } else {
                    replaced = get_substitution(pattern, s, p, {}, Value(), replace_text);
                }
                out += s.substr(end, p - end) + replaced;
                end = p + pattern.size();
            }
            out += s.substr(std::min(end, s.size()));
            return Value(make_string(out));
        };
    };
    method(u"replace", 2, replace(false));
    method(u"replaceAll", 2, replace(true));

    // The string iterator (22.1.5): by code point.
    Object* iter_proto = make_object(r->iterator_prototype);
    r->string_iterator_prototype = iter_proto;
    iter_proto->define(symbols().to_string_tag, Value(make_string("String Iterator")), kConfigurable);
    define_method(iter_proto, u"next", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        auto* it = self.is_object() ? dynamic_cast<SlotObject*>(self.as_object()) : nullptr;
        if (!it || it->kind() != ObjectKind::StringIterator) throw_type_error("next method called on incompatible receiver");
        if (it->slots[0].is_undefined()) return Value(create_iter_result(Value(), true));
        const auto& s = it->slots[0].as_string()->text;
        size_t i = static_cast<size_t>(it->slots[1].as_number());
        if (i >= s.size()) {
            it->slots[0] = Value();
            return Value(create_iter_result(Value(), true));
        }
        CodePoint cp = code_point_at(s, i);
        it->slots[1] = Value(static_cast<double>(i + cp.units));
        return Value(create_iter_result(Value(make_string(s.substr(i, cp.units))), false));
    });
    define_method(proto, symbols().iterator, 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        String* s = this_string(self, "[Symbol.iterator]");
        auto* it = heap().make<SlotObject>(current_realm()->string_iterator_prototype, ObjectKind::StringIterator);
        it->slots = {Value(s), Value(0)};
        return Value(it);
    });
    r->global_object->define(u"String", Value(ctor));
}

std::u16string get_substitution(const std::u16string& matched, const std::u16string& str, size_t position,
                                const std::vector<Value>& captures, Value named_captures,
                                const std::u16string& replacement) {
    std::u16string out;
    size_t m = captures.size();
    size_t tail = std::min(position + matched.size(), str.size());
    for (size_t i = 0; i < replacement.size(); i++) {
        char16_t c = replacement[i];
        if (c != '$' || i + 1 == replacement.size()) {
            out += c;
            continue;
        }
        char16_t n = replacement[i + 1];
        if (n == '$') {
            out += u'$';
            i++;
        } else if (n == '&') {
            out += matched;
            i++;
        } else if (n == '`') {
            out += str.substr(0, position);
            i++;
        } else if (n == '\'') {
            out += str.substr(tail);
            i++;
        } else if (n >= '0' && n <= '9') {
            // $n or $nn, the longer if it names a capture.
            size_t index = n - '0';
            size_t used = 1;
            if (i + 2 < replacement.size() && replacement[i + 2] >= '0' && replacement[i + 2] <= '9') {
                size_t two = index * 10 + (replacement[i + 2] - '0');
                if (two >= 1 && two <= m) {
                    index = two;
                    used = 2;
                }
            }
            if (index >= 1 && index <= m) {
                Value cap = captures[index - 1];
                if (!cap.is_undefined()) out += to_u16string(cap);
                i += used;
            } else {
                out += c;
            }
        } else if (n == '<' && !named_captures.is_undefined()) {
            size_t close = replacement.find(u'>', i + 2);
            if (close == std::u16string::npos) {
                out += c;
                continue;
            }
            std::u16string name = replacement.substr(i + 2, close - i - 2);
            Value cap = get_v(named_captures, PropertyKey(name));
            if (!cap.is_undefined()) out += to_u16string(cap);
            i = close;
        } else {
            out += c;
        }
    }
    return out;
}

}  // namespace js
