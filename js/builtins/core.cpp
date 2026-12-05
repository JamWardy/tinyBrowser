// Object, Function, Boolean, Symbol, the Error types, the global
// object's functions, and the iterator and generator prototypes
// (sections 19, 20 and 27).

#include <cmath>

#include "js/builtins/internal.h"
#include "js/parser.h"

namespace js {

namespace {

std::u16string builtin_tag(Object* o) {
    switch (o->kind()) {
    case ObjectKind::Array: return u"Array";
    case ObjectKind::Arguments: return u"Arguments";
    case ObjectKind::Error: return u"Error";
    case ObjectKind::Boolean: return u"Boolean";
    case ObjectKind::Number: return u"Number";
    case ObjectKind::String: return u"String";
    case ObjectKind::Date: return u"Date";
    case ObjectKind::RegExp: return u"RegExp";
    default: return o->is_callable() ? u"Function" : u"Object";
    }
}

Value this_primitive(Value this_value, ObjectKind kind, Value::Type type, const char* name) {
    if (this_value.type() == type) return this_value;
    if (this_value.is_object() && this_value.as_object()->kind() == kind) return this_value.as_object()->primitive;
    throw_type_error(std::string(name) + ".prototype.valueOf requires that 'this' be a " + name);
}

void install_object(Realm* r) {
    Object* proto = r->object_prototype;
    NativeFunction* ctor = make_function(u"Object", 1, [](NativeFunction& self, Value, Args args, Object* new_target) -> Value {
        if (new_target && new_target != &self)
            return Value(make_object(get_prototype_from_constructor(new_target, &Realm::object_prototype)));
        Value v = arg(args, 0);
        if (v.is_nullish()) return Value(make_object());
        return Value(to_object(v));
    }, true);
    r->object_constructor = ctor;
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));

