#include "js/object.h"

#include <algorithm>

#include "js/runtime.h"

namespace js {

// ---- PropertyMap ----

Property* PropertyMap::find(const PropertyKey& key) {
    if (entries_.size() <= 8) {
        for (auto& e : entries_)
            if (e.first == key) return &e.second;
        return nullptr;
    }
    auto it = index_.find(key);
    return it == index_.end() ? nullptr : &entries_[it->second].second;
}

void PropertyMap::put(const PropertyKey& key, Property property) {
    if (Property* p = find(key)) {
        *p = std::move(property);
        return;
    }
    entries_.push_back({key, std::move(property)});
    if (entries_.size() == 9) reindex();
    else if (entries_.size() > 9) index_[key] = entries_.size() - 1;
}

bool PropertyMap::remove(const PropertyKey& key) {
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
    if (it == entries_.end()) return false;
    entries_.erase(it);
    reindex();
    return true;
}

void PropertyMap::reindex() {
    index_.clear();
    if (entries_.size() <= 8) return;
    for (size_t i = 0; i < entries_.size(); i++) index_[entries_[i].first] = i;
}

void PropertyMap::trace(Tracer& t) const {
    for (const auto& [key, p] : entries_) {
        t.mark(key.symbol);
        t.mark(p.value);
        t.mark(p.getter);
        t.mark(p.setter);
    }
}

// ---- Ordinary objects (10.1) ----

void Object::trace(Tracer& t) {
    t.mark(prototype);
    properties.trace(t);
    t.mark(primitive);
    for (const auto& e : private_elements) {
        t.mark(e.name);
        t.mark(e.value);
        t.mark(e.getter);
        t.mark(e.setter);
    }
}

bool Object::set_prototype_of(Object* proto) {
    if (proto == prototype) return true;
    if (!is_extensible()) return false;
    // No cycles.
    for (Object* p = proto; p; p = p->prototype)
        if (p == this) return false;
    prototype = proto;
    return true;
}

std::optional<Descriptor> Object::ordinary_get_own_property(const PropertyKey& key) {
    Property* p = properties.find(key);
    if (!p) return std::nullopt;
    Descriptor d;
    if (p->accessor) {
        d.get = p->getter;
        d.set = p->setter;
    } else {
        d.value = p->value;
        d.writable = p->writable();
    }
    d.enumerable = p->enumerable();
    d.configurable = p->configurable();
    return d;
}

std::optional<Descriptor> Object::get_own_property(const PropertyKey& key) { return ordinary_get_own_property(key); }

bool validate_and_apply(Object* o, const PropertyKey& key, bool extensible, const Descriptor& desc,
                        const std::optional<Descriptor>& current) {
    if (!current) {
        if (!extensible) return false;
        if (!o) return true;
        Property p;
        if (desc.is_accessor()) {
            p.accessor = true;
            p.getter = desc.get.value_or(Value());
            p.setter = desc.set.value_or(Value());
            p.attributes = 0;
        } else {
            p.value = desc.value.value_or(Value());
            p.attributes = desc.writable.value_or(false) ? kWritable : 0;
        }
        if (desc.enumerable.value_or(false)) p.attributes |= kEnumerable;
        if (desc.configurable.value_or(false)) p.attributes |= kConfigurable;
        o->properties.put(key, p);
        return true;
    }
    const Descriptor& cur = *current;
    if (!cur.configurable.value_or(false)) {
        if (desc.configurable.value_or(false)) return false;
        if (desc.enumerable && *desc.enumerable != cur.enumerable.value_or(false)) return false;
        bool generic = !desc.is_accessor() && !desc.is_data();
        if (!generic && desc.is_accessor() != cur.is_accessor()) return false;
        if (cur.is_accessor()) {
            if (desc.get && !same_value(*desc.get, cur.get.value_or(Value()))) return false;
            if (desc.set && !same_value(*desc.set, cur.set.value_or(Value()))) return false;
        } else if (!cur.writable.value_or(false)) {
            if (desc.writable.value_or(false)) return false;
            if (desc.value && !same_value(*desc.value, cur.value.value_or(Value()))) return false;
        }
    }
    if (!o) return true;
    Property* existing = o->properties.find(key);
    Property p = existing ? *existing : Property{};
    if (!existing) {
        // An exotic object's own property not kept in the map.
        p.accessor = cur.is_accessor();
        p.value = cur.value.value_or(Value());
        p.getter = cur.get.value_or(Value());
        p.setter = cur.set.value_or(Value());
        p.attributes = (cur.writable.value_or(false) ? kWritable : 0) | (cur.enumerable.value_or(false) ? kEnumerable : 0) |
                       (cur.configurable.value_or(false) ? kConfigurable : 0);
    }
    if (cur.is_accessor() && desc.is_data()) {
        p.accessor = false;
        p.getter = p.setter = Value();
        p.value = Value();
        p.attributes &= ~kWritable;
    } else if (!cur.is_accessor() && desc.is_accessor()) {
        p.accessor = true;
        p.value = Value();
        p.attributes &= ~kWritable;
    }
    if (desc.value) p.value = *desc.value;
    if (desc.get) p.getter = *desc.get;
    if (desc.set) p.setter = *desc.set;
    auto set_bit = [&](const std::optional<bool>& v, uint8_t bit) {
        if (!v) return;
        if (*v) p.attributes |= bit;
        else p.attributes &= ~bit;
    };
    set_bit(desc.writable, kWritable);
    set_bit(desc.enumerable, kEnumerable);
    set_bit(desc.configurable, kConfigurable);
    o->properties.put(key, p);
    return true;
}

bool Object::ordinary_define_own_property(const PropertyKey& key, const Descriptor& desc) {
    std::optional<Descriptor> current = get_own_property(key);
    return validate_and_apply(this, key, is_extensible(), desc, current);
}

bool Object::define_own_property(const PropertyKey& key, const Descriptor& desc) {
    return ordinary_define_own_property(key, desc);
}

bool Object::has_property(const PropertyKey& key) {
    if (get_own_property(key)) return true;
    Object* parent = get_prototype_of();
    return parent && parent->has_property(key);
}

Value Object::get(const PropertyKey& key, Value receiver) {
    // The common case, an own data property, without a descriptor.
    if (Property* p = properties.find(key); p && kind() != ObjectKind::Host) {
        if (!p->accessor) return p->value;
        if (p->getter.is_undefined()) return Value();
        return js::call(p->getter, receiver);
    }
    std::optional<Descriptor> desc = get_own_property(key);
    if (!desc) {
        Object* parent = get_prototype_of();
        return parent ? parent->get(key, receiver) : Value();
    }
    if (desc->is_data()) return desc->value.value_or(Value());
    Value getter = desc->get.value_or(Value());
    if (getter.is_undefined()) return Value();
    return js::call(getter, receiver);
}

// OrdinarySet and OrdinarySetWithOwnDescriptor (10.1.9).
bool Object::set(const PropertyKey& key, Value value, Value receiver) {
    std::optional<Descriptor> own = get_own_property(key);
    if (!own) {
        if (Object* parent = get_prototype_of()) return parent->set(key, value, receiver);
        own = Descriptor::data(Value(), kDefaultAttributes);
    }
    if (own->is_data()) {
        if (!own->writable.value_or(false)) return false;
        if (!receiver.is_object()) return false;
        Object* r = receiver.as_object();
        std::optional<Descriptor> existing = r->get_own_property(key);
        if (existing) {
            if (existing->is_accessor() || !existing->writable.value_or(false)) return false;
            Descriptor d;
            d.value = value;
            return r->define_own_property(key, d);
        }
        return r->define_own_property(key, Descriptor::data(value));
    }
    Value setter = own->set.value_or(Value());
    if (setter.is_undefined()) return false;
    js::call(setter, receiver, Args(&value, 1));
    return true;
}

bool Object::delete_property(const PropertyKey& key) {
    std::optional<Descriptor> desc = get_own_property(key);
    if (!desc) return true;
    if (desc->configurable.value_or(false)) {
        properties.remove(key);
        return true;
    }
    return false;
}

std::vector<PropertyKey> Object::ordinary_own_property_keys() {
    std::vector<std::pair<uint32_t, PropertyKey>> indexes;
    std::vector<PropertyKey> strings, syms;
    for (const auto& [key, p] : properties.entries()) {
        if (key.is_symbol()) syms.push_back(key);
        else if (auto i = key.array_index()) indexes.push_back({*i, key});
        else strings.push_back(key);
    }
    std::sort(indexes.begin(), indexes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<PropertyKey> out;
    for (auto& i : indexes) out.push_back(std::move(i.second));
    for (auto& s : strings) out.push_back(std::move(s));
    for (auto& s : syms) out.push_back(std::move(s));
    return out;
}

std::vector<PropertyKey> Object::own_property_keys() { return ordinary_own_property_keys(); }

Value Object::call(Value, Args) { throw_type_error("object is not a function"); }
Value Object::construct(Args, Object*) { throw_type_error("object is not a constructor"); }

void Object::define(const PropertyKey& key, Value value, uint8_t attributes) {
    Property p;
    p.value = value;
    p.attributes = attributes;
    properties.put(key, p);
}

void Object::define_accessor(const PropertyKey& key, Value getter, Value setter, uint8_t attributes) {
    Property p;
    p.accessor = true;
    p.getter = getter;
    p.setter = setter;
    p.attributes = attributes & ~kWritable;
    properties.put(key, p);
}

// ---- Arrays (10.4.2) ----

void ArrayObject::trace(Tracer& t) {
    Object::trace(t);
    for (const Value& v : elements) t.mark(v);
}

void ArrayObject::make_sparse() {
    if (!dense) return;
    dense = false;
    for (uint32_t i = 0; i < elements.size(); i++)
        if (!elements[i].is_empty()) properties.put(PropertyKey(i), Property{elements[i], {}, {}, false, kDefaultAttributes});
    elements.clear();
}

void ArrayObject::push(Value v) {
    if (dense && elements.size() == length) {
        elements.push_back(v);
        length++;
        return;
    }
    define_own_property(PropertyKey(length), Descriptor::data(v));
}

std::optional<Descriptor> ArrayObject::get_own_property(const PropertyKey& key) {
    if (!key.is_symbol()) {
        if (dense) {
            if (auto i = key.array_index()) {
                if (*i < elements.size() && !elements[*i].is_empty()) return Descriptor::data(elements[*i]);
                return std::nullopt;
            }
        }
        if (key.string == u"length") {
            Descriptor d;
            d.value = Value(static_cast<double>(length));
            d.writable = length_writable;
            d.enumerable = false;
            d.configurable = false;
            return d;
        }
    }
    return ordinary_get_own_property(key);
}

Value ArrayObject::get(const PropertyKey& key, Value receiver) {
    if (dense && !key.is_symbol())
        if (auto i = key.array_index(); i && *i < elements.size() && !elements[*i].is_empty()) return elements[*i];
    return Object::get(key, receiver);
}

bool ArrayObject::set(const PropertyKey& key, Value value, Value receiver) {
    if (dense && !key.is_symbol() && receiver.is_object() && receiver.as_object() == this)
        if (auto i = key.array_index(); i && *i < elements.size() && !elements[*i].is_empty()) {
            elements[*i] = value;
            return true;
        }
    return Object::set(key, value, receiver);
}

bool ArrayObject::set_length(const Descriptor& desc) {
    if (!desc.value) {
        // Only attributes: length is never enumerable or configurable.
        if (desc.configurable.value_or(false) || desc.enumerable.value_or(false) || desc.is_accessor()) return false;
        if (desc.writable && *desc.writable && !length_writable) return false;
        if (desc.writable && !*desc.writable) length_writable = false;
        return true;
    }
    uint32_t new_length = to_uint32(*desc.value);
    if (static_cast<double>(new_length) != to_number(*desc.value)) throw_range_error("Invalid array length");
    if (desc.configurable.value_or(false) || desc.enumerable.value_or(false) || desc.is_accessor()) return false;
    if (new_length >= length) {
        if (!length_writable && new_length != length) return false;
        if (desc.writable && *desc.writable && !length_writable) return false;
        length = new_length;
        if (desc.writable && !*desc.writable) length_writable = false;
        return true;
    }
    if (!length_writable) return false;
    if (dense) {
        if (elements.size() > new_length) elements.resize(new_length);
        length = new_length;
    } else {
        // Delete from the end, stopping at one that can't be deleted.
        std::vector<uint32_t> indexes;
        for (const auto& [key, p] : properties.entries())
            if (auto i = key.array_index(); i && *i >= new_length) indexes.push_back(*i);
        std::sort(indexes.rbegin(), indexes.rend());
        for (uint32_t i : indexes) {
            Property* p = properties.find(PropertyKey(i));
            if (!p->configurable()) {
                length = i + 1;
                if (desc.writable && !*desc.writable) length_writable = false;
                return false;
            }
            properties.remove(PropertyKey(i));
        }
        length = new_length;
    }
    if (desc.writable && !*desc.writable) length_writable = false;
    return true;
}

bool ArrayObject::define_own_property(const PropertyKey& key, const Descriptor& desc) {
    if (!key.is_symbol() && key.string == u"length") return set_length(desc);
    std::optional<uint32_t> index = key.is_symbol() ? std::nullopt : key.array_index();
    if (!index) return ordinary_define_own_property(key, desc);
    uint32_t i = *index;
    if (i >= length && !length_writable) return false;
    if (dense) {
        bool exists = i < elements.size() && !elements[i].is_empty();
        auto plain = [&](const std::optional<bool>& b) { return b ? *b : exists; };
        bool simple = !desc.is_accessor() && plain(desc.writable) && plain(desc.enumerable) && plain(desc.configurable) &&
                      (desc.value || exists) && i <= elements.size() + 1024;
        if (simple) {
            if (i >= elements.size()) elements.resize(i + 1, Value::empty());
            if (desc.value) elements[i] = *desc.value;
            if (i >= length) length = i + 1;
            return true;
        }
        make_sparse();
    }
    if (!ordinary_define_own_property(key, desc)) return false;
    if (i >= length) length = i + 1;
    return true;
}

bool ArrayObject::delete_property(const PropertyKey& key) {
    if (dense && !key.is_symbol())
        if (auto i = key.array_index()) {
            if (*i < elements.size()) elements[*i] = Value::empty();
            return true;
        }
    if (!key.is_symbol() && key.string == u"length") return false;
    return Object::delete_property(key);
}

std::vector<PropertyKey> ArrayObject::own_property_keys() {
    std::vector<PropertyKey> out;
    if (dense)
        for (uint32_t i = 0; i < elements.size(); i++)
            if (!elements[i].is_empty()) out.push_back(PropertyKey(i));
    std::vector<PropertyKey> rest = ordinary_own_property_keys();
    // Index keys from the map, then length, then the other strings.
    size_t k = 0;
    while (k < rest.size() && !rest[k].is_symbol() && rest[k].array_index()) out.push_back(rest[k++]);
    out.push_back(PropertyKey(u"length"));
    for (; k < rest.size(); k++) out.push_back(rest[k]);
    return out;
}

// ---- Strings (10.4.3) ----

StringObject::StringObject(Object* prototype, String* s) : Object(prototype) {
    primitive = Value(s);
    define(u"length", Value(static_cast<double>(s->text.size())), 0);
}

std::optional<Descriptor> StringObject::get_own_property(const PropertyKey& key) {
    if (auto own = ordinary_get_own_property(key)) return own;
    if (key.is_symbol()) return std::nullopt;
    auto i = key.array_index();
    const std::u16string& text = primitive.as_string()->text;
    if (!i || *i >= text.size()) return std::nullopt;
    return Descriptor::data(Value(make_string(std::u16string(1, text[*i]))), kEnumerable);
}

bool StringObject::define_own_property(const PropertyKey& key, const Descriptor& desc) {
    if (!key.is_symbol())
        if (auto i = key.array_index(); i && *i < primitive.as_string()->text.size())
            return validate_and_apply(nullptr, key, false, desc, get_own_property(key));
    return ordinary_define_own_property(key, desc);
}

std::vector<PropertyKey> StringObject::own_property_keys() {
    std::vector<PropertyKey> out;
    uint32_t n = static_cast<uint32_t>(primitive.as_string()->text.size());
    for (uint32_t i = 0; i < n; i++) out.push_back(PropertyKey(i));
    for (auto& k : ordinary_own_property_keys())
        if (!(k.array_index() && *k.array_index() < n)) out.push_back(k);
    return out;
}

// ---- Functions ----

void FunctionObject::trace(Tracer& t) {
    Object::trace(t);
    t.mark(reinterpret_cast<Cell*>(realm));
}

Value NativeFunction::call(Value this_value, Args args) { return behaviour(*this, this_value, args, nullptr); }

Value NativeFunction::construct(Args args, Object* new_target) {
    return behaviour(*this, Value(), args, new_target ? new_target : this);
}

void NativeFunction::trace(Tracer& t) {
    FunctionObject::trace(t);
    t.mark(keep_alive);
    for (const Value& v : slots) t.mark(v);
}

Value BoundFunction::call(Value, Args args) {
    ValueList all(bound_args.begin(), bound_args.end());
    all.insert(all.end(), args.begin(), args.end());
    return js::call(Value(target), bound_this, all);
}

Value BoundFunction::construct(Args args, Object* new_target) {
    ValueList all;
    all.insert(all.end(), bound_args.begin(), bound_args.end());
    all.insert(all.end(), args.begin(), args.end());
    if (!new_target || new_target == this) new_target = target;
    return js::construct(Value(target), all, new_target);
}

void BoundFunction::trace(Tracer& t) {
    FunctionObject::trace(t);
    t.mark(target);
    t.mark(bound_this);
    for (const Value& v : bound_args) t.mark(v);
}

void SlotObject::trace(Tracer& t) {
    Object::trace(t);
    for (const Value& v : slots) t.mark(v);
}

}  // namespace js
