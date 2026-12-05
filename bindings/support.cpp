#include "bindings/support.h"

#include <map>
#include <random>

#include "bindings/objects.h"
#include "build/bindings/impl.h"
#include "js/lexer.h"
#include "util/utf8.h"

namespace bindings {

namespace {

struct Registry {
    std::map<const InterfaceInfo*, std::pair<js::Object*, js::Object*>> interfaces;
    std::vector<js::Object*> pinned;
    std::map<std::pair<const void*, int>, dom::ScriptWrappable*> same_objects;
};

Registry& registry() {
    static auto* r = new Registry;
    return *r;
}

std::string narrow(std::u16string_view s) { return js::to_utf8(s); }

}  // namespace

void trace_bindings(js::Tracer& t) {
    for (auto& [info, pair] : registry().interfaces) {
        t.mark(pair.first);
        t.mark(pair.second);
    }
    for (js::Object* o : registry().pinned) t.mark(o);
}

void register_interface(InterfaceInfo* info, js::Object* prototype, js::Object* constructor) {
    registry().interfaces[info] = {prototype, constructor};
}

js::Object* prototype_of(const InterfaceInfo* info) { return registry().interfaces.at(info).first; }
js::Object* constructor_of(const InterfaceInfo* info) { return registry().interfaces.at(info).second; }

void pin(js::Object* wrapper) { registry().pinned.push_back(wrapper); }

void clear_pins() {
    for (js::Object* o : registry().pinned)
        if (auto* w = dynamic_cast<Wrapper*>(o); w && w->impl) {
            w->impl->wrapper = nullptr;
            // The impl may go before the wrapper is collected.
            w->impl = nullptr;
        }
    registry().pinned.clear();
    registry().interfaces.clear();
    for (auto& [key, object] : registry().same_objects) delete object;
    registry().same_objects.clear();
}

dom::ScriptWrappable* same_object(const void* owner, int kind, const std::function<dom::ScriptWrappable*()>& make) {
    dom::ScriptWrappable*& slot = registry().same_objects[{owner, kind}];
    if (!slot) {
        slot = make();
        slot->owned_by_wrapper = false;
    }
    return slot;
}

js::Value wrap(dom::ScriptWrappable* impl, const InterfaceInfo* info) {
    if (!impl) return js::Value::null();
    if (impl->wrapper) return js::Value(impl->wrapper);
    auto* w = js::heap().make<Wrapper>(prototype_of(info), impl, info);
    impl->wrapper = w;
    if (!impl->owned_by_wrapper) pin(w);
    return js::Value(w);
}

js::Value wrap_new(dom::ScriptWrappable* impl, const InterfaceInfo* info, js::Object* new_target) {
    js::Value proto = new_target ? new_target->get(js::PropertyKey(u"prototype")) : js::Value();
    auto* w = js::heap().make<Wrapper>(proto.is_object() ? proto.as_object() : prototype_of(info), impl, info);
    impl->wrapper = w;
    if (!impl->owned_by_wrapper) pin(w);
    return js::Value(w);
}

js::Value wrap_node(dom::Node* node) {
    if (!node) return js::Value::null();
    if (node->wrapper) return js::Value(node->wrapper);
    const InterfaceInfo* info = &kInfo_Node;
    switch (node->type()) {
    case dom::Node::Type::Document: info = &kInfo_Document; break;
    case dom::Node::Type::DocumentFragment:
    case dom::Node::Type::ShadowRoot: info = &kInfo_DocumentFragment; break;
    case dom::Node::Type::DocumentType: info = &kInfo_DocumentType; break;
    case dom::Node::Type::Text: info = &kInfo_Text; break;
    case dom::Node::Type::Comment: info = &kInfo_Comment; break;
    case dom::Node::Type::ProcessingInstruction: info = &kInfo_CharacterData; break;
    case dom::Node::Type::Element: {
        auto* e = static_cast<dom::Element*>(node);
        info = &kInfo_Element;
        if (e->ns() == dom::Namespace::Html) {
            static const std::pair<const char32_t*, InterfaceInfo*> elements[] = {
                {U"a", &kInfo_HTMLAnchorElement},       {U"form", &kInfo_HTMLFormElement},
                {U"input", &kInfo_HTMLInputElement},    {U"textarea", &kInfo_HTMLTextAreaElement},
                {U"button", &kInfo_HTMLButtonElement},  {U"select", &kInfo_HTMLSelectElement},
                {U"option", &kInfo_HTMLOptionElement},  {U"label", &kInfo_HTMLLabelElement},
                {U"script", &kInfo_HTMLScriptElement},  {U"img", &kInfo_HTMLImageElement},
                {U"template", &kInfo_HTMLTemplateElement}, {U"fieldset", &kInfo_HTMLFieldSetElement},
                {U"dialog", &kInfo_HTMLDialogElement},
            };
            info = &kInfo_HTMLElement;
            for (auto [name, i] : elements)
                if (e->local_name() == name) info = i;
        }
        break;
    }
    }
    return wrap(node, info);
}

// ---- Legacy platform objects' properties (Web IDL 3.9) ----

namespace {

std::optional<uint32_t> index_of(const js::PropertyKey& key) { return key.is_symbol() ? std::nullopt : key.array_index(); }

bool on_prototype_chain(js::Object* o, const js::PropertyKey& key) {
    js::Object* p = o->get_prototype_of();
    return p && p->has_property(key);
}

}  // namespace

std::optional<js::Descriptor> Wrapper::get_own_property(const js::PropertyKey& key) {
    if (info->indexed_getter) {
        if (auto i = index_of(key)) {
            auto v = info->indexed_getter(impl, *i);
            if (!v) return std::nullopt;
            return js::Descriptor::data(*v, js::kEnumerable | js::kConfigurable);
        }
    }
    if (info->named_getter && !key.is_symbol() && !(info->indexed_getter && index_of(key))) {
        bool shadowed = !info->override_builtins && (ordinary_get_own_property(key) || on_prototype_chain(this, key));
        if (!shadowed) {
            if (auto v = info->named_getter(impl, key.string)) {
                uint8_t attrs = js::kConfigurable | (info->unenumerable_named ? 0 : js::kEnumerable);
                if (info->named_setter) attrs |= js::kWritable;
                return js::Descriptor::data(*v, attrs);
            }
        }
    }
    return ordinary_get_own_property(key);
}

bool Wrapper::define_own_property(const js::PropertyKey& key, const js::Descriptor& desc) {
    if (info->indexed_getter && index_of(key)) return false;
    if (info->named_setter && !key.is_symbol()) {
        if (desc.is_accessor()) return false;
        info->named_setter(impl, key.string, desc.value.value_or(js::Value()));
        return true;
    }
    return ordinary_define_own_property(key, desc);
}

bool Wrapper::set(const js::PropertyKey& key, js::Value value, js::Value receiver) {
    if (info->named_setter && !key.is_symbol() && receiver.is_object() && receiver.as_object() == this &&
        !ordinary_get_own_property(key) && !on_prototype_chain(this, key)) {
        info->named_setter(impl, key.string, value);
        return true;
    }
    return Object::set(key, value, receiver);
}

bool Wrapper::delete_property(const js::PropertyKey& key) {
    if (info->indexed_getter)
        if (auto i = index_of(key)) return !info->indexed_getter(impl, *i);
    if (info->named_getter && !key.is_symbol() && info->named_getter(impl, key.string) && !ordinary_get_own_property(key)) {
        if (!info->named_deleter) return false;
        info->named_deleter(impl, key.string);
        return true;
    }
    return Object::delete_property(key);
}

std::vector<js::PropertyKey> Wrapper::own_property_keys() {
    std::vector<js::PropertyKey> out;
    if (info->indexed_getter && info->length) {
        uint32_t n = info->length(impl);
        for (uint32_t i = 0; i < n; i++) out.push_back(js::PropertyKey(i));
    }
    if (info->supported_names)
        for (auto& name : info->supported_names(impl))
            if (!index_of(js::PropertyKey(name))) out.push_back(js::PropertyKey(name));
    for (auto& k : ordinary_own_property_keys()) out.push_back(k);
    return out;
}

void Wrapper::trace(js::Tracer& t) {
    Object::trace(t);
    if (impl) impl->trace(t);
}

void Wrapper::finalise() {
    if (impl && impl->owned_by_wrapper) {
        delete impl;
        impl = nullptr;
    }
}

// ---- Conversions ----

std::u16string utf8_decode(std::string_view bytes) {
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
    return from_dom(util::utf8_decode(bytes));
}


std::u16string to_idl_string(js::Value v) { return js::to_u16string(v); }

double to_restricted_double(js::Value v, const char* where, int position) {
    double d = js::to_number(v);
    if (!std::isfinite(d))
        js::throw_type_error(std::string("Failed to execute ") + where + ": The provided double value is non-finite." +
                             (position ? "" : ""));
    return d;
}

std::u16string to_enum(js::Value v, std::initializer_list<const char16_t*> values, const char* where, int position) {
    std::u16string s = js::to_u16string(v);
    for (const char16_t* allowed : values)
        if (s == allowed) return s;
    js::throw_type_error(std::string("Failed to execute ") + where + ": The provided value '" + narrow(s) +
                         "' is not a valid enum value (parameter " + std::to_string(position) + ").");
}

js::Value to_callback(js::Value v, bool nullable, const char* where, int position) {
    if (nullable && v.is_nullish()) return js::Value::null();
    if (!js::is_callable(v))
        js::throw_type_error(std::string("Failed to execute ") + where + ": parameter " + std::to_string(position) +
                             " is not of type 'Function'.");
    return v;
}

js::Value to_callback_interface(js::Value v, bool nullable, const char* where, int position) {
    if (nullable && v.is_nullish()) return js::Value::null();
    if (!v.is_object())
        js::throw_type_error(std::string("Failed to execute ") + where + ": parameter " + std::to_string(position) +
                             " is not of type 'Object'.");
    return v;
}

js::Object* to_object_argument(js::Value v, const char* where, int position) {
    if (!v.is_object()) throw_argument_type(where, position, u"object");
    return v.as_object();
}

void throw_not_enough_arguments(const char* where, int required, size_t given) {
    js::throw_type_error(std::string("Failed to execute ") + where + ": " + std::to_string(required) + " argument" +
                         (required == 1 ? "" : "s") + " required, but only " + std::to_string(given) + " present.");
}

void throw_argument_type(const char* where, int position, const char16_t* type) {
    js::throw_type_error(std::string("Failed to execute ") + where + ": parameter " + std::to_string(position) +
                         " is not of type '" + narrow(type) + "'.");
}

dom::ScriptWrappable* this_impl_raw(js::Value self, const InterfaceInfo* info, const char* member) {
    // A [Global] interface's operations called without a this use the
    // global object.
    if (self.is_nullish() && info->is_a(&kInfo_Window)) self = js::Value(js::current_realm()->global_object);
    auto* w = self.is_object() ? dynamic_cast<Wrapper*>(self.as_object()) : nullptr;
    if (!w || !w->info->is_a(info) || !w->impl) js::throw_type_error(std::string("Illegal invocation (") + member + ")");
    return w->impl;
}

dom::ScriptWrappable* unwrap(js::Value v, const InterfaceInfo* info) {
    auto* w = v.is_object() ? dynamic_cast<Wrapper*>(v.as_object()) : nullptr;
    if (!w || !w->info->is_a(info)) return nullptr;
    return w->impl;
}

std::u32string to_dom(const std::u16string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size(); i++) {
        char32_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        out += c;
    }
    return out;
}

