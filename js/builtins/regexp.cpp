// RegExp objects (22.2.4 onwards) on js/regexp.cpp's matcher.

#include <cmath>

#include "js/builtins/internal.h"
#include "js/regexp.h"

namespace js {

namespace {

class RegExpObject : public Object {
public:
    explicit RegExpObject(Object* prototype) : Object(prototype) {}
    ObjectKind kind() const override { return ObjectKind::RegExp; }
    std::shared_ptr<RegExpProgram> program;
    std::u16string source, flags;
};

RegExpObject* as_regexp(Value v) { return v.is_object() ? dynamic_cast<RegExpObject*>(v.as_object()) : nullptr; }

// RegExpInitialize (22.2.3.3).
Value initialise(RegExpObject* r, Value pattern, Value flags) {
    std::u16string p = pattern.is_undefined() ? u"" : to_u16string(pattern);
    std::u16string f = flags.is_undefined() ? u"" : to_u16string(flags);
    CompiledRegExp c = compile_regexp(p, f);
    if (!c.program) throw_syntax_error(c.error);
    r->program = c.program;
    r->source = p;
    r->flags = f;
    set_or_throw(r, u"lastIndex", Value(0));
    return Value(r);
}

RegExpObject* allocate(Object* new_target) {
    auto* r = heap().make<RegExpObject>(get_prototype_from_constructor(new_target, &Realm::regexp_prototype));
    r->define(u"lastIndex", Value(0), kWritable);
    return r;
}

bool has_flag(const std::u16string& flags, char16_t f) { return flags.find(f) != std::u16string::npos; }

// RegExpBuiltinExec (22.2.7.2).
Value builtin_exec(RegExpObject* r, const std::u16string& s) {
    double last_index = to_length(r->get(u"lastIndex"));
    bool global = has_flag(r->flags, 'g'), sticky = has_flag(r->flags, 'y'), has_indices = has_flag(r->flags, 'd');
    bool full_unicode = has_flag(r->flags, 'u');
    if (!global && !sticky) last_index = 0;
    std::optional<RegExpMatch> match;
    for (;;) {
        if (last_index > static_cast<double>(s.size())) {
            if (global || sticky) set_or_throw(r, u"lastIndex", Value(0));
            return Value::null();
        }
        try {
            match = regexp_match_at(*r->program, s, static_cast<size_t>(last_index));
        } catch (const RegExpTooComplex& e) {
            throw_range_error(e.what());
        }
        if (match) break;
        if (sticky) {
            set_or_throw(r, u"lastIndex", Value(0));
            return Value::null();
        }
        last_index = static_cast<double>(advance_string_index(s, static_cast<size_t>(last_index), full_unicode));
    }
    long end = match->captures[0].second;
    if (global || sticky) set_or_throw(r, u"lastIndex", Value(static_cast<double>(end)));
    ArrayObject* a = make_array();
    long start = match->captures[0].first;
    create_data_property_or_throw(a, u"index", Value(static_cast<double>(start)));
    create_data_property_or_throw(a, u"input", Value(make_string(s)));
    const auto& names = regexp_group_names(*r->program);
    bool named = false;
    for (const auto& n : names) named = named || !n.empty();
    Object* groups = named ? heap().make<Object>(nullptr) : nullptr;
    ArrayObject* indices = has_indices ? make_array() : nullptr;
    Object* group_indices = has_indices && named ? heap().make<Object>(nullptr) : nullptr;
    for (size_t i = 0; i < match->captures.size(); i++) {
        auto [cs, ce] = match->captures[i];
        Value v = cs < 0 || ce < 0 ? Value() : Value(make_string(s.substr(cs, ce - cs)));
        a->push(v);
        Value range;
        if (has_indices) {
            if (cs >= 0 && ce >= 0) {
                ValueList pair{Value(static_cast<double>(cs)), Value(static_cast<double>(ce))};
                range = Value(make_array(pair));
            }
            indices->push(range);
        }
        if (i > 0 && i < names.size() && !names[i].empty()) {
            create_data_property_or_throw(groups, PropertyKey(names[i]), v);
            if (group_indices) create_data_property_or_throw(group_indices, PropertyKey(names[i]), range);
        }
    }
    create_data_property_or_throw(a, u"groups", groups ? Value(groups) : Value());
    if (indices) {
        create_data_property_or_throw(indices, u"groups", group_indices ? Value(group_indices) : Value());
        create_data_property_or_throw(a, u"indices", Value(indices));
    }
    return Value(a);
}

Object* this_object(Value self, const char* method) {
    if (!self.is_object()) throw_type_error(std::string("RegExp.prototype.") + method + " called on incompatible receiver");
    return self.as_object();
}

// EscapeRegExpPattern (22.2.6.13.1).
std::u16string escape_source(const std::u16string& s) {
    if (s.empty()) return u"(?:)";
    std::u16string out;
    bool in_class = false;
    for (size_t i = 0; i < s.size(); i++) {
        char16_t c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            out += c;
            out += s[++i];
            continue;
        }
        if (c == '[') in_class = true;
        else if (c == ']') in_class = false;
        if (c == '/' && !in_class) out += u"\\/";
        else if (c == '\n') out += u"\\n";
        else if (c == '\r') out += u"\\r";
        else if (c == 0x2028) out += u"\\u2028";
        else if (c == 0x2029) out += u"\\u2029";
        else out += c;
    }
    return out;
}

}  // namespace