    define_method(ctor, u"assign", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* to = to_object(arg(args, 0));
        for (size_t i = 1; i < args.size(); i++) {
            if (args[i].is_nullish()) continue;
            Object* from = to_object(args[i]);
            for (const auto& key : from->own_property_keys()) {
                auto d = from->get_own_property(key);
                if (d && d->enumerable.value_or(false)) set_or_throw(to, key, from->get(key, Value(from)));
            }
        }
        return Value(to);
    });
    define_method(ctor, u"create", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Value p = arg(args, 0);
        if (!p.is_object() && !p.is_null()) throw_type_error("Object prototype may only be an Object or null");
        Object* o = heap().make<Object>(p.is_null() ? nullptr : p.as_object());
        if (!arg(args, 1).is_undefined()) {
            Object* props = to_object(arg(args, 1));
            for (const auto& key : props->own_property_keys()) {
                auto d = props->get_own_property(key);
                if (d && d->enumerable.value_or(false))
                    define_property_or_throw(o, key, *to_property_descriptor(props->get(key, Value(props))));
            }
        }
        return Value(o);
    });
    define_method(ctor, u"defineProperty", 3, [](NativeFunction&, Value, Args args, Object*) -> Value {
        if (!arg(args, 0).is_object()) throw_type_error("Object.defineProperty called on non-object");
        PropertyKey key = to_property_key(arg(args, 1));
        define_property_or_throw(arg(args, 0).as_object(), key, *to_property_descriptor(arg(args, 2)));
        return arg(args, 0);
    });
    define_method(ctor, u"defineProperties", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        if (!arg(args, 0).is_object()) throw_type_error("Object.defineProperties called on non-object");
        Object* props = to_object(arg(args, 1));
        std::vector<std::pair<PropertyKey, Descriptor>> descs;
        for (const auto& key : props->own_property_keys()) {
            auto d = props->get_own_property(key);
            if (d && d->enumerable.value_or(false)) descs.push_back({key, *to_property_descriptor(props->get(key, Value(props)))});
        }
        for (auto& [k, d] : descs) define_property_or_throw(arg(args, 0).as_object(), k, d);
        return arg(args, 0);
    });
    auto enumerable_own = [](Object* o, int what) {
        // 0 keys, 1 values, 2 entries
        ValueList out;
        for (const auto& key : o->own_property_keys()) {
            if (key.is_symbol()) continue;
            auto d = o->get_own_property(key);
            if (!d || !d->enumerable.value_or(false)) continue;
            Value k(make_string(key.string));
            if (what == 0) {
                out.push_back(k);
                continue;
            }
            Value v = o->get(key, Value(o));
            if (what == 1) out.push_back(v);
            else {
                ValueList pair{k, v};
                out.push_back(Value(make_array(pair)));
            }
        }
        return Value(make_array(out));
    };
    define_method(ctor, u"keys", 1, [enumerable_own](NativeFunction&, Value, Args args, Object*) {
        return enumerable_own(to_object(arg(args, 0)), 0);
    });
    define_method(ctor, u"values", 1, [enumerable_own](NativeFunction&, Value, Args args, Object*) {
        return enumerable_own(to_object(arg(args, 0)), 1);
    });
    define_method(ctor, u"entries", 1, [enumerable_own](NativeFunction&, Value, Args args, Object*) {
        return enumerable_own(to_object(arg(args, 0)), 2);
    });
    define_method(ctor, u"fromEntries", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* o = make_object();
        IteratorRecord it = get_iterator(arg(args, 0));
        while (auto entry = iterator_step_value(it)) {
            if (!entry->is_object()) {
                iterator_close_on_throw(it);
                throw_type_error("Iterator value is not an entry object");
            }
            Value k = get_v(*entry, PropertyKey(0u)), v = get_v(*entry, PropertyKey(1u));
            create_data_property_or_throw(o, to_property_key(k), v);
        }
        return Value(o);
    });
    auto integrity = [](bool frozen, bool set) {
        return [frozen, set](NativeFunction&, Value, Args args, Object*) -> Value {
            Value o = arg(args, 0);
            if (set) {
                if (!o.is_object()) return o;
                if (!set_integrity_level(o.as_object(), frozen)) throw_type_error("Cannot freeze");
                return o;
            }
            if (!o.is_object()) return Value(true);
            return Value(test_integrity_level(o.as_object(), frozen));
        };
    };
    define_method(ctor, u"freeze", 1, integrity(true, true));
    define_method(ctor, u"seal", 1, integrity(false, true));
    define_method(ctor, u"isFrozen", 1, integrity(true, false));
    define_method(ctor, u"isSealed", 1, integrity(false, false));
    define_method(ctor, u"preventExtensions", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        if (arg(args, 0).is_object() && !arg(args, 0).as_object()->prevent_extensions()) throw_type_error("Cannot prevent extensions");
        return arg(args, 0);
    });
    define_method(ctor, u"isExtensible", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(arg(args, 0).is_object() && arg(args, 0).as_object()->is_extensible());
    });
    define_method(ctor, u"getOwnPropertyDescriptor", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* o = to_object(arg(args, 0));
        return from_property_descriptor(o->get_own_property(to_property_key(arg(args, 1))));
    });
    define_method(ctor, u"getOwnPropertyDescriptors", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* o = to_object(arg(args, 0));
        Object* out = make_object();
        for (const auto& key : o->own_property_keys())
            if (auto d = o->get_own_property(key)) create_data_property_or_throw(out, key, from_property_descriptor(d));
        return Value(out);
    });
    define_method(ctor, u"getOwnPropertyNames", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        ValueList out;
        for (const auto& key : to_object(arg(args, 0))->own_property_keys())
            if (!key.is_symbol()) out.push_back(Value(make_string(key.string)));
        return Value(make_array(out));
    });
    define_method(ctor, u"getOwnPropertySymbols", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        ValueList out;
        for (const auto& key : to_object(arg(args, 0))->own_property_keys())
            if (key.is_symbol()) out.push_back(Value(key.symbol));
        return Value(make_array(out));
    });
    define_method(ctor, u"getPrototypeOf", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(to_object(arg(args, 0))->get_prototype_of());
    });
    define_method(ctor, u"setPrototypeOf", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Value o = arg(args, 0), p = arg(args, 1);
        if (o.is_nullish()) throw_type_error("Object.setPrototypeOf called on null or undefined");
        if (!p.is_object() && !p.is_null()) throw_type_error("Object prototype may only be an Object or null");
        if (!o.is_object()) return o;
        if (!o.as_object()->set_prototype_of(p.is_null() ? nullptr : p.as_object())) throw_type_error("Cyclic __proto__ value");
        return o;
    });
    define_method(ctor, u"is", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(same_value(arg(args, 0), arg(args, 1)));
    });
    define_method(ctor, u"hasOwn", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* o = to_object(arg(args, 0));
        return Value(has_own_property(o, to_property_key(arg(args, 1))));
    });
    define_method(ctor, u"groupBy", 2, [](NativeFunction&, Value, Args args, Object*) -> Value {
        Object* out = heap().make<Object>(nullptr);
        IteratorRecord it = get_iterator(arg(args, 0));
        double k = 0;
        while (auto v = iterator_step_value(it)) {
            Value index(k++);
            Value key;
            try {
                ValueList cb{*v, index};
                key = call(arg(args, 1), Value(), cb);
            } catch (const ThrowCompletion&) {
                iterator_close_on_throw(it);
                throw;
            }
            PropertyKey pk = to_property_key(key);
            Value group = out->get(pk);
            if (!group.is_object()) {
                group = Value(make_array());
                create_data_property_or_throw(out, pk, group);
            }
            static_cast<ArrayObject*>(group.as_object())->push(*v);
        }
        return Value(out);
    });

    define_method(proto, u"hasOwnProperty", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        PropertyKey key = to_property_key(arg(args, 0));
        return Value(has_own_property(to_object(self), key));
    });
    define_method(proto, u"isPrototypeOf", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        if (!arg(args, 0).is_object()) return Value(false);
        Object* o = to_object(self);
        for (Object* p = arg(args, 0).as_object()->get_prototype_of(); p; p = p->get_prototype_of())
            if (p == o) return Value(true);
        return Value(false);
    });
    define_method(proto, u"propertyIsEnumerable", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        PropertyKey key = to_property_key(arg(args, 0));
        auto d = to_object(self)->get_own_property(key);
        return Value(d && d->enumerable.value_or(false));
    });
    define_method(proto, u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        if (self.is_undefined()) return Value(make_string("[object Undefined]"));
        if (self.is_null()) return Value(make_string("[object Null]"));
        Object* o = to_object(self);
        std::u16string tag = builtin_tag(o);
        Value t = o->get(symbols().to_string_tag, Value(o));
        if (t.is_string()) tag = t.as_string()->text;
        return Value(make_string(u"[object " + tag + u"]"));
    });
    define_method(proto, u"toLocaleString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return invoke(self, u"toString");
    });
    define_method(proto, u"valueOf", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(to_object(self));
    });
    NativeFunction* get_proto = make_function(u"get __proto__", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(to_object(self)->get_prototype_of());
    });
    NativeFunction* set_proto = make_function(u"set __proto__", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        if (self.is_nullish()) throw_type_error("Object.prototype.__proto__ called on null or undefined");
        Value p = arg(args, 0);
        if ((!p.is_object() && !p.is_null()) || !self.is_object()) return Value();
        if (!self.as_object()->set_prototype_of(p.is_null() ? nullptr : p.as_object())) throw_type_error("Cyclic __proto__ value");
        return Value();
    });
    proto->define_accessor(u"__proto__", Value(get_proto), Value(set_proto), kConfigurable);
    r->global_object->define(u"Object", Value(ctor));
}