std::u16string from_dom(const std::u32string& s) {
    std::u16string out;
    for (char32_t c : s) js::append_code_point(out, c);
    return out;
}

// ---- Iterables (Web IDL 3.7.9 onwards) ----

void install_value_iterable(js::Object* prototype) {
    js::Object* array_proto = js::current_realm()->array_prototype;
    for (const char16_t* name : {u"entries", u"keys", u"values", u"forEach"})
        prototype->define(js::PropertyKey(name), array_proto->get(js::PropertyKey(name)), js::kWritable | js::kEnumerable | js::kConfigurable);
    prototype->define(js::symbols().iterator, array_proto->get(js::PropertyKey(u"values")));
}

void install_pair_iterable(js::Object* prototype, const InterfaceInfo* info,
                           std::function<std::optional<std::pair<js::Value, js::Value>>(dom::ScriptWrappable*, size_t)> at) {
    // The iterator prototype: next() reads the pair at the index.
    js::Object* iter_proto = js::make_object(js::current_realm()->iterator_prototype);
    iter_proto->define(js::symbols().to_string_tag, js::Value(js::make_string(std::u16string(info->name) + u" Iterator")), js::kConfigurable);
    auto at_shared = std::make_shared<decltype(at)>(at);
    js::define_method(iter_proto, js::PropertyKey(u"next"), 0, [at_shared](js::NativeFunction&, js::Value self, js::Args, js::Object*) -> js::Value {
        auto* it = self.is_object() ? dynamic_cast<js::SlotObject*>(self.as_object()) : nullptr;
        if (!it) js::throw_type_error("Illegal invocation");
        auto* w = static_cast<Wrapper*>(it->slots[0].as_object());
        size_t index = static_cast<size_t>(it->slots[1].as_number());
        int kind = static_cast<int>(it->slots[2].as_number());
        auto pair = (*at_shared)(w->impl, index);
        if (!pair) return js::Value(js::create_iter_result(js::Value(), true));
        it->slots[1] = js::Value(static_cast<double>(index + 1));
        if (kind == 0) return js::Value(js::create_iter_result(pair->first, false));
        if (kind == 1) return js::Value(js::create_iter_result(pair->second, false));
        js::ValueList kv{pair->first, pair->second};
        return js::Value(js::create_iter_result(js::Value(js::make_array(kv)), false));
    });
    auto iterator = [info, iter_proto](int kind) {
        js::NativeFunction* f = js::make_function(kind == 0 ? u"keys" : kind == 1 ? u"values" : u"entries", 0,
            [info, kind](js::NativeFunction& self, js::Value this_value, js::Args, js::Object*) -> js::Value {
                this_impl_raw(this_value, info, "iterator");
                auto* it = js::heap().make<js::SlotObject>(self.slots[0].as_object(), js::ObjectKind::Ordinary);
                it->slots = {this_value, js::Value(0), js::Value(kind)};
                return js::Value(it);
            });
        f->slots.push_back(js::Value(iter_proto));
        return f;
    };
    prototype->define(js::PropertyKey(u"keys"), js::Value(iterator(0)), js::kWritable | js::kEnumerable | js::kConfigurable);
    prototype->define(js::PropertyKey(u"values"), js::Value(iterator(1)), js::kWritable | js::kEnumerable | js::kConfigurable);
    js::NativeFunction* entries = iterator(2);
    prototype->define(js::PropertyKey(u"entries"), js::Value(entries), js::kWritable | js::kEnumerable | js::kConfigurable);
    prototype->define(js::symbols().iterator, js::Value(entries));
    js::define_method(prototype, js::PropertyKey(u"forEach"), 1, [info, at_shared](js::NativeFunction&, js::Value self, js::Args a, js::Object*) -> js::Value {
        dom::ScriptWrappable* impl = this_impl_raw(self, info, "forEach");
        if (!js::is_callable(js::arg(a, 0))) js::throw_type_error("Failed to execute 'forEach': The callback provided as parameter 1 is not a function.");
        for (size_t i = 0;; i++) {
            auto pair = (*at_shared)(impl, i);
            if (!pair) break;
            js::ValueList args{pair->second, pair->first, self};
            js::call(js::arg(a, 0), js::arg(a, 1), args);
        }
        return js::Value();
    });
}

// ---- Reflection (HTML 2.6.1) ----

js::Value reflect_long(dom::Element& e, const std::u32string& name, int32_t fallback) {
    auto v = e.attribute(name);
    if (!v) return js::Value(fallback);
    js::Value n = js::Value(js::make_string(from_dom(*v)));
    double d = js::to_number(n);
    if (std::isnan(d)) return js::Value(fallback);
    return js::Value(static_cast<double>(js::to_int32(js::Value(d))));
}

js::Value reflect_nullable_string(dom::Element& e, const std::u32string& name) {
    auto v = e.attribute(name);
    return v ? js::Value(js::make_string(from_dom(*v))) : js::Value::null();
}

js::Value reflect_url(dom::Element& e, const std::u32string& name) {
    auto v = e.attribute(name);
    if (!v) return js::Value(js::make_string(""));
    auto url = net::parse_url(*v, &e.document().url());
    if (!url) return js::Value(js::make_string(from_dom(*v)));
    return js::Value(js::make_string(js::to_u16(url->serialise())));
}

}  // namespace bindings
