// JSON (25.5): parse and stringify.

#include <algorithm>
#include <cmath>

#include "js/builtins/internal.h"

namespace js {

namespace {

// JSON's grammar (ECMA-404), as JSON.parse reads it.
class JsonParser {
public:
    explicit JsonParser(const std::u16string& s) : s_(s) {}

    Value parse() {
        Value v = value();
        space();
        if (i_ != s_.size()) fail();
        return v;
    }

private:
    [[noreturn]] void fail() {
        if (i_ >= s_.size()) throw_syntax_error("Unexpected end of JSON input");
        std::u16string token(1, s_[i_]);
        throw_syntax_error("Unexpected token '" + to_utf8(token) + "', \"" + to_utf8(s_.substr(0, 30)) +
                           (s_.size() > 30 ? "\"... is not valid JSON" : "\" is not valid JSON"));
    }
    void space() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) i_++;
    }
    bool literal(const char16_t* word) {
        std::u16string_view w(word);
        if (s_.compare(i_, w.size(), w) != 0) return false;
        i_ += w.size();
        return true;
    }
    Value value() {
        space();
        if (i_ >= s_.size()) fail();
        char16_t c = s_[i_];
        if (c == '{') return object();
        if (c == '[') return array();
        if (c == '"') return Value(make_string(string()));
        if (c == '-' || (c >= '0' && c <= '9')) return number();
        if (literal(u"true")) return Value(true);
        if (literal(u"false")) return Value(false);
        if (literal(u"null")) return Value::null();
        fail();
    }
    Value object() {
        i_++;
        Object* o = make_object();
        space();
        if (i_ < s_.size() && s_[i_] == '}') {
            i_++;
            return Value(o);
        }
        for (;;) {
            space();
            if (i_ >= s_.size() || s_[i_] != '"') fail();
            std::u16string key = string();
            space();
            if (i_ >= s_.size() || s_[i_] != ':') fail();
            i_++;
            Value v = value();
            create_data_property(o, PropertyKey(key), v);
            space();
            if (i_ < s_.size() && s_[i_] == ',') {
                i_++;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == '}') {
                i_++;
                return Value(o);
            }
            fail();
        }
    }
    Value array() {
        i_++;
        ArrayObject* a = make_array();
        space();
        if (i_ < s_.size() && s_[i_] == ']') {
            i_++;
            return Value(a);
        }
        for (;;) {
            a->push(value());
            space();
            if (i_ < s_.size() && s_[i_] == ',') {
                i_++;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == ']') {
                i_++;
                return Value(a);
            }
            fail();
        }
    }
    std::u16string string() {
        i_++;
        std::u16string out;
        for (;;) {
            if (i_ >= s_.size()) fail();
            char16_t c = s_[i_];
            if (c == '"') {
                i_++;
                return out;
            }
            if (c < 0x20) fail();
            if (c != '\\') {
                out += c;
                i_++;
                continue;
            }
            i_++;
            if (i_ >= s_.size()) fail();
            char16_t e = s_[i_++];
            switch (e) {
            case '"': out += u'"'; break;
            case '\\': out += u'\\'; break;
            case '/': out += u'/'; break;
            case 'b': out += u'\b'; break;
            case 'f': out += u'\f'; break;
            case 'n': out += u'\n'; break;
            case 'r': out += u'\r'; break;
            case 't': out += u'\t'; break;
            case 'u': {
                unsigned v = 0;
                for (int k = 0; k < 4; k++) {
                    if (i_ >= s_.size()) fail();
                    char16_t h = s_[i_++];
                    int d = h >= '0' && h <= '9' ? h - '0' : (h | 0x20) >= 'a' && (h | 0x20) <= 'f' ? (h | 0x20) - 'a' + 10 : -1;
                    if (d < 0) {
                        i_--;
                        fail();
                    }
                    v = v * 16 + d;
                }
                out += static_cast<char16_t>(v);
                break;
            }
            default: i_--; fail();
            }
        }
    }
    Value number() {
        size_t start = i_;
        if (s_[i_] == '-') i_++;
        if (i_ >= s_.size()) fail();
        if (s_[i_] == '0') {
            i_++;
        } else if (s_[i_] >= '1' && s_[i_] <= '9') {
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') i_++;
        } else {
            fail();
        }
        if (i_ < s_.size() && s_[i_] == '.') {
            i_++;
            size_t digits = i_;
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') i_++;
            if (i_ == digits) fail();
        }
        if (i_ < s_.size() && (s_[i_] | 0x20) == 'e') {
            i_++;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) i_++;
            size_t digits = i_;
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') i_++;
            if (i_ == digits) fail();
        }
        std::string text(s_.begin() + start, s_.begin() + i_);
        return Value(std::strtod(text.c_str(), nullptr));
    }

    const std::u16string& s_;
    size_t i_ = 0;
};

