// Source text module records (16.2.1.6): linking, evaluation and
// namespaces.

#include <algorithm>

#include "js/interpreter_internal.h"

namespace js {

namespace {

std::string narrow(const std::u16string& s) { return to_utf8(s); }

const ImportDeclaration* find_import(const Program& p, const std::u16string& local, const ImportDeclaration::Entry** entry) {
    for (const auto& item : p.body) {
        if (item->kind != Node::Kind::Import) continue;
        auto* d = static_cast<const ImportDeclaration*>(item.get());
        for (const auto& e : d->entries)
            if (e.local_name == local) {
                *entry = &e;
                return d;
            }
    }
    return nullptr;
}

// A module namespace exotic object (10.4.6).
class NamespaceObject : public Object {
public:
    NamespaceObject(ModuleRecord* module, std::vector<std::u16string> exports)
        : Object(nullptr), module(module), exports(std::move(exports)) {
        extensible = false;
        define(symbols().to_string_tag, Value(make_string("Module")), 0);
    }
    ObjectKind kind() const override { return ObjectKind::ModuleNamespace; }
    ModuleRecord* module;
    std::vector<std::u16string> exports;  // sorted by code unit

    bool exports_name(const PropertyKey& key) const {
        return !key.is_symbol() && std::binary_search(exports.begin(), exports.end(), key.string);
    }
    Value value_of(const std::u16string& name) {
        std::set<std::pair<ModuleRecord*, std::u16string>> seen;
        auto r = module->resolve_export(name, seen);
        if (!r || !r->first) throw_reference_error(narrow(name) + " is not defined");
        if (r->second == u"*namespace*") return Value(module_namespace(r->first));
        Binding* b = r->first->env ? r->first->env->find(r->second) : nullptr;
        if (!b || b->value.is_empty()) throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
        if (b->module) {
            std::set<std::pair<ModuleRecord*, std::u16string>> s2;
            Binding* t = b->module->env->find(b->target_name);
            return t ? t->value : Value();
        }
        return b->value;
    }