void install_function(Realm* r) {
    Object* proto = r->function_prototype;
    NativeFunction* ctor = make_function(u"Function", 1, [](NativeFunction&, Value, Args, Object*) -> Value {
        throw_error(ErrorType::EvalError, u"Code generation from strings disallowed for this context");
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));
    define_method(proto, u"call", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        if (!is_callable(self)) throw_type_error("Function.prototype.call called on non-function");
        return call(self, arg(args, 0), args.size() > 1 ? args.subspan(1) : Args());
    });
    define_method(proto, u"apply", 2, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        if (!is_callable(self)) throw_type_error("Function.prototype.apply was called on a non-function");
        if (arg(args, 1).is_nullish()) return call(self, arg(args, 0));
        ValueList list = create_list_from_array_like(arg(args, 1));
        return call(self, arg(args, 0), list);
    });
    define_method(proto, u"bind", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        if (!is_callable(self)) throw_type_error("Bind must be called on a function");
        Object* target = self.as_object();
        std::vector<Value> bound(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
        auto* f = heap().make<BoundFunction>(current_realm(), target->get_prototype_of(), target, arg(args, 0), bound);
        double length = 0;
        if (has_own_property(target, u"length")) {
            Value l = target->get(u"length");
            if (l.is_number()) {
                double n = l.as_number();
                if (std::isinf(n)) length = n > 0 ? n : 0;
                else length = std::max(0.0, std::trunc(n) - static_cast<double>(bound.size()));
            }
        }
        f->define(u"length", Value(length), kConfigurable);
        Value name = target->get(u"name");
        f->define(u"name", Value(make_string(u"bound " + (name.is_string() ? name.as_string()->text : u""))), kConfigurable);
        return Value(f);
    });
    define_method(proto, u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        if (!is_callable(self)) throw_type_error("Function.prototype.toString requires that 'this' be a Function");
        return function_to_string(self.as_object());
    });
    NativeFunction* has_instance = make_function(u"[Symbol.hasInstance]", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {
        return Value(ordinary_has_instance(self, arg(args, 0)));
    });
    proto->define(symbols().has_instance, Value(has_instance), 0);
    r->global_object->define(u"Function", Value(ctor));
}

