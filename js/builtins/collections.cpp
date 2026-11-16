// Map, Set, WeakMap and WeakSet (section 24), keyed by SameValueZero.

#include <cmath>
#include <unordered_map>

#include "js/builtins/internal.h"

namespace js {

namespace {

// Keys hashed so SameValueZero-equal values match: strings by content,
// numbers by value with -0 as +0, everything else by identity.
struct KeyHash {
    size_t operator()(const Value& v) const {
        switch (v.type()) {
        case Value::Type::String: return std::hash<std::u16string>()(v.as_string()->text);
        case Value::Type::Number: {
            double n = v.as_number();
            if (n == 0) n = 0;
            if (std::isnan(n)) return 0x7FF8;
            return std::hash<double>()(n);
        }
        case Value::Type::Boolean: return v.as_boolean() ? 1 : 2;
        default: return std::hash<const void*>()(v.cell()) ^ static_cast<size_t>(v.type());
        }
    }
};
struct KeyEqual {
    bool operator()(const Value& a, const Value& b) const { return same_value_zero(a, b); }
};

// Entries in insertion order; deleted ones become holes so iterators
// carry on past them, as the spec's lists of records do.
class Collection : public Object {
public:
    Collection(Object* prototype, ObjectKind kind) : Object(prototype), kind_(kind) {}
    ObjectKind kind() const override { return kind_; }
    struct Entry {
        Value key, value;
        bool deleted = false;
    };
    std::vector<Entry> entries;
    std::unordered_map<Value, size_t, KeyHash, KeyEqual> index;
    size_t live = 0;

