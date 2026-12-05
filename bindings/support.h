#pragma once

// What the generated bindings need: each DOM object's wrapper, Web IDL's
// conversions both ways, and the interfaces' prototypes per realm.

#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "dom/node.h"
#include "util/uuid.h"
#include "forms/elements.h"
#include "dialog/dialog_element.h"
#include "images/image_element.h"
#include "js/builtins.h"
#include "js/interpreter.h"
#include "js/runtime.h"

namespace bindings {

class Event;
class NodeList;
class HTMLCollection;
class DOMTokenList;
class DOMStringMap;
class ValidityState;
class FormData;
class Window;
class Location;
class History;
class Navigator;
class Crypto;
class Storage;
class URL;
class URLSearchParams;
class Headers;
class Response;
class Blob;
class File;
class FileList;
class DataTransfer;
class DOMException;
class DOMRectReadOnly;
class IntersectionObserver;
class IntersectionObserverEntry;

// An interface: its name, what it inherits, and how its objects answer
// indexed and named properties (Web IDL's legacy platform objects).
struct InterfaceInfo {
    InterfaceInfo(const char16_t* n, InterfaceInfo* p, bool override = false, bool unenumerable = false)
        : name(n), parent(p), override_builtins(override), unenumerable_named(unenumerable) {}
    const char16_t* name;
    InterfaceInfo* parent;
    bool override_builtins = false;
    bool unenumerable_named = false;
    std::function<std::optional<js::Value>(dom::ScriptWrappable*, uint32_t)> indexed_getter;
    std::function<uint32_t(dom::ScriptWrappable*)> length;
    std::function<std::optional<js::Value>(dom::ScriptWrappable*, const std::u16string&)> named_getter;
    std::function<std::vector<std::u16string>(dom::ScriptWrappable*)> supported_names;
    std::function<void(dom::ScriptWrappable*, const std::u16string&, js::Value)> named_setter;
    std::function<void(dom::ScriptWrappable*, const std::u16string&)> named_deleter;
    bool is_a(const InterfaceInfo* other) const {
        for (const InterfaceInfo* i = this; i; i = i->parent)
            if (i == other) return true;
        return false;
    }
};

// The wrapper a script sees for a DOM object (Blink's wrapper object).
class Wrapper : public js::Object {
public:
    Wrapper(js::Object* prototype, dom::ScriptWrappable* impl, const InterfaceInfo* info)
        : Object(prototype), impl(impl), info(info) {}
    js::ObjectKind kind() const override { return js::ObjectKind::Host; }
    dom::ScriptWrappable* impl;
    const InterfaceInfo* info;