    bool set_prototype_of(Object* p) override { return p == nullptr; }
    bool prevent_extensions() override { return true; }
    std::optional<Descriptor> get_own_property(const PropertyKey& key) override {
        if (key.is_symbol()) return ordinary_get_own_property(key);
        if (!exports_name(key)) return std::nullopt;
        return Descriptor::data(value_of(key.string), kWritable | kEnumerable);
    }
    bool define_own_property(const PropertyKey& key, const Descriptor& desc) override {
        if (key.is_symbol()) return ordinary_define_own_property(key, desc);
        auto current = get_own_property(key);
        if (!current) return false;
        if (desc.configurable.value_or(false) || desc.enumerable.value_or(true) == false || desc.is_accessor() ||
            desc.writable.value_or(true) == false)
            return false;
        if (desc.value) return same_value(*desc.value, *current->value);
        return true;
    }
    bool has_property(const PropertyKey& key) override {
        if (key.is_symbol()) return ordinary_get_own_property(key).has_value();
        return exports_name(key);
    }
    Value get(const PropertyKey& key, Value receiver) override {
        if (key.is_symbol()) return Object::get(key, receiver);
        if (!exports_name(key)) return Value();
        return value_of(key.string);
    }
    bool set(const PropertyKey&, Value, Value) override { return false; }
    bool delete_property(const PropertyKey& key) override {
        if (key.is_symbol()) return Object::delete_property(key);
        return !exports_name(key);
    }
    std::vector<PropertyKey> own_property_keys() override {
        std::vector<PropertyKey> out;
        for (const auto& e : exports) out.push_back(PropertyKey(e));
        for (auto& k : ordinary_own_property_keys())
            if (k.is_symbol()) out.push_back(k);
        return out;
    }
    void trace(Tracer& t) override {
        Object::trace(t);
        t.mark(module);
    }
};

}  // namespace

std::vector<std::u16string> ModuleRecord::exported_names(std::set<ModuleRecord*>& seen) {
    std::vector<std::u16string> out;
    if (!seen.insert(this).second) return out;
    for (const auto& e : local_exports) out.push_back(e.export_name);
    for (const auto& e : indirect_exports) out.push_back(e.export_name);
    for (const auto& e : star_exports) {
        ModuleRecord* m = loaded.at(e.module_request);
        for (const auto& n : m->exported_names(seen))
            if (n != u"default" && std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
    }
    return out;
}

// ResolveExport (16.2.1.6.3).
std::optional<std::pair<ModuleRecord*, std::u16string>> ModuleRecord::resolve_export(
    const std::u16string& name, std::set<std::pair<ModuleRecord*, std::u16string>>& seen) {
    if (!seen.insert({this, name}).second) return std::nullopt;  // a circular import request
    for (const auto& e : local_exports)
        if (e.export_name == name) return std::make_pair(this, e.local_name);
    for (const auto& e : indirect_exports) {
        if (e.export_name != name) continue;
        ModuleRecord* m = loaded.at(e.module_request);
        if (e.import_name == u"*") return std::make_pair(m, std::u16string(u"*namespace*"));
        return m->resolve_export(e.import_name, seen);
    }
    if (name == u"default") return std::nullopt;
    std::optional<std::pair<ModuleRecord*, std::u16string>> star;
    for (const auto& e : star_exports) {
        ModuleRecord* m = loaded.at(e.module_request);
        auto r = m->resolve_export(name, seen);
        if (r && !r->first) return r;  // ambiguous already
        if (!r) continue;
        if (!star) {
            star = r;
        } else if (star->first != r->first || star->second != r->second) {
            return std::make_pair(static_cast<ModuleRecord*>(nullptr), std::u16string());
        }
    }
    return star;
}

ModuleRecord* make_module(std::shared_ptr<const Program> program) {
    auto* m = heap().make<ModuleRecord>();
    m->url = program->url;
    m->program = program;
    auto request = [&](const std::u16string& s) {
        if (std::find(m->requested.begin(), m->requested.end(), s) == m->requested.end()) m->requested.push_back(s);
    };
    for (const auto& item : program->body) {
        if (item->kind == Node::Kind::Import) {
            request(static_cast<const ImportDeclaration*>(item.get())->specifier);
            continue;
        }
        if (item->kind != Node::Kind::Export) continue;
        auto* e = static_cast<const ExportDeclaration*>(item.get());
        if (!e->from.empty()) request(e->from);
        for (const auto& entry : e->entries) {
            if (e->star && entry.export_name.empty()) {
                m->star_exports.push_back({u"", e->from, u"*", u""});
            } else if (e->star) {
                m->indirect_exports.push_back({entry.export_name, e->from, u"*", u""});
            } else if (!e->from.empty()) {
                m->indirect_exports.push_back({entry.export_name, e->from, entry.local_name, u""});
            } else if (e->default_expression) {
                std::u16string local = u"*default*";
                const Node* d = e->default_expression.get();
                if (d->kind == Node::Kind::FunctionDeclaration) local = static_cast<const FunctionDeclaration*>(d)->function->name;
                if (d->kind == Node::Kind::ClassDeclaration) local = static_cast<const ClassDeclaration*>(d)->klass->name;
                m->local_exports.push_back({u"default", u"", u"", local});
            } else {
                // A local export of an imported name re-exports it.
                const ImportDeclaration::Entry* import_entry = nullptr;
                const ImportDeclaration* import_decl = find_import(*program, entry.local_name, &import_entry);
                if (import_decl && import_entry->import_name != u"*")
                    m->indirect_exports.push_back({entry.export_name, import_decl->specifier, import_entry->import_name, u""});
                else
                    m->local_exports.push_back({entry.export_name, u"", u"", entry.local_name});
            }
        }
    }
    return m;
}

Object* module_namespace(ModuleRecord* module) {
    if (module->namespace_object) return module->namespace_object;
    std::set<ModuleRecord*> seen;
    std::vector<std::u16string> names;
    for (const auto& n : module->exported_names(seen)) {
        std::set<std::pair<ModuleRecord*, std::u16string>> s;
        auto r = module->resolve_export(n, s);
        if (r && r->first) names.push_back(n);
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    module->namespace_object = heap().make<NamespaceObject>(module, std::move(names));
    return module->namespace_object;
}

namespace {

// LoadRequestedModules, done at once: every module the graph needs.
void load_graph(ModuleRecord* m, std::set<ModuleRecord*>& seen) {
    if (!seen.insert(m).second) return;
    for (const auto& specifier : m->requested) {
        if (!m->loaded.count(specifier)) m->loaded[specifier] = host().load_module(m->url, specifier);
        load_graph(m->loaded[specifier], seen);
    }
}

// InitializeEnvironment (16.2.1.6.4), each module once, dependencies
// first.
void link(ModuleRecord* m) {
    if (m->status != ModuleRecord::Status::New) return;
    m->status = ModuleRecord::Status::Linking;
    for (const auto& specifier : m->requested) link(m->loaded.at(specifier));
    for (const auto& e : m->indirect_exports) {
        std::set<std::pair<ModuleRecord*, std::u16string>> seen;
        auto r = m->resolve_export(e.export_name, seen);
        if (!r || !r->first)
            throw_syntax_error("The requested module '" + narrow(e.module_request) + "' does not provide an export named '" +
                               narrow(e.import_name) + "'");
    }
    Realm* realm = current_realm();
    auto* env = heap().make<ModuleEnvironment>(realm->global_env);
    m->env = env;
    const Program& p = *m->program;
    for (const auto& item : p.body) {
        if (item->kind != Node::Kind::Import) continue;
        auto* d = static_cast<const ImportDeclaration*>(item.get());
        ModuleRecord* imported = m->loaded.at(d->specifier);
        for (const auto& e : d->entries) {
            if (e.import_name == u"*") {
                env->create(e.local_name, false, Value(module_namespace(imported)));
                continue;
            }
            std::set<std::pair<ModuleRecord*, std::u16string>> seen;
            auto r = imported->resolve_export(e.import_name, seen);
            if (!r)
                throw_syntax_error("The requested module '" + narrow(d->specifier) + "' does not provide an export named '" +
                                   narrow(e.import_name) + "'");
            if (!r->first)
                throw_syntax_error("The requested module '" + narrow(d->specifier) +
                                   "' contains conflicting star exports for name '" + narrow(e.import_name) + "'");
            Binding b;
            b.module = r->first;
            b.target_name = r->second;
            b.is_mutable = false;
            env->bindings[e.local_name] = b;
        }
    }
    for (const auto& name : p.var_names)
        if (!env->find(name)) env->create(name, true, Value());
    for (const auto& l : p.scope.lexical) env->create(l.name, !l.is_const);
    for (const auto& e : m->local_exports)
        if (e.local_name == u"*default*" && !env->find(e.local_name)) env->create(e.local_name, false);
    Frame frame;
    frame.lexical = env;
    frame.variable = env;
    frame.module = m;
    frame.program = m->program;
    FrameScope scope(frame);
    for (const FunctionNode* f : p.hoisted_functions) {
        ScriptFunction* fo = instantiate_function(f, env, nullptr);
        env->create(f->name, true, Value(fo));
    }
    m->status = ModuleRecord::Status::Linked;
}

// InnerModuleEvaluation, simplified to one module after another: each
// module's dependencies, then its body, top-level await included.
void evaluate_module(ModuleRecord* m, Activation* activation, AsyncState* state) {
    if (m->status == ModuleRecord::Status::Evaluated) {
        if (!m->evaluation_error.is_empty()) throw ThrowCompletion{m->evaluation_error};
        return;
    }
    if (m->status == ModuleRecord::Status::Evaluating) return;
    m->status = ModuleRecord::Status::Evaluating;
    try {
        for (const auto& specifier : m->requested) evaluate_module(m->loaded.at(specifier), activation, state);
        Frame frame;
        frame.lexical = m->env;
        frame.variable = m->env;
        frame.module = m;
        frame.program = m->program;
        frame.activation = activation;
        frame.async_owner = state;
        FrameScope scope(frame);
        execute_list(m->program->body);
    } catch (const ThrowCompletion& e) {
        m->status = ModuleRecord::Status::Evaluated;
        m->evaluation_error = e.value;
        throw;
    }
    m->status = ModuleRecord::Status::Evaluated;
}

}  // namespace

Value run_module(ModuleRecord* module) {
    Realm* realm = current_realm();
    PromiseCapability cap = new_promise_capability(Value(realm->promise_constructor));
    auto* state = heap().make<AsyncState>();
    state->capability = cap;
    state->activation = std::make_unique<Activation>();
    Activation* a = state->activation.get();
    a->coroutine.set_body([module, a, state] {
        try {
            std::set<ModuleRecord*> seen;
            load_graph(module, seen);
            link(module);
            evaluate_module(module, a, state);
            a->threw = false;
            a->result = Value();
        } catch (const ThrowCompletion& e) {
            a->threw = true;
            a->result = e.value;
        }
        a->done = true;
        call(a->threw ? state->capability.reject : state->capability.resolve, Value(), Args(&a->result, 1));
    });
    // The module stays reachable from the state while it runs.
    state->keep_alive = module;
    start_async(state);
    return Value(cap.promise);
}

Value import_dynamically(const std::u16string& referrer_url, Value specifier) {
    Realm* realm = current_realm();
    PromiseCapability cap = new_promise_capability(Value(realm->promise_constructor));
    try {
        std::u16string spec = to_u16string(specifier);
        ModuleRecord* m = host().load_module(referrer_url, spec);
        Value done = run_module(m);
        NativeFunction* fulfilled = make_function(u"", 0, [](NativeFunction& self, Value, Args, Object*) -> Value {
            auto* module = static_cast<ModuleRecord*>(self.keep_alive);
            Value ns(module_namespace(module));
            return call(self.slots[0], Value(), Args(&ns, 1));
        });
        fulfilled->keep_alive = m;
        fulfilled->slots.push_back(cap.resolve);
        perform_promise_then(done.as_object(), Value(fulfilled), cap.reject, nullptr);
    } catch (const ThrowCompletion& e) {
        call(cap.reject, Value(), Args(&e.value, 1));
    }
    return Value(cap.promise);
}

}  // namespace js
