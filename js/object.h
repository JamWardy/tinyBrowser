#pragma once

// Objects (section 10): ordinary objects' internal methods, and the
// exotic ones: arrays, strings, arguments, bound and built-in functions.

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "js/value.h"

namespace js {

class Realm;

// A property's attributes, as bits.
enum Attribute : uint8_t { kWritable = 1, kEnumerable = 2, kConfigurable = 4, kDefaultAttributes = 7 };

struct Property {
    Value value;
    Value getter, setter;  // undefined or a function, for an accessor
    bool accessor = false;
    uint8_t attributes = kDefaultAttributes;
    bool writable() const { return attributes & kWritable; }
    bool enumerable() const { return attributes & kEnumerable; }
    bool configurable() const { return attributes & kConfigurable; }
};

// A Property Descriptor (section 6.2.6), each field present or not.
struct Descriptor {
    std::optional<Value> value, get, set;
    std::optional<bool> writable, enumerable, configurable;
    bool is_accessor() const { return get || set; }
    bool is_data() const { return value || writable; }
    static Descriptor data(Value v, uint8_t attributes = kDefaultAttributes) {
        Descriptor d;
        d.value = v;
        d.writable = attributes & kWritable;
        d.enumerable = attributes & kEnumerable;
        d.configurable = attributes & kConfigurable;
        return d;
    }
};

// An object's own properties, in the order they were added.
class PropertyMap {
public:
    Property* find(const PropertyKey& key);
    void put(const PropertyKey& key, Property property);
    bool remove(const PropertyKey& key);
    const std::vector<std::pair<PropertyKey, Property>>& entries() const { return entries_; }
    void trace(Tracer& t) const;

private:
    void reindex();
    std::vector<std::pair<PropertyKey, Property>> entries_;
    std::unordered_map<PropertyKey, size_t, PropertyKeyHash> index_;
};

using Args = std::span<const Value>;
inline Value arg(Args args, size_t i) { return i < args.size() ? args[i] : Value(); }

class PrivateName;

struct PrivateElement {
    PrivateName* name;
    enum class Kind { Field, Method, Accessor } kind;
    Value value;            // a field's value, or a method
    Value getter, setter;
};

// What kind of object it is, for the built-ins' brand checks
// ("internal slots").
enum class ObjectKind {
    Ordinary, Array, Function, Error, Boolean, Number, String, Symbol, Date, RegExp, Map, Set, WeakMap,
    WeakSet, Promise, Generator, AsyncGenerator, Arguments, ArrayIterator, MapIterator, SetIterator,
    StringIterator, RegExpStringIterator, ForInIterator, AsyncFromSyncIterator, ModuleNamespace, Host,
    DateTimeFormat,
};

class Object : public Cell {
public:
    explicit Object(Object* prototype) : prototype(prototype) {}

    Object* prototype;
    bool extensible = true;
    PropertyMap properties;
    std::vector<PrivateElement> private_elements;
    // A primitive's wrapper (Boolean, Number, String, Symbol objects),
    // or a Date's time value, as their internal slots.
    Value primitive;

    virtual ObjectKind kind() const { return ObjectKind::Ordinary; }

    // The internal methods.
    virtual Object* get_prototype_of() { return prototype; }
    virtual bool set_prototype_of(Object* proto);
    virtual bool is_extensible() { return extensible; }
    virtual bool prevent_extensions() {
        extensible = false;
        return true;
    }
    virtual std::optional<Descriptor> get_own_property(const PropertyKey& key);
    virtual bool define_own_property(const PropertyKey& key, const Descriptor& desc);
    virtual bool has_property(const PropertyKey& key);
    virtual Value get(const PropertyKey& key, Value receiver);
    virtual bool set(const PropertyKey& key, Value value, Value receiver);
    virtual bool delete_property(const PropertyKey& key);
    virtual std::vector<PropertyKey> own_property_keys();

    virtual bool is_callable() const { return false; }
    virtual bool is_constructor() const { return false; }
    virtual Value call(Value this_value, Args args);
    virtual Value construct(Args args, Object* new_target);

    void trace(Tracer& t) override;

    // For building the built-ins: data properties, writable and
    // configurable but not enumerable, as built-in methods are.
    void define(const PropertyKey& key, Value value, uint8_t attributes = kWritable | kConfigurable);
    void define_accessor(const PropertyKey& key, Value getter, Value setter, uint8_t attributes = kConfigurable);