void install_boolean(Realm* r) {
    auto* proto = heap().make<SlotObject>(r->object_prototype, ObjectKind::Boolean);
    proto->primitive = Value(false);
    r->boolean_prototype = proto;
    NativeFunction* ctor = make_function(u"Boolean", 1, [](NativeFunction&, Value, Args args, Object* new_target) -> Value {
        bool b = to_boolean(arg(args, 0));
        if (!new_target) return Value(b);
        auto* o = heap().make<SlotObject>(get_prototype_from_constructor(new_target, &Realm::boolean_prototype), ObjectKind::Boolean);
        o->primitive = Value(b);
        return Value(o);
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));
    define_method(proto, u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(make_string(this_primitive(self, ObjectKind::Boolean, Value::Type::Boolean, "Boolean").as_boolean() ? "true" : "false"));
    });
    define_method(proto, u"valueOf", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        return this_primitive(self, ObjectKind::Boolean, Value::Type::Boolean, "Boolean");
    });
    r->global_object->define(u"Boolean", Value(ctor));
}

std::vector<std::pair<std::u16string, Symbol*>>& symbol_registry() {
    static auto* registry = new std::vector<std::pair<std::u16string, Symbol*>>;
    return *registry;
}

void install_symbol(Realm* r) {
    Object* proto = make_object();
    r->symbol_prototype = proto;
    NativeFunction* ctor = make_function(u"Symbol", 0, [](NativeFunction&, Value, Args args, Object* new_target) -> Value {
        if (new_target) throw_type_error("Symbol is not a constructor");
        std::optional<std::u16string> d;
        if (!arg(args, 0).is_undefined()) d = to_u16string(arg(args, 0));
        return Value(make_symbol(d));
    }, true);
    ctor->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(ctor));
    const WellKnownSymbols& s = symbols();
    std::pair<const char16_t*, Symbol*> wk[] = {
        {u"iterator", s.iterator},       {u"asyncIterator", s.async_iterator}, {u"hasInstance", s.has_instance},
        {u"toPrimitive", s.to_primitive}, {u"toStringTag", s.to_string_tag},  {u"species", s.species},
        {u"isConcatSpreadable", s.is_concat_spreadable}, {u"unscopables", s.unscopables}, {u"match", s.match},
        {u"matchAll", s.match_all},       {u"replace", s.replace},              {u"search", s.search},
        {u"split", s.split}};
    for (auto [name, sym] : wk) ctor->define(PropertyKey(name), Value(sym), 0);
    define_method(ctor, u"for", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        std::u16string key = to_u16string(arg(args, 0));
        for (auto& [k, sym] : symbol_registry())
            if (k == key) return Value(sym);
        auto* sym = new Symbol(key);  // registered symbols live for ever
        symbol_registry().push_back({key, sym});
        return Value(sym);
    });
    define_method(ctor, u"keyFor", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        if (!arg(args, 0).is_symbol()) throw_type_error(to_utf8(to_u16string(arg(args, 0))) + " is not a symbol");
        for (auto& [k, sym] : symbol_registry())
            if (sym == arg(args, 0).as_symbol()) return Value(make_string(k));
        return Value();
    });
    auto this_symbol = [](Value self) -> Symbol* {
        return this_primitive(self, ObjectKind::Symbol, Value::Type::Symbol, "Symbol").as_symbol();
    };
    define_method(proto, u"toString", 0, [this_symbol](NativeFunction&, Value self, Args, Object*) -> Value {
        Symbol* sym = this_symbol(self);
        return Value(make_string(u"Symbol(" + sym->description.value_or(u"") + u")"));
    });
    define_method(proto, u"valueOf", 0, [this_symbol](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(this_symbol(self));
    });
    define_getter(proto, u"description", [this_symbol](NativeFunction&, Value self, Args, Object*) -> Value {
        Symbol* sym = this_symbol(self);
        return sym->description ? Value(make_string(*sym->description)) : Value();
    });
    NativeFunction* to_prim = make_function(u"[Symbol.toPrimitive]", 1, [this_symbol](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(this_symbol(self));
    });
    proto->define(s.to_primitive, Value(to_prim), kConfigurable);
    proto->define(s.to_string_tag, Value(make_string("Symbol")), kConfigurable);
    r->global_object->define(u"Symbol", Value(ctor));
}