// InternalizeJSONProperty (25.5.1.1): the reviver, bottom up.
Value internalise(Object* holder, const PropertyKey& name, Value reviver) {
    Value v = holder->get(name, Value(holder));
    if (v.is_object()) {
        Object* o = v.as_object();
        auto revive = [&](const PropertyKey& key) {
            Value n = internalise(o, key, reviver);
            if (n.is_undefined()) o->delete_property(key);
            else create_data_property(o, key, n);
        };
        if (is_array(v)) {
            double len = length_of_array_like(o);
            for (double i = 0; i < len; i++) revive(PropertyKey(static_cast<uint32_t>(i)));
        } else {
            for (const auto& key : o->own_property_keys()) {
                if (key.is_symbol()) continue;
                auto d = o->get_own_property(key);
                if (d && d->enumerable.value_or(false)) revive(key);
            }
        }
    }
    ValueList args{Value(make_string(name.string)), v};
    return call(reviver, Value(holder), args);
}

// QuoteJSONString (25.5.2.3).
std::u16string quote(const std::u16string& s) {
    std::u16string out = u"\"";
    for (size_t i = 0; i < s.size(); i++) {
        char16_t c = s[i];
        switch (c) {
        case '\b': out += u"\\b"; continue;
        case '\t': out += u"\\t"; continue;
        case '\n': out += u"\\n"; continue;
        case '\f': out += u"\\f"; continue;
        case '\r': out += u"\\r"; continue;
        case '"': out += u"\\\""; continue;
        case '\\': out += u"\\\\"; continue;
        default: break;
        }
        bool lone = false;
        if (c >= 0xD800 && c <= 0xDBFF) lone = i + 1 >= s.size() || s[i + 1] < 0xDC00 || s[i + 1] > 0xDFFF;
        else if (c >= 0xDC00 && c <= 0xDFFF) lone = i == 0 || s[i - 1] < 0xD800 || s[i - 1] > 0xDBFF;
        if (c < 0x20 || lone) {
            static const char hex[] = "0123456789abcdef";
            out += u"\\u";
            for (int shift = 12; shift >= 0; shift -= 4) out += static_cast<char16_t>(hex[(c >> shift) & 15]);
        } else {
            out += c;
        }
    }
    return out + u"\"";
}

class Stringifier {
public:
    Value replacer;
    std::optional<std::vector<PropertyKey>> property_list;
    std::u16string gap, indent;
    std::vector<Object*> stack;

    // SerializeJSONProperty (25.5.2.2): nullopt for undefined.
    std::optional<std::u16string> property(Object* holder, const PropertyKey& key) {
        Value v = holder->get(key, Value(holder));
        if (v.is_object()) {
            Value to_json = v.as_object()->get(u"toJSON");
            if (is_callable(to_json)) {
                Value k(make_string(key.string));
                v = call(to_json, v, Args(&k, 1));
            }
        }
        if (!replacer.is_undefined()) {
            ValueList args{Value(make_string(key.string)), v};
            v = call(replacer, Value(holder), args);
        }
        if (v.is_object()) {
            switch (v.as_object()->kind()) {
            case ObjectKind::Number: v = Value(to_number(v)); break;
            case ObjectKind::String: v = Value(to_string(v)); break;
            case ObjectKind::Boolean: v = v.as_object()->primitive; break;
            default: break;
            }
        }
        if (v.is_null()) return u"null";
        if (v.is_boolean()) return v.as_boolean() ? u"true" : u"false";
        if (v.is_string()) return quote(v.as_string()->text);
        if (v.is_number()) return std::isfinite(v.as_number()) ? number_to_string(v.as_number()) : u"null";
        if (v.is_object() && !is_callable(v)) return is_array(v) ? array(v.as_object()) : object(v.as_object());
        return std::nullopt;
    }

    void enter(Object* o) {
        if (std::find(stack.begin(), stack.end(), o) != stack.end())
            throw_type_error("Converting circular structure to JSON");
        stack.push_back(o);
    }