    // Convenience: Get with this object as the receiver.
    Value get(const PropertyKey& key) { return get(key, Value(this)); }

protected:
    // The ordinary versions, which exotic objects fall back on.
    std::optional<Descriptor> ordinary_get_own_property(const PropertyKey& key);
    bool ordinary_define_own_property(const PropertyKey& key, const Descriptor& desc);
    std::vector<PropertyKey> ordinary_own_property_keys();
};

// ValidateAndApplyPropertyDescriptor (10.1.6.3).
bool validate_and_apply(Object* o, const PropertyKey& key, bool extensible, const Descriptor& desc,
                        const std::optional<Descriptor>& current);

// Arrays (10.4.2): elements in a vector while dense, else ordinary
// properties.
// A private name (#x), one per class evaluation. An object only so a
// register can hold it; scripts never see one.
class PrivateName : public Object {
public:
    explicit PrivateName(std::u16string d) : Object(nullptr), description(std::move(d)) {}
    std::u16string description;
};

class ArrayObject : public Object {
public:
    explicit ArrayObject(Object* prototype) : Object(prototype) {}
    ObjectKind kind() const override { return ObjectKind::Array; }

    std::vector<Value> elements;  // Empty for holes, while dense
    bool dense = true;
    uint32_t length = 0;
    bool length_writable = true;

    std::optional<Descriptor> get_own_property(const PropertyKey& key) override;
    bool define_own_property(const PropertyKey& key, const Descriptor& desc) override;
    bool delete_property(const PropertyKey& key) override;
    std::vector<PropertyKey> own_property_keys() override;
    Value get(const PropertyKey& key, Value receiver) override;
    bool set(const PropertyKey& key, Value value, Value receiver) override;
    void trace(Tracer& t) override;

    void push(Value v);

private:
    bool set_length(const Descriptor& desc);
    void make_sparse();
};

// String objects (10.4.3): their characters as read-only indexes.
class StringObject : public Object {
public:
    StringObject(Object* prototype, String* s);
    ObjectKind kind() const override { return ObjectKind::String; }
    std::optional<Descriptor> get_own_property(const PropertyKey& key) override;
    bool define_own_property(const PropertyKey& key, const Descriptor& desc) override;
    std::vector<PropertyKey> own_property_keys() override;
};

class FunctionObject : public Object {
public:
    FunctionObject(Object* prototype, Realm* realm) : Object(prototype), realm(realm) {}
    ObjectKind kind() const override { return ObjectKind::Function; }
    bool is_callable() const override { return true; }
    Realm* realm;
    void trace(Tracer& t) override;
};

// A built-in function written in C++. new_target is null for a call.
class NativeFunction : public FunctionObject {
public:
    using Behaviour = std::function<Value(NativeFunction& self, Value this_value, Args args, Object* new_target)>;
    NativeFunction(Realm* realm, Object* prototype, Behaviour behaviour, bool constructor)
        : FunctionObject(prototype, realm), behaviour(std::move(behaviour)), constructor(constructor) {}

    Behaviour behaviour;
    bool constructor;
    // Values it closes over, which the collector must see.
    std::vector<Value> slots;
    Cell* keep_alive = nullptr;

    bool is_constructor() const override { return constructor; }
    Value call(Value this_value, Args args) override;
    Value construct(Args args, Object* new_target) override;
    void trace(Tracer& t) override;
};

class BoundFunction : public FunctionObject {
public:
    BoundFunction(Realm* realm, Object* prototype, Object* target, Value bound_this, std::vector<Value> bound_args)
        : FunctionObject(prototype, realm), target(target), bound_this(bound_this), bound_args(std::move(bound_args)) {}
    Object* target;
    Value bound_this;
    std::vector<Value> bound_args;
    bool is_constructor() const override { return target->is_constructor(); }
    Value call(Value this_value, Args args) override;
    Value construct(Args args, Object* new_target) override;
    void trace(Tracer& t) override;
};

// An object with a kind and nothing else special: errors, booleans,
// dates, iterators and the like, their slots in `primitive` and `slots`.
class SlotObject : public Object {
public:
    SlotObject(Object* prototype, ObjectKind k) : Object(prototype), kind_(k) {}
    ObjectKind kind() const override { return kind_; }
    std::vector<Value> slots;
    void trace(Tracer& t) override;

private:
    ObjectKind kind_;
};

inline Value::Value(Object* o) : type_(o ? Type::Object : Type::Null), cell_(o) {}
inline Object* Value::as_object() const { return static_cast<Object*>(cell_); }

}  // namespace js