void install_errors(Realm* r) {
    Object* error_proto = nullptr;
    NativeFunction* error_ctor = nullptr;
    std::pair<ErrorType, const char16_t*> types[] = {
        {ErrorType::Error, u"Error"},           {ErrorType::TypeError, u"TypeError"},
        {ErrorType::RangeError, u"RangeError"}, {ErrorType::SyntaxError, u"SyntaxError"},
        {ErrorType::ReferenceError, u"ReferenceError"}, {ErrorType::EvalError, u"EvalError"},
        {ErrorType::URIError, u"URIError"},     {ErrorType::AggregateError, u"AggregateError"}};
    for (auto [type, name] : types) {
        bool base = type == ErrorType::Error;
        bool aggregate = type == ErrorType::AggregateError;
        Object* proto = make_object(base ? r->object_prototype : error_proto);
        r->error_prototypes[type] = proto;
        ErrorType t = type;
        NativeFunction* ctor = make_function(name, aggregate ? 2 : 1,
            [t, aggregate](NativeFunction& self, Value, Args args, Object* new_target) -> Value {
                Object* nt = new_target ? new_target : &self;
                Object* proto = get_prototype_from_constructor(nt, &Realm::object_prototype);
                Value message = arg(args, aggregate ? 1 : 0), options = arg(args, aggregate ? 2 : 1);
                Object* e = make_error(t, message.is_undefined() ? u"" : to_u16string(message));
                e->set_prototype_of(proto);
                if (options.is_object() && options.as_object()->has_property(u"cause"))
                    e->define(u"cause", options.as_object()->get(u"cause"));
                if (aggregate) e->define(u"errors", Value(make_array(iterate_to_list(arg(args, 0)))));
                // The stack names the type as the prototype now has it.
                Value n = e->get(u"name");
                std::u16string stack = to_u16string(n);
                if (!message.is_undefined()) stack += u": " + to_u16string(message);
                for (const SourcePosition& p : current_stack())
                    stack += u"\n    at " + (p.function.empty() ? u"" : p.function + u" (") + p.url + u":" +
                             number_to_string(p.line) + u":" + number_to_string(p.column) + (p.function.empty() ? u"" : u")");
                e->define(u"stack", Value(make_string(stack)));
                return Value(e);
            }, true, base ? nullptr : error_ctor);
        ctor->define(u"prototype", Value(proto), 0);
        proto->define(u"constructor", Value(ctor));
        proto->define(u"name", Value(make_string(std::u16string(name))));
        proto->define(u"message", Value(make_string("")));
        r->error_constructors[type] = ctor;
        if (base) {
            error_proto = proto;
            error_ctor = ctor;
            define_method(proto, u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
                if (!self.is_object()) throw_type_error("Error.prototype.toString called on non-object");
                Value n = self.as_object()->get(u"name"), m = self.as_object()->get(u"message");
                std::u16string name = n.is_undefined() ? u"Error" : to_u16string(n);
                std::u16string message = m.is_undefined() ? u"" : to_u16string(m);
                if (name.empty()) return Value(make_string(message));
                if (message.empty()) return Value(make_string(name));
                return Value(make_string(name + u": " + message));
            });
        }
        r->global_object->define(PropertyKey(name), Value(ctor));
    }
}