    std::optional<js::Descriptor> get_own_property(const js::PropertyKey& key) override;
    bool define_own_property(const js::PropertyKey& key, const js::Descriptor& desc) override;
    bool delete_property(const js::PropertyKey& key) override;
    std::vector<js::PropertyKey> own_property_keys() override;
    bool set(const js::PropertyKey& key, js::Value value, js::Value receiver) override;
    void trace(js::Tracer& t) override;
    void finalise() override;
};

// Objects scripts can't keep alive alone (nodes, the window's parts) are
// owned elsewhere; others (events, URLs) belong to their wrapper.
struct Owned : dom::ScriptWrappable {
    Owned() { owned_by_wrapper = true; }
};

void register_interface(InterfaceInfo* info, js::Object* prototype, js::Object* constructor);
js::Object* prototype_of(const InterfaceInfo* info);
js::Object* constructor_of(const InterfaceInfo* info);

// The one wrapper for an object, made the first time; a node's by its
// most derived interface.
js::Value wrap(dom::ScriptWrappable* impl, const InterfaceInfo* info);
js::Value wrap_node(dom::Node* node);
js::Value wrap_event(Event* event);
js::Value wrap_new(dom::ScriptWrappable* impl, const InterfaceInfo* info, js::Object* new_target);

template <typename T>
js::Value wrap_value(T* impl, const InterfaceInfo* info) {
    if (!impl) return js::Value::null();
    if constexpr (std::is_base_of_v<dom::Node, T>) {
        return wrap_node(impl);
    } else if constexpr (std::is_same_v<T, Event>) {
        return wrap_event(impl);
    } else if constexpr (std::is_same_v<T, dom::EventTarget>) {
        if (auto* node = dynamic_cast<dom::Node*>(impl)) return wrap_node(node);
        return wrap(impl, info);
    } else {
        return wrap(impl, info);
    }
}

// Every wrapper whose object outlives it stays alive while the page does.
void pin(js::Object* wrapper);
void clear_pins();
// A [SameObject] attribute's object: one per owner and kind, kept until
// the page goes.
dom::ScriptWrappable* same_object(const void* owner, int kind, const std::function<dom::ScriptWrappable*()>& make);
template <typename T>
T* cached(const void* owner, int kind, const std::function<T*()>& make) {
    return static_cast<T*>(same_object(owner, kind, [&] { return static_cast<dom::ScriptWrappable*>(make()); }));
}
void trace_bindings(js::Tracer& t);

// ---- Conversions to C++ (Web IDL 3.2) ----

std::u16string to_idl_string(js::Value v);
double to_restricted_double(js::Value v, const char* where, int position);
std::u16string to_enum(js::Value v, std::initializer_list<const char16_t*> values, const char* where, int position);
js::Value to_callback(js::Value v, bool nullable, const char* where, int position);
js::Value to_callback_interface(js::Value v, bool nullable, const char* where, int position);
js::Object* to_object_argument(js::Value v, const char* where, int position);
[[noreturn]] void throw_not_enough_arguments(const char* where, int required, size_t given);
[[noreturn]] void throw_argument_type(const char* where, int position, const char16_t* type);
[[noreturn]] void throw_dom_exception(const std::u16string& name, const std::u16string& message);

// Milliseconds since the page's clock started: events' timeStamp.
double high_res_now();

template <typename T>
T* this_impl(js::Value self, const InterfaceInfo* info, const char* member);
dom::ScriptWrappable* this_impl_raw(js::Value self, const InterfaceInfo* info, const char* member);
template <typename T>
T* this_impl(js::Value self, const InterfaceInfo* info, const char* member) {
    return static_cast<T*>(this_impl_raw(self, info, member));
}

dom::ScriptWrappable* unwrap(js::Value v, const InterfaceInfo* info);
template <typename T>
T* unwrap_argument(js::Value v, const InterfaceInfo* info, bool nullable, const char* where, int position) {
    if (nullable && v.is_nullish()) return nullptr;
    dom::ScriptWrappable* impl = unwrap(v, info);
    if (!impl) throw_argument_type(where, position, info->name);
    return static_cast<T*>(impl);
}

template <typename T, typename F>
std::vector<T> to_sequence(js::Value v, F convert, const char* where, int position) {
    if (!v.is_object()) throw_argument_type(where, position, u"sequence");
    std::vector<T> out;
    js::IteratorRecord it = js::get_iterator(v);
    while (auto item = js::iterator_step_value(it)) out.push_back(convert(*item));
    return out;
}

template <typename T, typename F>
std::vector<std::pair<std::u16string, T>> to_record(js::Value v, F convert, const char* where, int position) {
    if (!v.is_object()) throw_argument_type(where, position, u"record");
    std::vector<std::pair<std::u16string, T>> out;
    js::Object* o = v.as_object();
    for (const auto& key : o->own_property_keys()) {
        if (key.is_symbol()) continue;
        auto d = o->get_own_property(key);
        if (d && d->enumerable.value_or(false)) out.push_back({key.string, convert(o->get(key))});
    }
    return out;
}

// ---- Conversions back ----

inline js::Value to_value(bool b) { return js::Value(b); }
inline js::Value to_value(int32_t n) { return js::Value(static_cast<double>(n)); }
inline js::Value to_value(uint32_t n) { return js::Value(static_cast<double>(n)); }
inline js::Value to_value(double n) { return js::Value(n); }
inline js::Value to_value(const std::u16string& s) { return js::Value(js::make_string(s)); }
inline js::Value to_value(js::Value v) { return v; }
inline js::Value to_value(js::Object* o) { return o ? js::Value(o) : js::Value::null(); }
template <typename T>
js::Value to_value(const std::optional<T>& v) {
    return v ? to_value(*v) : js::Value::null();
}
template <typename T, typename F>
js::Value to_array(const std::vector<T>& items, F convert) {
    js::ValueList values;
    for (const auto& item : items) values.push_back(convert(item));
    return js::Value(js::make_array(values));
}

// The DOM's strings are code points; scripts' are UTF-16.
// Encoding's UTF-8 decode (6), which drops a byte order mark.
std::u16string utf8_decode(std::string_view bytes);
// A random version 4 UUID, as crypto.randomUUID() makes.
using util::random_uuid;

std::u32string to_dom(const std::u16string& s);
std::u16string from_dom(const std::u32string& s);

// ---- What the generated code calls for some kinds of member ----

void install_value_iterable(js::Object* prototype);
void install_pair_iterable(js::Object* prototype, const InterfaceInfo* info,
                           std::function<std::optional<std::pair<js::Value, js::Value>>(dom::ScriptWrappable*, size_t)> at);
js::Value get_event_handler(dom::EventTarget& target, const std::u16string& name);
void set_event_handler(dom::EventTarget& target, const std::u16string& name, js::Value value);
js::Value reflect_long(dom::Element& e, const std::u32string& name, int32_t fallback);
js::Value reflect_nullable_string(dom::Element& e, const std::u32string& name);
js::Value reflect_url(dom::Element& e, const std::u32string& name);

}  // namespace bindings