    std::u16string join(const std::vector<std::u16string>& parts, char16_t open, char16_t close, const std::u16string& stepback) {
        if (parts.empty()) return std::u16string{open, close};
        std::u16string out(1, open);
        if (gap.empty()) {
            for (size_t i = 0; i < parts.size(); i++) out += (i ? u"," : u"") + parts[i];
        } else {
            for (size_t i = 0; i < parts.size(); i++) out += (i ? u",\n" : u"\n") + indent + parts[i];
            out += u"\n" + stepback;
        }
        return out + close;
    }

    std::u16string object(Object* o) {
        enter(o);
        std::u16string stepback = indent;
        indent += gap;
        std::vector<PropertyKey> keys;
        if (property_list) {
            keys = *property_list;
        } else {
            for (const auto& key : o->own_property_keys()) {
                if (key.is_symbol()) continue;
                auto d = o->get_own_property(key);
                if (d && d->enumerable.value_or(false)) keys.push_back(key);
            }
        }
        std::vector<std::u16string> parts;
        for (const auto& key : keys) {
            auto s = property(o, key);
            if (!s) continue;
            parts.push_back(quote(key.string) + (gap.empty() ? u":" : u": ") + *s);
        }
        std::u16string out = join(parts, '{', '}', stepback);
        stack.pop_back();
        indent = stepback;
        return out;
    }

    std::u16string array(Object* o) {
        enter(o);
        std::u16string stepback = indent;
        indent += gap;
        std::vector<std::u16string> parts;
        double len = length_of_array_like(o);
        for (double i = 0; i < len; i++) parts.push_back(property(o, PropertyKey(static_cast<uint32_t>(i))).value_or(u"null"));
        std::u16string out = join(parts, '[', ']', stepback);
        stack.pop_back();
        indent = stepback;
        return out;
    }
};

}  // namespace

void install_json(Realm* r) {
    Object* json = make_object();
    json->define(symbols().to_string_tag, Value(make_string("JSON")), kConfigurable);
    define_method(json, u"parse", 2, [](NativeFunction&, Value, Args a, Object*) -> Value {
        std::u16string text = to_u16string(arg(a, 0));
        Value result = JsonParser(text).parse();
        if (!is_callable(arg(a, 1))) return result;
        Object* root = make_object();
        create_data_property_or_throw(root, u"", result);
        return internalise(root, PropertyKey(u""), arg(a, 1));
    });
    define_method(json, u"stringify", 3, [](NativeFunction&, Value, Args a, Object*) -> Value {
        Stringifier s;
        Value replacer = arg(a, 1);
        if (is_callable(replacer)) {
            s.replacer = replacer;
        } else if (is_array(replacer)) {
            std::vector<PropertyKey> list;
            Object* ro = replacer.as_object();
            double len = length_of_array_like(ro);
            for (double i = 0; i < len; i++) {
                Value v = ro->get(PropertyKey(static_cast<uint32_t>(i)));
                std::optional<std::u16string> item;
                if (v.is_string()) item = v.as_string()->text;
                else if (v.is_number()) item = number_to_string(v.as_number());
                else if (v.is_object() && (v.as_object()->kind() == ObjectKind::String || v.as_object()->kind() == ObjectKind::Number))
                    item = to_u16string(v);
                if (item && std::find(list.begin(), list.end(), PropertyKey(*item)) == list.end()) list.push_back(PropertyKey(*item));
            }
            s.property_list = list;
        }
        Value space = arg(a, 2);
        if (space.is_object()) {
            if (space.as_object()->kind() == ObjectKind::Number) space = Value(to_number(space));
            else if (space.as_object()->kind() == ObjectKind::String) space = Value(to_string(space));
        }
        if (space.is_number()) {
            double n = std::min(10.0, to_integer_or_infinity(space));
            if (n >= 1) s.gap = std::u16string(static_cast<size_t>(n), u' ');
        } else if (space.is_string()) {
            s.gap = space.as_string()->text.substr(0, 10);
        }
        Object* wrapper = make_object();
        create_data_property_or_throw(wrapper, u"", arg(a, 0));
        auto result = s.property(wrapper, PropertyKey(u""));
        return result ? Value(make_string(*result)) : Value();
    });
    json->define(u"rawJSON", Value());
    json->delete_property(u"rawJSON");
    r->global_object->define(u"JSON", Value(json));
}

}  // namespace js