// The URI functions (19.2.6).
const char* kUriReserved = ";/?:@&=+$,";
const char* kUriUnescaped = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.!~*'()";

std::u16string uri_encode(const std::u16string& s, const std::string& unescaped) {
    std::u16string out;
    for (size_t i = 0; i < s.size(); i++) {
        char16_t c = s[i];
        if (c < 0x80 && unescaped.find(static_cast<char>(c)) != std::string::npos) {
            out += c;
            continue;
        }
        char32_t cp = c;
        if (c >= 0xDC00 && c <= 0xDFFF) throw_error(ErrorType::URIError, u"URI malformed");
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 >= s.size() || s[i + 1] < 0xDC00 || s[i + 1] > 0xDFFF) throw_error(ErrorType::URIError, u"URI malformed");
            cp = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        }
        std::string bytes = to_utf8(std::u16string(1, c) + (cp >= 0x10000 ? std::u16string(1, s[i]) : u""));
        static const char hex[] = "0123456789ABCDEF";
        for (unsigned char b : bytes) {
            out += u'%';
            out += static_cast<char16_t>(hex[b >> 4]);
            out += static_cast<char16_t>(hex[b & 15]);
        }
    }
    return out;
}

std::u16string uri_decode(const std::u16string& s, const std::string& reserved) {
    auto hex = [](char16_t c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f') return (c | 0x20) - 'a' + 10;
        return -1;
    };
    // The byte a %XX at k stands for.
    auto byte_at = [&](size_t k) -> int {
        if (k + 2 >= s.size() || s[k] != '%') throw_error(ErrorType::URIError, u"URI malformed");
        int a = hex(s[k + 1]), b = hex(s[k + 2]);
        if (a < 0 || b < 0) throw_error(ErrorType::URIError, u"URI malformed");
        return a * 16 + b;
    };
    std::u16string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '%') {
            out += s[i];
            continue;
        }
        int b = byte_at(i);
        if (b < 0x80) {
            if (reserved.find(static_cast<char>(b)) != std::string::npos) out += s.substr(i, 3);
            else out += static_cast<char16_t>(b);
            i += 2;
            continue;
        }
        int n = (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
        if (!n) throw_error(ErrorType::URIError, u"URI malformed");
        std::string bytes(1, static_cast<char>(b));
        size_t k = i + 3;
        for (int j = 1; j < n; j++, k += 3) {
            int c = byte_at(k);
            if ((c >> 6) != 2) throw_error(ErrorType::URIError, u"URI malformed");
            bytes += static_cast<char>(c);
        }
        std::u16string decoded = to_u16(bytes);
        if (decoded.find(u'�') != std::u16string::npos) throw_error(ErrorType::URIError, u"URI malformed");
        out += decoded;
        i = k - 1;
    }
    return out;
}