size_t advance_string_index(const std::u16string& s, size_t index, bool unicode) {
    if (!unicode || index + 1 >= s.size()) return index + 1;
    return index + code_point_at(s, index).units;
}

Value regexp_exec(Object* r, Value s) {
    Value exec = r->get(u"exec");
    if (is_callable(exec)) {
        Value result = call(exec, Value(r), Args(&s, 1));
        if (!result.is_object() && !result.is_null()) throw_type_error("exec result must be an object or null");
        return result;
    }
    RegExpObject* rx = as_regexp(Value(r));
    if (!rx) throw_type_error("RegExp exec method called on incompatible receiver");
    return builtin_exec(rx, s.as_string()->text);
}

Value regexp_create(Value pattern, Value flags) {
    RegExpObject* r = allocate(current_realm()->regexp_constructor);
    return initialise(r, pattern, flags);
}

Value make_regexp(const std::u16string& pattern, const std::u16string& flags) {
    return regexp_create(Value(make_string(pattern)), Value(make_string(flags)));
}

void install_regexp(Realm* r) {
    Object* proto = make_object();
    r->regexp_prototype = proto;
    NativeFunction* ctor = make_class(r, u"RegExp", 2, proto, [](NativeFunction& self, Value, Args a, Object* new_target) -> Value {
        Value pattern = arg(a, 0), flags = arg(a, 1);
        bool pattern_is_regexp = false;
        if (pattern.is_object()) {
            Value m = pattern.as_object()->get(symbols().match);
            pattern_is_regexp = m.is_undefined() ? as_regexp(pattern) != nullptr : to_boolean(m);
        }
        if (!new_target) {
            new_target = &self;
            if (pattern_is_regexp && flags.is_undefined()) {
                Value c = pattern.as_object()->get(u"constructor");
                if (c.is_object() && c.as_object() == &self) return pattern;
            }
        }
        Value p, f;
        if (RegExpObject* rx = as_regexp(pattern)) {
            p = Value(make_string(rx->source));
            f = flags.is_undefined() ? Value(make_string(rx->flags)) : flags;
        } else if (pattern_is_regexp) {
            p = pattern.as_object()->get(u"source");
            f = flags.is_undefined() ? pattern.as_object()->get(u"flags") : flags;
        } else {
            p = pattern;
            f = flags;
        }
        return initialise(allocate(new_target), p, f);
    });
    r->regexp_constructor = ctor;

    define_method(proto, u"exec", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        RegExpObject* rx = as_regexp(self);
        if (!rx) throw_type_error("RegExp.prototype.exec called on incompatible receiver");
        return builtin_exec(rx, to_u16string(arg(a, 0)));
    });
    define_method(proto, u"test", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = this_object(self, "test");
        Value s(to_string(arg(a, 0)));
        return Value(!regexp_exec(o, s).is_null());
    });
    define_method(proto, u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = this_object(self, "toString");
        return Value(make_string(u"/" + to_u16string(o->get(u"source")) + u"/" + to_u16string(o->get(u"flags"))));
    });
    define_getter(proto, u"source", [](NativeFunction&, Value self, Args, Object*) -> Value {
        RegExpObject* rx = as_regexp(self);
        if (!rx) {
            if (self.is_object() && self.as_object() == current_realm()->regexp_prototype) return Value(make_string("(?:)"));
            throw_type_error("RegExp.prototype.source getter called on non-RegExp object");
        }
        return Value(make_string(escape_source(rx->source)));
    });
    std::pair<const char16_t*, char16_t> flag_getters[] = {
        {u"hasIndices", 'd'}, {u"global", 'g'}, {u"ignoreCase", 'i'}, {u"multiline", 'm'},
        {u"dotAll", 's'},     {u"unicode", 'u'}, {u"unicodeSets", 'v'}, {u"sticky", 'y'}};
    for (auto [name, flag] : flag_getters) {
        char16_t f = flag;
        define_getter(proto, PropertyKey(name), [f](NativeFunction&, Value self, Args, Object*) -> Value {
            RegExpObject* rx = as_regexp(self);
            if (!rx) {
                if (self.is_object() && self.as_object() == current_realm()->regexp_prototype) return Value();
                throw_type_error("RegExp.prototype flag getter called on non-RegExp object");
            }
            return Value(has_flag(rx->flags, f));
        });
    }
    define_getter(proto, u"flags", [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = this_object(self, "flags");
        std::u16string out;
        std::pair<const char16_t*, char16_t> order[] = {{u"hasIndices", 'd'}, {u"global", 'g'}, {u"ignoreCase", 'i'},
                                                       {u"multiline", 'm'}, {u"dotAll", 's'},    {u"unicode", 'u'},
                                                       {u"unicodeSets", 'v'}, {u"sticky", 'y'}};
        for (auto [name, flag] : order)
            if (to_boolean(o->get(PropertyKey(name)))) out += flag;
        return Value(make_string(out));
    });

    define_method(proto, symbols().match, 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* rx = this_object(self, "[Symbol.match]");
        Value s(to_string(arg(a, 0)));
        std::u16string flags = to_u16string(rx->get(u"flags"));
        if (!has_flag(flags, 'g')) return regexp_exec(rx, s);
        bool full_unicode = has_flag(flags, 'u') || has_flag(flags, 'v');
        set_or_throw(rx, u"lastIndex", Value(0));
        ArrayObject* out = make_array();
        for (;;) {
            Value result = regexp_exec(rx, s);
            if (result.is_null()) return out->length == 0 ? Value::null() : Value(out);
            Value matched(to_string(result.as_object()->get(PropertyKey(0u))));
            out->push(matched);
            if (matched.as_string()->text.empty()) {
                double this_index = to_length(rx->get(u"lastIndex"));
                set_or_throw(rx, u"lastIndex", Value(static_cast<double>(advance_string_index(s.as_string()->text, static_cast<size_t>(this_index), full_unicode))));
            }
        }
    });
    define_method(proto, symbols().search, 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* rx = this_object(self, "[Symbol.search]");
        Value s(to_string(arg(a, 0)));
        Value previous = rx->get(u"lastIndex");
        if (!same_value(previous, Value(0))) set_or_throw(rx, u"lastIndex", Value(0));
        Value result = regexp_exec(rx, s);
        if (!same_value(rx->get(u"lastIndex"), previous)) set_or_throw(rx, u"lastIndex", previous);
        if (result.is_null()) return Value(-1);
        return result.as_object()->get(u"index");
    });
    define_method(proto, symbols().replace, 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* rx = this_object(self, "[Symbol.replace]");
        std::u16string s = to_u16string(arg(a, 0));
        Value sv(make_string(s));
        Value replace_value = arg(a, 1);
        bool functional = is_callable(replace_value);
        std::u16string replace_text = functional ? u"" : to_u16string(replace_value);
        std::u16string flags = to_u16string(rx->get(u"flags"));
        bool global = has_flag(flags, 'g');
        bool full_unicode = has_flag(flags, 'u') || has_flag(flags, 'v');
        if (global) set_or_throw(rx, u"lastIndex", Value(0));
        ValueList results;
        for (;;) {
            Value result = regexp_exec(rx, sv);
            if (result.is_null()) break;
            results.push_back(result);
            if (!global) break;
            std::u16string matched = to_u16string(result.as_object()->get(PropertyKey(0u)));
            if (matched.empty()) {
                double this_index = to_length(rx->get(u"lastIndex"));
                set_or_throw(rx, u"lastIndex", Value(static_cast<double>(advance_string_index(s, static_cast<size_t>(this_index), full_unicode))));
            }
        }
        std::u16string out;
        size_t next_position = 0;
        for (const Value& result : results) {
            Object* r = result.as_object();
            double n = std::max(0.0, length_of_array_like(r) - 1);
            std::u16string matched = to_u16string(r->get(PropertyKey(0u)));
            double position = std::clamp(to_integer_or_infinity(r->get(u"index")), 0.0, static_cast<double>(s.size()));
            ValueList captures;
            for (double k = 1; k <= n; k++) {
                Value c = r->get(PropertyKey(static_cast<uint32_t>(k)));
                if (!c.is_undefined()) c = Value(to_string(c));
                captures.push_back(c);
            }
            Value named = r->get(u"groups");
            std::u16string replacement;
            if (functional) {
                ValueList args{Value(make_string(matched))};
                args.insert(args.end(), captures.begin(), captures.end());
                args.push_back(Value(position));
                args.push_back(sv);
                if (!named.is_undefined()) args.push_back(named);
                replacement = to_u16string(call(replace_value, Value(), args));
            } else {
                if (!named.is_undefined()) named = Value(to_object(named));
                replacement = get_substitution(matched, s, static_cast<size_t>(position), std::vector<Value>(captures.begin(), captures.end()), named, replace_text);
            }
            size_t pos = static_cast<size_t>(position);
            if (pos >= next_position) {
                out += s.substr(next_position, pos - next_position) + replacement;
                next_position = pos + matched.size();
            }
        }
        if (next_position < s.size()) out += s.substr(next_position);
        return Value(make_string(out));
    });
    define_method(proto, symbols().split, 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* rx = this_object(self, "[Symbol.split]");
        std::u16string s = to_u16string(arg(a, 0));
        Object* c = species_constructor(rx, current_realm()->regexp_constructor);
        std::u16string flags = to_u16string(rx->get(u"flags"));
        bool unicode = has_flag(flags, 'u') || has_flag(flags, 'v');
        std::u16string new_flags = has_flag(flags, 'y') ? flags : flags + u"y";
        ValueList ctor_args{Value(rx), Value(make_string(new_flags))};
        Object* splitter = construct(Value(c), ctor_args).as_object();
        ArrayObject* out = make_array();
        double limit = arg(a, 1).is_undefined() ? 4294967295.0 : static_cast<double>(to_uint32(arg(a, 1)));
        if (limit == 0) return Value(out);
        Value sv(make_string(s));
        if (s.empty()) {
            if (regexp_exec(splitter, sv).is_null()) out->push(sv);
            return Value(out);
        }
        size_t p = 0, q = 0;
        while (q < s.size()) {
            set_or_throw(splitter, u"lastIndex", Value(static_cast<double>(q)));
            Value z = regexp_exec(splitter, sv);
            if (z.is_null()) {
                q = advance_string_index(s, q, unicode);
                continue;
            }
            size_t e = static_cast<size_t>(std::min(to_length(splitter->get(u"lastIndex")), static_cast<double>(s.size())));
            if (e == p) {
                q = advance_string_index(s, q, unicode);
                continue;
            }
            out->push(Value(make_string(s.substr(p, q - p))));
            if (out->length == limit) return Value(out);
            p = e;
            Object* zo = z.as_object();
            double captures = std::max(0.0, length_of_array_like(zo) - 1);
            for (double i = 1; i <= captures; i++) {
                out->push(zo->get(PropertyKey(static_cast<uint32_t>(i))));
                if (out->length == limit) return Value(out);
            }
            q = p;
        }
        out->push(Value(make_string(s.substr(p))));
        return Value(out);
    });

    // matchAll and %RegExpStringIteratorPrototype% (22.2.9).
    Object* iter_proto = make_object(r->iterator_prototype);
    r->regexp_string_iterator_prototype = iter_proto;
    iter_proto->define(symbols().to_string_tag, Value(make_string("RegExp String Iterator")), kConfigurable);
    define_method(iter_proto, u"next", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        auto* it = self.is_object() ? dynamic_cast<SlotObject*>(self.as_object()) : nullptr;
        if (!it || it->kind() != ObjectKind::RegExpStringIterator) throw_type_error("next method called on incompatible receiver");
        if (it->slots[0].is_undefined()) return Value(create_iter_result(Value(), true));
        Object* rx = it->slots[0].as_object();
        Value s = it->slots[1];
        bool global = it->slots[2].as_boolean(), unicode = it->slots[3].as_boolean();
        Value match = regexp_exec(rx, s);
        if (match.is_null()) {
            it->slots[0] = Value();
            return Value(create_iter_result(Value(), true));
        }
        if (!global) {
            it->slots[0] = Value();
            return Value(create_iter_result(match, false));
        }
        if (to_u16string(match.as_object()->get(PropertyKey(0u))).empty()) {
            double this_index = to_length(rx->get(u"lastIndex"));
            set_or_throw(rx, u"lastIndex", Value(static_cast<double>(advance_string_index(s.as_string()->text, static_cast<size_t>(this_index), unicode))));
        }
        return Value(create_iter_result(match, false));
    });
    define_method(proto, symbols().match_all, 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* rx = this_object(self, "[Symbol.matchAll]");
        Value s(to_string(arg(a, 0)));
        Object* c = species_constructor(rx, current_realm()->regexp_constructor);
        Value flags = Value(to_string(rx->get(u"flags")));
        ValueList ctor_args{Value(rx), flags};
        Object* matcher = construct(Value(c), ctor_args).as_object();
        set_or_throw(matcher, u"lastIndex", Value(to_length(rx->get(u"lastIndex"))));
        const std::u16string& f = flags.as_string()->text;
        auto* it = heap().make<SlotObject>(current_realm()->regexp_string_iterator_prototype, ObjectKind::RegExpStringIterator);
        it->slots = {Value(matcher), s, Value(has_flag(f, 'g')), Value(has_flag(f, 'u') || has_flag(f, 'v'))};
        return Value(it);
    });
}

}  // namespace js
