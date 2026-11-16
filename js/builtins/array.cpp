// Array (23.1) and its iterator.

#include <algorithm>
#include <cmath>

#include "js/builtins/internal.h"

namespace js {

namespace {

PropertyKey index_key(double i) {
    if (i < 4294967295.0) return PropertyKey(static_cast<uint32_t>(i));
    return PropertyKey(number_to_string(i));
}

Value get_index(Object* o, double i) { return o->get(index_key(i), Value(o)); }
bool has_index(Object* o, double i) { return o->has_property(index_key(i)); }
void set_index(Object* o, double i, Value v) { set_or_throw(o, index_key(i), v); }

void set_length(Object* o, double len) { set_or_throw(o, PropertyKey(u"length"), Value(len)); }

double relative(Value v, double len, double if_undefined) {
    if (v.is_undefined()) return if_undefined;
    double i = to_integer_or_infinity(v);
    if (i < 0) return std::max(0.0, len + i);
    return std::min(i, len);
}

Value callback(Args a) {
    Value f = arg(a, 0);
    if (!is_callable(f)) throw_type_error(to_utf8(to_u16string(f.is_object() ? Value(make_string("object")) : f)) + " is not a function");
    return f;
}

// ArraySpeciesCreate (10.4.2.3).
Object* array_species_create(Object* original, double length) {
    if (!is_array(Value(original))) return make_array();
    Value c = original->get(u"constructor");
    if (c.is_object()) {
        c = c.as_object()->get(symbols().species);
        if (c.is_null()) c = Value();
    }
    if (c.is_undefined()) {
        ArrayObject* a = make_array();
        if (length > 4294967295.0) throw_range_error("Invalid array length");
        a->length = static_cast<uint32_t>(length);
        return a;
    }
    if (!is_constructor(c)) throw_type_error("object.constructor[Symbol.species] is not a constructor");
    Value len(length);
    return construct(c, Args(&len, 1)).as_object();
}

// SortCompare (23.1.3.30.2).
bool sort_less(Value comparator, Value x, Value y) {
    if (x.is_undefined()) return false;
    if (y.is_undefined()) return true;
    if (!comparator.is_undefined()) {
        ValueList args{x, y};
        double v = to_number(call(comparator, Value(), args));
        return v < 0;
    }
    return to_u16string(x) < to_u16string(y);
}

// A stable merge sort, as the spec requires.
void merge_sort(ValueList& items, Value comparator) {
    if (items.size() < 2) return;
    ValueList buffer(items.begin(), items.end());
    std::function<void(size_t, size_t)> sort = [&](size_t lo, size_t hi) {
        if (hi - lo < 2) return;
        size_t mid = (lo + hi) / 2;
        sort(lo, mid);
        sort(mid, hi);
        size_t i = lo, j = mid, k = lo;
        while (i < mid && j < hi) buffer[k++] = sort_less(comparator, items[j], items[i]) ? items[j++] : items[i++];
        while (i < mid) buffer[k++] = items[i++];
        while (j < hi) buffer[k++] = items[j++];
        for (size_t x = lo; x < hi; x++) items[x] = buffer[x];
    };
    sort(0, items.size());
}

ValueList sorted_values(Object* o, double len, Value comparator, bool skip_holes) {
    ValueList items;
    for (double i = 0; i < len; i++) {
        if (skip_holes && !has_index(o, i)) continue;
        items.push_back(get_index(o, i));
    }
    merge_sort(items, comparator);
    return items;
}

// FlattenIntoArray (23.1.3.13.1).
double flatten(Object* target, Object* source, double source_len, double start, double depth, Value mapper, Value this_arg) {
    double target_index = start;
    for (double i = 0; i < source_len; i++) {
        if (!has_index(source, i)) continue;
        Value element = get_index(source, i);
        if (!mapper.is_undefined()) {
            ValueList args{element, Value(i), Value(source)};
            element = call(mapper, this_arg, args);
        }
        if (depth > 0 && is_array(element)) {
            Object* inner = element.as_object();
            target_index = flatten(target, inner, length_of_array_like(inner), target_index, depth - 1, Value(), Value());
        } else {
            create_data_property_or_throw(target, index_key(target_index), element);
            target_index++;
        }
    }
    return target_index;
}

std::u16string join(Object* o, const std::u16string& sep, std::vector<Object*>& stack) {
    if (std::find(stack.begin(), stack.end(), o) != stack.end()) return u"";  // a cycle joins as empty
    stack.push_back(o);
    double len = length_of_array_like(o);
    std::u16string out;
    for (double i = 0; i < len; i++) {
        if (i > 0) out += sep;
        Value v = get_index(o, i);
        if (!v.is_nullish()) out += to_u16string(v);
    }
    stack.pop_back();
    return out;
}

}  // namespace

Object* make_array_iterator(Value array, int kind) {
    auto* it = heap().make<SlotObject>(current_realm()->array_iterator_prototype, ObjectKind::ArrayIterator);
    it->slots = {array, Value(0), Value(kind)};
    return it;
}

NativeFunction* make_class(Realm* r, const char16_t* name, int length, Object* prototype, NativeFunction::Behaviour behaviour) {
    NativeFunction* ctor = make_function(name, length, std::move(behaviour), true);
    ctor->define(u"prototype", Value(prototype), 0);
    prototype->define(u"constructor", Value(ctor));
    NativeFunction* species = make_function(u"get [Symbol.species]", 0, [](NativeFunction&, Value self, Args, Object*) { return self; });
    ctor->define_accessor(symbols().species, Value(species), Value(), kConfigurable);
    r->global_object->define(PropertyKey(name), Value(ctor));
    return ctor;
}

void install_array(Realm* r) {
    auto* proto = heap().make<ArrayObject>(r->object_prototype);
    r->array_prototype = proto;
    NativeFunction* ctor = make_class(r, u"Array", 1, proto, [](NativeFunction& self, Value, Args a, Object* new_target) -> Value {
        Object* proto = get_prototype_from_constructor(new_target ? new_target : &self, &Realm::array_prototype);
        auto* array = heap().make<ArrayObject>(proto);
        if (a.size() == 1 && a[0].is_number()) {
            double len = a[0].as_number();
            if (len != static_cast<double>(to_uint32(a[0]))) throw_range_error("Invalid array length");
            array->length = static_cast<uint32_t>(len);
            return Value(array);
        }
        array->elements.assign(a.begin(), a.end());
        array->length = static_cast<uint32_t>(a.size());
        return Value(array);
    });
    r->array_constructor = ctor;

    define_method(ctor, u"isArray", 1, [](NativeFunction&, Value, Args a, Object*) { return Value(is_array(arg(a, 0))); });
    define_method(ctor, u"of", 0, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* out;
        if (is_constructor(self)) {
            Value len(static_cast<double>(a.size()));
            out = construct(self, Args(&len, 1)).as_object();
        } else {
            out = make_array();
        }
        for (size_t i = 0; i < a.size(); i++) create_data_property_or_throw(out, index_key(static_cast<double>(i)), a[i]);
        set_length(out, static_cast<double>(a.size()));
        return Value(out);
    });
    define_method(ctor, u"from", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Value items = arg(a, 0), mapper = arg(a, 1), this_arg = arg(a, 2);
        if (!mapper.is_undefined() && !is_callable(mapper)) throw_type_error("Array.from: when provided, the second argument must be a function");
        Value using_iterator = get_method(items, symbols().iterator);
        Object* out;
        if (!using_iterator.is_undefined()) {
            out = is_constructor(self) ? construct(self).as_object() : make_array();
            IteratorRecord it = get_iterator_from_method(items, using_iterator);
            double k = 0;
            for (;;) {
                auto next = iterator_step_value(it);
                if (!next) break;
                Value v = *next;
                try {
                    if (!mapper.is_undefined()) {
                        ValueList args{v, Value(k)};
                        v = call(mapper, this_arg, args);
                    }
                    create_data_property_or_throw(out, index_key(k), v);
                } catch (const ThrowCompletion&) {
                    iterator_close_on_throw(it);
                    throw;
                }
                k++;
            }
            set_length(out, k);
            return Value(out);
        }
        Object* array_like = to_object(items);
        double len = length_of_array_like(array_like);
        if (is_constructor(self)) {
            Value l(len);
            out = construct(self, Args(&l, 1)).as_object();
        } else {
            out = make_array();
        }
        for (double k = 0; k < len; k++) {
            Value v = get_index(array_like, k);
            if (!mapper.is_undefined()) {
                ValueList args{v, Value(k)};
                v = call(mapper, this_arg, args);
            }
            create_data_property_or_throw(out, index_key(k), v);
        }
        set_length(out, len);
        return Value(out);
    });

    auto method = [&](const char16_t* name, int length, NativeFunction::Behaviour body) {
        define_method(proto, PropertyKey(name), length, std::move(body));
    };
    method(u"at", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double k = to_integer_or_infinity(arg(a, 0));
        if (k < 0) k += len;
        if (k < 0 || k >= len) return Value();
        return get_index(o, k);
    });
    method(u"concat", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        Object* out = array_species_create(o, 0);
        double n = 0;
        ValueList items{Value(o)};
        items.insert(items.end(), a.begin(), a.end());
        for (const Value& e : items) {
            bool spreadable = false;
            if (e.is_object()) {
                Value s = e.as_object()->get(symbols().is_concat_spreadable);
                spreadable = s.is_undefined() ? is_array(e) : to_boolean(s);
            }
            if (spreadable) {
                Object* eo = e.as_object();
                double len = length_of_array_like(eo);
                for (double k = 0; k < len; k++, n++)
                    if (has_index(eo, k)) create_data_property_or_throw(out, index_key(n), get_index(eo, k));
            } else {
                create_data_property_or_throw(out, index_key(n++), e);
            }
        }
        set_length(out, n);
        return Value(out);
    });
    method(u"copyWithin", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double to = relative(arg(a, 0), len, 0), from = relative(arg(a, 1), len, 0), end = relative(arg(a, 2), len, len);
        double count = std::min(end - from, len - to);
        int dir = 1;
        if (from < to && to < from + count) {
            dir = -1;
            from += count - 1;
            to += count - 1;
        }
        for (; count > 0; count--, from += dir, to += dir) {
            if (has_index(o, from)) set_index(o, to, get_index(o, from));
            else delete_property_or_throw(o, index_key(to));
        }
        return Value(o);
    });
    auto iteration = [](int kind) {
        // 0 every, 1 some, 2 forEach, 3 map, 4 filter, 5 find, 6 findIndex,
        // 7 findLast, 8 findLastIndex
        return [kind](NativeFunction&, Value self, Args a, Object*) -> Value {
            Object* o = to_object(self);
            double len = length_of_array_like(o);
            Value f = callback(a), this_arg = arg(a, 1);
            Object* out = nullptr;
            if (kind == 3) out = array_species_create(o, len);
            if (kind == 4) out = array_species_create(o, 0);
            double to = 0;
            bool backwards = kind == 7 || kind == 8;
            for (double n = 0; n < len; n++) {
                double k = backwards ? len - 1 - n : n;
                bool holes_skipped = kind <= 4;
                if (holes_skipped && !has_index(o, k)) continue;
                Value v = get_index(o, k);
                ValueList args{v, Value(k), Value(o)};
                Value result = call(f, this_arg, args);
                switch (kind) {
                case 0: if (!to_boolean(result)) return Value(false); break;
                case 1: if (to_boolean(result)) return Value(true); break;
                case 3: create_data_property_or_throw(out, index_key(k), result); break;
                case 4: if (to_boolean(result)) create_data_property_or_throw(out, index_key(to++), v); break;
                case 5:
                case 7: if (to_boolean(result)) return v; break;
                case 6:
                case 8: if (to_boolean(result)) return Value(k); break;
                default: break;
                }
            }
            switch (kind) {
            case 0: return Value(true);
            case 1: return Value(false);
            case 3:
            case 4: return Value(out);
            case 6:
            case 8: return Value(-1);
            default: return Value();
            }
        };
    };
    method(u"every", 1, iteration(0));
    method(u"some", 1, iteration(1));
    method(u"forEach", 1, iteration(2));
    method(u"map", 1, iteration(3));
    method(u"filter", 1, iteration(4));
    method(u"find", 1, iteration(5));
    method(u"findIndex", 1, iteration(6));
    method(u"findLast", 1, iteration(7));
    method(u"findLastIndex", 1, iteration(8));
    method(u"fill", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double k = relative(arg(a, 1), len, 0), end = relative(arg(a, 2), len, len);
        for (; k < end; k++) set_index(o, k, arg(a, 0));
        return Value(o);
    });
    method(u"flat", 0, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double depth = arg(a, 0).is_undefined() ? 1 : std::max(0.0, to_integer_or_infinity(arg(a, 0)));
        Object* out = array_species_create(o, 0);
        flatten(out, o, len, 0, depth, Value(), Value());
        return Value(out);
    });
    method(u"flatMap", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        Value f = callback(a);
        Object* out = array_species_create(o, 0);
        flatten(out, o, len, 0, 1, f, arg(a, 1));
        return Value(out);
    });
    method(u"includes", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        for (double k = relative(arg(a, 1), len, 0); k < len; k++)
            if (same_value_zero(get_index(o, k), arg(a, 0))) return Value(true);
        return Value(false);
    });
    method(u"indexOf", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        for (double k = relative(arg(a, 1), len, 0); k < len; k++)
            if (has_index(o, k) && is_strictly_equal(get_index(o, k), arg(a, 0))) return Value(k);
        return Value(-1);
    });
    method(u"lastIndexOf", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double k = a.size() > 1 ? to_integer_or_infinity(a[1]) : len - 1;
        k = k < 0 ? len + k : std::min(k, len - 1);
        for (; k >= 0; k--)
            if (has_index(o, k) && is_strictly_equal(get_index(o, k), arg(a, 0))) return Value(k);
        return Value(-1);
    });
    method(u"join", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        std::u16string sep = arg(a, 0).is_undefined() ? u"," : to_u16string(arg(a, 0));
        static thread_local std::vector<Object*> stack;
        return Value(make_string(join(o, sep, stack)));
    });
    method(u"toString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        Value join_method = o->get(u"join");
        if (is_callable(join_method)) return call(join_method, Value(o));
        return call(current_realm()->object_prototype->get(u"toString"), Value(o));
    });
    method(u"toLocaleString", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        std::u16string out;
        for (double k = 0; k < len; k++) {
            if (k > 0) out += u",";
            Value v = get_index(o, k);
            if (!v.is_nullish()) out += to_u16string(invoke(v, u"toLocaleString"));
        }
        return Value(make_string(out));
    });
    method(u"pop", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        if (len == 0) {
            set_length(o, 0);
            return Value();
        }
        Value v = get_index(o, len - 1);
        delete_property_or_throw(o, index_key(len - 1));
        set_length(o, len - 1);
        return v;
    });
    method(u"push", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        if (auto* array = dynamic_cast<ArrayObject*>(o); array && array->dense && array->length_writable &&
                                                          array->elements.size() == array->length) {
            for (const Value& v : a) array->push(v);
            return Value(static_cast<double>(array->length));
        }
        double len = length_of_array_like(o);
        if (len + static_cast<double>(a.size()) > 9007199254740991.0) throw_type_error("Pushing too many elements");
        for (const Value& v : a) set_index(o, len++, v);
        set_length(o, len);
        return Value(len);
    });
    auto reduce = [](bool right) {
        return [right](NativeFunction&, Value self, Args a, Object*) -> Value {
            Object* o = to_object(self);
            double len = length_of_array_like(o);
            Value f = callback(a);
            double k = right ? len - 1 : 0;
            int step = right ? -1 : 1;
            Value acc;
            if (a.size() >= 2) {
                acc = a[1];
            } else {
                bool found = false;
                for (; right ? k >= 0 : k < len; k += step)
                    if (has_index(o, k)) {
                        acc = get_index(o, k);
                        found = true;
                        k += step;
                        break;
                    }
                if (!found) throw_type_error("Reduce of empty array with no initial value");
            }
            for (; right ? k >= 0 : k < len; k += step) {
                if (!has_index(o, k)) continue;
                ValueList args{acc, get_index(o, k), Value(k), Value(o)};
                acc = call(f, Value(), args);
            }
            return acc;
        };
    };
    method(u"reduce", 1, reduce(false));
    method(u"reduceRight", 1, reduce(true));
    method(u"reverse", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        for (double lower = 0, upper = len - 1; lower < upper; lower++, upper--) {
            bool has_lower = has_index(o, lower), has_upper = has_index(o, upper);
            Value lv = has_lower ? get_index(o, lower) : Value(), uv = has_upper ? get_index(o, upper) : Value();
            if (has_upper) set_index(o, lower, uv);
            else delete_property_or_throw(o, index_key(lower));
            if (has_lower) set_index(o, upper, lv);
            else delete_property_or_throw(o, index_key(upper));
        }
        return Value(o);
    });
    method(u"shift", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        if (len == 0) {
            set_length(o, 0);
            return Value();
        }
        Value first = get_index(o, 0);
        for (double k = 1; k < len; k++) {
            if (has_index(o, k)) set_index(o, k - 1, get_index(o, k));
            else delete_property_or_throw(o, index_key(k - 1));
        }
        delete_property_or_throw(o, index_key(len - 1));
        set_length(o, len - 1);
        return first;
    });
    method(u"unshift", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double n = static_cast<double>(a.size());
        if (n > 0) {
            for (double k = len; k > 0; k--) {
                if (has_index(o, k - 1)) set_index(o, k + n - 1, get_index(o, k - 1));
                else delete_property_or_throw(o, index_key(k + n - 1));
            }
            for (size_t j = 0; j < a.size(); j++) set_index(o, static_cast<double>(j), a[j]);
        }
        set_length(o, len + n);
        return Value(len + n);
    });
    method(u"slice", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double k = relative(arg(a, 0), len, 0), end = relative(arg(a, 1), len, len);
        Object* out = array_species_create(o, std::max(end - k, 0.0));
        double n = 0;
        for (; k < end; k++, n++)
            if (has_index(o, k)) create_data_property_or_throw(out, index_key(n), get_index(o, k));
        set_length(out, n);
        return Value(out);
    });
    method(u"sort", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Value comparator = arg(a, 0);
        if (!comparator.is_undefined() && !is_callable(comparator))
            throw_type_error("The comparison function must be either a function or undefined");
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        ValueList items = sorted_values(o, len, comparator, true);
        double k = 0;
        for (; k < static_cast<double>(items.size()); k++) set_index(o, k, items[static_cast<size_t>(k)]);
        for (; k < len; k++) delete_property_or_throw(o, index_key(k));
        return Value(o);
    });
    method(u"splice", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double start = relative(arg(a, 0), len, 0);
        double delete_count = a.empty() ? 0 : a.size() == 1 ? len - start : std::clamp(to_integer_or_infinity(a[1]), 0.0, len - start);
        double insert_count = a.size() > 2 ? static_cast<double>(a.size() - 2) : 0;
        Object* removed = array_species_create(o, delete_count);
        for (double k = 0; k < delete_count; k++)
            if (has_index(o, start + k)) create_data_property_or_throw(removed, index_key(k), get_index(o, start + k));
        set_length(removed, delete_count);
        if (insert_count < delete_count) {
            for (double k = start; k < len - delete_count; k++) {
                double from = k + delete_count, to = k + insert_count;
                if (has_index(o, from)) set_index(o, to, get_index(o, from));
                else delete_property_or_throw(o, index_key(to));
            }
            for (double k = len; k > len - delete_count + insert_count; k--) delete_property_or_throw(o, index_key(k - 1));
        } else if (insert_count > delete_count) {
            for (double k = len - delete_count; k > start; k--) {
                double from = k + delete_count - 1, to = k + insert_count - 1;
                if (has_index(o, from)) set_index(o, to, get_index(o, from));
                else delete_property_or_throw(o, index_key(to));
            }
        }
        for (size_t j = 2; j < a.size(); j++) set_index(o, start + static_cast<double>(j - 2), a[j]);
        set_length(o, len - delete_count + insert_count);
        return Value(removed);
    });
    method(u"toReversed", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        ArrayObject* out = make_array();
        for (double k = len; k > 0; k--) out->push(get_index(o, k - 1));
        return Value(out);
    });
    method(u"toSorted", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Value comparator = arg(a, 0);
        if (!comparator.is_undefined() && !is_callable(comparator))
            throw_type_error("The comparison function must be either a function or undefined");
        Object* o = to_object(self);
        return Value(make_array(sorted_values(o, length_of_array_like(o), comparator, false)));
    });
    method(u"toSpliced", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double start = relative(arg(a, 0), len, 0);
        double skip = a.empty() ? 0 : a.size() == 1 ? len - start : std::clamp(to_integer_or_infinity(a[1]), 0.0, len - start);
        ArrayObject* out = make_array();
        for (double k = 0; k < start; k++) out->push(get_index(o, k));
        for (size_t j = 2; j < a.size(); j++) out->push(a[j]);
        for (double k = start + skip; k < len; k++) out->push(get_index(o, k));
        return Value(out);
    });
    method(u"with", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        Object* o = to_object(self);
        double len = length_of_array_like(o);
        double index = to_integer_or_infinity(arg(a, 0));
        if (index < 0) index += len;
        if (index < 0 || index >= len) throw_range_error("Invalid index");
        ArrayObject* out = make_array();
        for (double k = 0; k < len; k++) out->push(k == index ? arg(a, 1) : get_index(o, k));
        return Value(out);
    });
    auto iterator_method = [](int kind) {
        return [kind](NativeFunction&, Value self, Args, Object*) -> Value { return Value(make_array_iterator(Value(to_object(self)), kind)); };
    };
    method(u"keys", 0, iterator_method(0));
    method(u"entries", 0, iterator_method(2));
    NativeFunction* values = define_method(proto, u"values", 0, iterator_method(1));
    proto->define(symbols().iterator, Value(values));
    r->array_prototype_values = values;
    Object* unscopables = heap().make<Object>(nullptr);
    for (const char16_t* n : {u"at", u"copyWithin", u"entries", u"fill", u"find", u"findIndex", u"findLast",
                              u"findLastIndex", u"flat", u"flatMap", u"includes", u"keys", u"toReversed",
                              u"toSorted", u"toSpliced", u"values"})
        unscopables->define(PropertyKey(n), Value(true), kDefaultAttributes);
    proto->define(symbols().unscopables, Value(unscopables), kConfigurable);

    // %ArrayIteratorPrototype% (23.1.5.2).
    Object* iter_proto = make_object(r->iterator_prototype);
    r->array_iterator_prototype = iter_proto;
    iter_proto->define(symbols().to_string_tag, Value(make_string("Array Iterator")), kConfigurable);
    define_method(iter_proto, u"next", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        auto* it = self.is_object() ? dynamic_cast<SlotObject*>(self.as_object()) : nullptr;
        if (!it || it->kind() != ObjectKind::ArrayIterator) throw_type_error("next method called on incompatible receiver");
        if (it->slots[0].is_undefined()) return Value(create_iter_result(Value(), true));
        Object* o = it->slots[0].as_object();
        double index = it->slots[1].as_number();
        if (index >= length_of_array_like(o)) {
            it->slots[0] = Value();
            return Value(create_iter_result(Value(), true));
        }
        it->slots[1] = Value(index + 1);
        int kind = static_cast<int>(it->slots[2].as_number());
        if (kind == 0) return Value(create_iter_result(Value(index), false));
        Value v = get_index(o, index);
        if (kind == 1) return Value(create_iter_result(v, false));
        ValueList pair{Value(index), v};
        return Value(create_iter_result(Value(make_array(pair)), false));
    });
}

}  // namespace js