void install_globals(Realm* r) {
    Object* g = r->global_object;
    g->define(u"globalThis", Value(g));
    g->define(u"NaN", Value(NAN), 0);
    g->define(u"Infinity", Value(INFINITY), 0);
    g->define(u"undefined", Value(), 0);
    define_method(g, u"parseInt", 2, [](NativeFunction&, Value, Args args, Object*) -> Value { return parse_int(arg(args, 0), arg(args, 1)); });
    define_method(g, u"parseFloat", 1, [](NativeFunction&, Value, Args args, Object*) -> Value { return parse_float(arg(args, 0)); });
    define_method(g, u"isNaN", 1, [](NativeFunction&, Value, Args args, Object*) -> Value { return Value(std::isnan(to_number(arg(args, 0)))); });
    define_method(g, u"isFinite", 1, [](NativeFunction&, Value, Args args, Object*) -> Value { return Value(std::isfinite(to_number(arg(args, 0)))); });
    define_method(g, u"encodeURIComponent", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(make_string(uri_encode(to_u16string(arg(args, 0)), kUriUnescaped)));
    });
    define_method(g, u"encodeURI", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(make_string(uri_encode(to_u16string(arg(args, 0)), std::string(kUriUnescaped) + kUriReserved + "#")));
    });
    define_method(g, u"decodeURIComponent", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(make_string(uri_decode(to_u16string(arg(args, 0)), "")));
    });
    define_method(g, u"decodeURI", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        return Value(make_string(uri_decode(to_u16string(arg(args, 0)), std::string(kUriReserved) + "#")));
    });
    // Indirect eval: the text as a script of its own, in the global scope.
    define_method(g, u"eval", 1, [](NativeFunction&, Value, Args args, Object*) -> Value {
        if (!arg(args, 0).is_string()) return arg(args, 0);
        try {
            std::shared_ptr<const Program> p = parse_script(arg(args, 0).as_string()->text, u"eval");
            return run_script(p);
        } catch (const SyntaxError& e) {
            throw_syntax_error(e.what());
        }
    });
}

// %IteratorPrototype%, %AsyncIteratorPrototype%, and the generators'.
void install_iteration(Realm* r) {
    Object* iterator = make_object();
    r->iterator_prototype = iterator;
    define_method(iterator, symbols().iterator, 0, [](NativeFunction&, Value self, Args, Object*) { return self; });
    Object* async_iterator = make_object();
    r->async_iterator_prototype = async_iterator;
    define_method(async_iterator, symbols().async_iterator, 0, [](NativeFunction&, Value self, Args, Object*) { return self; });

    // Generators (27.3 to 27.5).
    Object* gen_fn_proto = make_object(r->function_prototype);
    r->generator_function_prototype = gen_fn_proto;
    Object* gen_proto = make_object(iterator);
    r->generator_prototype = gen_proto;
    gen_fn_proto->define(u"prototype", Value(gen_proto), kConfigurable);
    gen_proto->define(u"constructor", Value(gen_fn_proto), kConfigurable);
    gen_fn_proto->define(symbols().to_string_tag, Value(make_string("GeneratorFunction")), kConfigurable);
    gen_proto->define(symbols().to_string_tag, Value(make_string("Generator")), kConfigurable);
    define_method(gen_proto, u"next", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return generator_resume(self, arg(args, 0), Resumption::Next);
    });
    define_method(gen_proto, u"return", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return generator_resume(self, arg(args, 0), Resumption::Return);
    });
    define_method(gen_proto, u"throw", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return generator_resume(self, arg(args, 0), Resumption::Throw);
    });

    Object* async_fn_proto = make_object(r->function_prototype);
    r->async_function_prototype = async_fn_proto;
    async_fn_proto->define(symbols().to_string_tag, Value(make_string("AsyncFunction")), kConfigurable);

    Object* async_gen_fn_proto = make_object(r->function_prototype);
    r->async_generator_function_prototype = async_gen_fn_proto;
    Object* async_gen_proto = make_object(async_iterator);
    r->async_generator_prototype = async_gen_proto;
    async_gen_fn_proto->define(u"prototype", Value(async_gen_proto), kConfigurable);
    async_gen_proto->define(u"constructor", Value(async_gen_fn_proto), kConfigurable);
    async_gen_fn_proto->define(symbols().to_string_tag, Value(make_string("AsyncGeneratorFunction")), kConfigurable);
    async_gen_proto->define(symbols().to_string_tag, Value(make_string("AsyncGenerator")), kConfigurable);
    define_method(async_gen_proto, u"next", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return async_generator_enqueue(self, arg(args, 0), Resumption::Next);
    });
    define_method(async_gen_proto, u"return", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return async_generator_enqueue(self, arg(args, 0), Resumption::Return);
    });
    define_method(async_gen_proto, u"throw", 1, [](NativeFunction&, Value self, Args args, Object*) {
        return async_generator_enqueue(self, arg(args, 0), Resumption::Throw);
    });

    // %AsyncFromSyncIteratorPrototype% (27.1.6).
    Object* from_sync = make_object(async_iterator);
    r->async_from_sync_iterator_prototype = from_sync;
    auto step = [](const char16_t* method) {
        return [method](NativeFunction&, Value self, Args args, Object*) -> Value {
            auto* o = static_cast<SlotObject*>(self.as_object());
            PromiseCapability cap = new_promise_capability(Value(current_realm()->promise_constructor));
            try {
                Value iterator = o->slots[0];
                Value result;
                std::u16string name = method;
                if (name == u"next") {
                    result = call(o->slots[1], iterator, args.size() ? args.subspan(0, 1) : Args());
                } else {
                    Value m = get_method(iterator, PropertyKey(method));
                    if (m.is_undefined()) {
                        if (name == u"return") {
                            Value done(create_iter_result(arg(args, 0), true));
                            call(cap.resolve, Value(), Args(&done, 1));
                            return Value(cap.promise);
                        }
                        Value error(make_error(ErrorType::TypeError, u"The iterator does not provide a 'throw' method"));
                        call(cap.reject, Value(), Args(&error, 1));
                        return Value(cap.promise);
                    }
                    result = call(m, iterator, args.size() ? args.subspan(0, 1) : Args());
                }
                if (!result.is_object()) throw_type_error("iterator result is not an object");
                bool done = to_boolean(result.as_object()->get(u"done"));
                Value value = result.as_object()->get(u"value");
                Object* p = promise_resolve(current_realm()->promise_constructor, value);
                NativeFunction* unwrap = make_function(u"", 1, [](NativeFunction& f, Value, Args a, Object*) -> Value {
                    return Value(create_iter_result(arg(a, 0), f.slots[0].as_boolean()));
                });
                unwrap->slots.push_back(Value(done));
                perform_promise_then(p, Value(unwrap), Value(), &cap);
            } catch (const ThrowCompletion& e) {
                call(cap.reject, Value(), Args(&e.value, 1));
            }
            return Value(cap.promise);
        };
    };
    define_method(from_sync, u"next", 1, step(u"next"));
    define_method(from_sync, u"return", 1, step(u"return"));
    define_method(from_sync, u"throw", 1, step(u"throw"));
}

}  // namespace