    Entry* find(Value key) {
        auto it = index.find(normalise(key));
        return it == index.end() ? nullptr : &entries[it->second];
    }
    void put(Value key, Value value) {
        key = normalise(key);
        if (Entry* e = find(key)) {
            e->value = value;
            return;
        }
        index[key] = entries.size();
        entries.push_back({key, value, false});
        live++;
    }
    bool remove(Value key) {
        auto it = index.find(normalise(key));
        if (it == index.end()) return false;
        entries[it->second] = {Value(), Value(), true};
        index.erase(it);
        live--;
        return true;
    }
    void clear() {
        for (auto& e : entries) e = {Value(), Value(), true};
        index.clear();
        live = 0;
    }
    static Value normalise(Value k) { return k.is_number() && k.as_number() == 0 ? Value(0.0) : k; }
    void trace(Tracer& t) override {
        Object::trace(t);
        for (const auto& e : entries) {
            t.mark(e.key);
            t.mark(e.value);
        }
    }

private:
    ObjectKind kind_;
};

Collection* this_collection(Value self, ObjectKind kind, const char* what) {
    auto* c = self.is_object() ? dynamic_cast<Collection*>(self.as_object()) : nullptr;
    if (!c || c->kind() != kind) throw_type_error(std::string("Method ") + what + " called on incompatible receiver");
    return c;
}

bool can_be_held_weakly(Value v) { return v.is_object() || (v.is_symbol()); }

// Map and Set iterators: the collection, the next index, the kind.
Object* make_collection_iterator(Object* proto, ObjectKind kind, Collection* c, int what) {
    auto* it = heap().make<SlotObject>(proto, kind);
    it->slots = {Value(c), Value(0), Value(what)};
    return it;
}

Value collection_iterator_next(Value self, ObjectKind kind) {
    auto* it = self.is_object() ? dynamic_cast<SlotObject*>(self.as_object()) : nullptr;
    if (!it || it->kind() != kind) throw_type_error("next method called on incompatible receiver");
    if (it->slots[0].is_undefined()) return Value(create_iter_result(Value(), true));
    auto* c = static_cast<Collection*>(it->slots[0].as_object());
    size_t i = static_cast<size_t>(it->slots[1].as_number());
    while (i < c->entries.size() && c->entries[i].deleted) i++;
    if (i >= c->entries.size()) {
        it->slots[0] = Value();
        return Value(create_iter_result(Value(), true));
    }
    it->slots[1] = Value(static_cast<double>(i + 1));
    int what = static_cast<int>(it->slots[2].as_number());
    const auto& e = c->entries[i];
    if (what == 0) return Value(create_iter_result(e.key, false));
    if (what == 1) return Value(create_iter_result(e.value, false));
    ValueList pair{e.key, e.value};
    return Value(create_iter_result(Value(make_array(pair)), false));
}

// Fills a new collection from an iterable through its adder method.
void add_entries(Object* target, Value iterable, bool pairs) {
    if (iterable.is_nullish()) return;
    Value adder = target->get(pairs ? u"set" : u"add");
    if (!is_callable(adder)) throw_type_error("adder is not a function");
    IteratorRecord it = get_iterator(iterable);
    while (auto next = iterator_step_value(it)) {
        try {
            if (pairs) {
                if (!next->is_object()) throw_type_error("Iterator value " + to_utf8(to_u16string(*next)) + " is not an entry object");
                ValueList kv{get_v(*next, PropertyKey(0u)), get_v(*next, PropertyKey(1u))};
                call(adder, Value(target), kv);
            } else {
                call(adder, Value(target), Args(&*next, 1));
            }
        } catch (const ThrowCompletion&) {
            iterator_close_on_throw(it);
            throw;
        }
    }
}

}  // namespace

void install_collections(Realm* r) {
    // Map (24.1).
    Object* map_proto = make_object();
    r->map_prototype = map_proto;
    NativeFunction* map_ctor = make_class(r, u"Map", 0, map_proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) throw_type_error("Constructor Map requires 'new'");
        auto* m = heap().make<Collection>(get_prototype_from_constructor(new_target, &Realm::map_prototype), ObjectKind::Map);
        add_entries(m, arg(a, 0), true);
        return Value(m);
    });
    define_method(map_ctor, u"groupBy", 2, [](NativeFunction&, Value, Args a, Object*) -> Value {
        auto* m = heap().make<Collection>(current_realm()->map_prototype, ObjectKind::Map);
        IteratorRecord it = get_iterator(arg(a, 0));
        double k = 0;
        while (auto v = iterator_step_value(it)) {
            ValueList args{*v, Value(k++)};
            Value key = call(arg(a, 1), Value(), args);
            Collection::Entry* e = m->find(key);
            if (!e) {
                m->put(key, Value(make_array()));
                e = m->find(key);
            }
            static_cast<ArrayObject*>(e->value.as_object())->push(*v);
        }
        return Value(m);
    });
    auto map_method = [&](const char16_t* name, int length, NativeFunction::Behaviour b) { define_method(map_proto, PropertyKey(name), length, std::move(b)); };
    map_method(u"get", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        auto* e = this_collection(self, ObjectKind::Map, "Map.prototype.get")->find(arg(a, 0));
        return e ? e->value : Value();
    });
    map_method(u"set", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        this_collection(self, ObjectKind::Map, "Map.prototype.set")->put(arg(a, 0), arg(a, 1));
        return self;
    });
    map_method(u"has", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::Map, "Map.prototype.has")->find(arg(a, 0)) != nullptr);
    });
    map_method(u"delete", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::Map, "Map.prototype.delete")->remove(arg(a, 0)));
    });
    map_method(u"clear", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        this_collection(self, ObjectKind::Map, "Map.prototype.clear")->clear();
        return Value();
    });
    map_method(u"forEach", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Collection* c = this_collection(self, ObjectKind::Map, "Map.prototype.forEach");
        if (!is_callable(arg(a, 0))) throw_type_error("callback is not a function");
        for (size_t i = 0; i < c->entries.size(); i++) {
            if (c->entries[i].deleted) continue;
            ValueList args{c->entries[i].value, c->entries[i].key, self};
            call(arg(a, 0), arg(a, 1), args);
        }
        return Value();
    });
    define_getter(map_proto, u"size", [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(static_cast<double>(this_collection(self, ObjectKind::Map, "get Map.prototype.size")->live));
    });
    Object* map_iter_proto = make_object(r->iterator_prototype);
    r->map_iterator_prototype = map_iter_proto;
    map_iter_proto->define(symbols().to_string_tag, Value(make_string("Map Iterator")), kConfigurable);
    define_method(map_iter_proto, u"next", 0, [](NativeFunction&, Value self, Args, Object*) {
        return collection_iterator_next(self, ObjectKind::MapIterator);
    });
    auto map_iterator = [](int what) {
        return [what](NativeFunction&, Value self, Args, Object*) -> Value {
            Collection* c = this_collection(self, ObjectKind::Map, "Map Iterator");
            return Value(make_collection_iterator(current_realm()->map_iterator_prototype, ObjectKind::MapIterator, c, what));
        };
    };
    map_method(u"keys", 0, map_iterator(0));
    map_method(u"values", 0, map_iterator(1));
    NativeFunction* map_entries = define_method(map_proto, u"entries", 0, map_iterator(2));
    map_proto->define(symbols().iterator, Value(map_entries));
    map_proto->define(symbols().to_string_tag, Value(make_string("Map")), kConfigurable);

    // Set (24.2).
    Object* set_proto = make_object();
    r->set_prototype = set_proto;
    make_class(r, u"Set", 0, set_proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) throw_type_error("Constructor Set requires 'new'");
        auto* s = heap().make<Collection>(get_prototype_from_constructor(new_target, &Realm::set_prototype), ObjectKind::Set);
        add_entries(s, arg(a, 0), false);
        return Value(s);
    });
    auto set_method = [&](const char16_t* name, int length, NativeFunction::Behaviour b) { return define_method(set_proto, PropertyKey(name), length, std::move(b)); };
    set_method(u"add", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Collection* c = this_collection(self, ObjectKind::Set, "Set.prototype.add");
        if (!c->find(arg(a, 0))) c->put(arg(a, 0), arg(a, 0));
        return self;
    });
    set_method(u"has", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::Set, "Set.prototype.has")->find(arg(a, 0)) != nullptr);
    });
    set_method(u"delete", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::Set, "Set.prototype.delete")->remove(arg(a, 0)));
    });
    set_method(u"clear", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        this_collection(self, ObjectKind::Set, "Set.prototype.clear")->clear();
        return Value();
    });
    set_method(u"forEach", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Collection* c = this_collection(self, ObjectKind::Set, "Set.prototype.forEach");
        if (!is_callable(arg(a, 0))) throw_type_error("callback is not a function");
        for (size_t i = 0; i < c->entries.size(); i++) {
            if (c->entries[i].deleted) continue;
            ValueList args{c->entries[i].key, c->entries[i].key, self};
            call(arg(a, 0), arg(a, 1), args);
        }
        return Value();
    });
    define_getter(set_proto, u"size", [](NativeFunction&, Value self, Args, Object*) -> Value {
        return Value(static_cast<double>(this_collection(self, ObjectKind::Set, "get Set.prototype.size")->live));
    });
    Object* set_iter_proto = make_object(r->iterator_prototype);
    r->set_iterator_prototype = set_iter_proto;
    set_iter_proto->define(symbols().to_string_tag, Value(make_string("Set Iterator")), kConfigurable);
    define_method(set_iter_proto, u"next", 0, [](NativeFunction&, Value self, Args, Object*) {
        return collection_iterator_next(self, ObjectKind::SetIterator);
    });
    auto set_iterator = [](int what) {
        return [what](NativeFunction&, Value self, Args, Object*) -> Value {
            Collection* c = this_collection(self, ObjectKind::Set, "Set Iterator");
            return Value(make_collection_iterator(current_realm()->set_iterator_prototype, ObjectKind::SetIterator, c, what));
        };
    };
    NativeFunction* set_values = set_method(u"values", 0, set_iterator(0));
    set_proto->define(u"keys", Value(set_values));
    set_proto->define(symbols().iterator, Value(set_values));
    set_method(u"entries", 0, set_iterator(2));
    set_proto->define(symbols().to_string_tag, Value(make_string("Set")), kConfigurable);

    // WeakMap and WeakSet (24.3, 24.4), holding their keys strongly.
    Object* weakmap_proto = make_object();
    r->weakmap_prototype = weakmap_proto;
    make_class(r, u"WeakMap", 0, weakmap_proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) throw_type_error("Constructor WeakMap requires 'new'");
        auto* m = heap().make<Collection>(get_prototype_from_constructor(new_target, &Realm::weakmap_prototype), ObjectKind::WeakMap);
        add_entries(m, arg(a, 0), true);
        return Value(m);
    });
    define_method(weakmap_proto, u"get", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        auto* e = this_collection(self, ObjectKind::WeakMap, "WeakMap.prototype.get")->find(arg(a, 0));
        return e ? e->value : Value();
    });
    define_method(weakmap_proto, u"set", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Collection* c = this_collection(self, ObjectKind::WeakMap, "WeakMap.prototype.set");
        if (!can_be_held_weakly(arg(a, 0))) throw_type_error("Invalid value used as weak map key");
        c->put(arg(a, 0), arg(a, 1));
        return self;
    });
    define_method(weakmap_proto, u"has", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::WeakMap, "WeakMap.prototype.has")->find(arg(a, 0)) != nullptr);
    });
    define_method(weakmap_proto, u"delete", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::WeakMap, "WeakMap.prototype.delete")->remove(arg(a, 0)));
    });
    weakmap_proto->define(symbols().to_string_tag, Value(make_string("WeakMap")), kConfigurable);
    Object* weakset_proto = make_object();
    r->weakset_prototype = weakset_proto;
    make_class(r, u"WeakSet", 0, weakset_proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) throw_type_error("Constructor WeakSet requires 'new'");
        auto* s = heap().make<Collection>(get_prototype_from_constructor(new_target, &Realm::weakset_prototype), ObjectKind::WeakSet);
        add_entries(s, arg(a, 0), false);
        return Value(s);
    });
    define_method(weakset_proto, u"add", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Collection* c = this_collection(self, ObjectKind::WeakSet, "WeakSet.prototype.add");
        if (!can_be_held_weakly(arg(a, 0))) throw_type_error("Invalid value used in weak set");
        c->put(arg(a, 0), arg(a, 0));
        return self;
    });
    define_method(weakset_proto, u"has", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::WeakSet, "WeakSet.prototype.has")->find(arg(a, 0)) != nullptr);
    });
    define_method(weakset_proto, u"delete", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        return Value(this_collection(self, ObjectKind::WeakSet, "WeakSet.prototype.delete")->remove(arg(a, 0)));
    });
    weakset_proto->define(symbols().to_string_tag, Value(make_string("WeakSet")), kConfigurable);
}

}  // namespace js