Object* make_async_from_sync_iterator(const IteratorRecord& sync) {
    auto* o = heap().make<SlotObject>(current_realm()->async_from_sync_iterator_prototype, ObjectKind::AsyncFromSyncIterator);
    o->slots = {Value(sync.iterator), sync.next_method};
    return o;
}

Realm* create_realm(const std::function<Object*(Realm*)>& make_global) {
    auto* r = heap().make<Realm>();
    set_current_realm(r);
    // Object.prototype and Function.prototype come first: everything
    // else is made from them.
    r->object_prototype = heap().make<Object>(nullptr);
    r->function_prototype = heap().make<NativeFunction>(r, r->object_prototype,
        [](NativeFunction&, Value, Args, Object*) { return Value(); }, false);
    r->function_prototype->define(u"length", Value(0), kConfigurable);
    r->function_prototype->define(u"name", Value(make_string("")), kConfigurable);
    r->global_object = make_global ? make_global(r) : heap().make<Object>(r->object_prototype);
    r->global_env = heap().make<GlobalEnvironment>(r->global_object, r->global_object);
    install_builtins(r);
    return r;
}

void install_builtins(Realm* r) {
    r->throw_type_error = make_function(u"", 0, [](NativeFunction&, Value, Args, Object*) -> Value {
        throw_type_error("'caller', 'callee', and 'arguments' properties may not be accessed on strict mode functions or the arguments objects for calls to them");
    });
    r->throw_type_error->prevent_extensions();
    install_object(r);
    install_function(r);
    install_iteration(r);
    install_errors(r);
    install_globals(r);
    install_boolean(r);
    install_symbol(r);
    install_number_and_math(r);
    install_string(r);
    install_array(r);
    install_collections(r);
    install_promise(r);
    install_json(r);
    install_regexp(r);
    install_date(r);
    install_intl(r);
}

}  // namespace js
