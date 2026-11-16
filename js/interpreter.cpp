// The tree-walking interpreter: the spec's runtime semantics, evaluated
// node by node.

#include <algorithm>
#include <cmath>

#include "js/interpreter_internal.h"
#include "js/parser.h"

namespace js {

thread_local Frame* t_frame = nullptr;

namespace {

Host* g_host = nullptr;

void async_generator_complete_step(GeneratorObject* gen, bool threw, Value value, bool done);
void async_generator_finished(GeneratorObject* gen);

// return from inside a generator, when it's resumed with return(): a
// completion that runs finally blocks on its way out.
struct ReturnRequest {
    Value value;
};

// An optional chain's short circuit, caught where the chain ends.
struct ShortCircuit {};

std::string narrow(const std::u16string& s) { return to_utf8(s); }

}  // namespace

Host& host() { return *g_host; }
void set_host(Host* h) { g_host = h; }

// ---- Environments ----

Binding* DeclarativeEnvironment::find(const std::u16string& name) {
    auto it = bindings.find(name);
    return it == bindings.end() ? nullptr : &it->second;
}

void DeclarativeEnvironment::create(const std::u16string& name, bool is_mutable, Value initial) {
    Binding b;
    b.value = initial;
    b.is_mutable = is_mutable;
    bindings[name] = b;
}

void DeclarativeEnvironment::trace(Tracer& t) {
    Environment::trace(t);
    for (auto& [name, b] : bindings) {
        t.mark(b.value);
        t.mark(b.module);
    }
}

void FunctionEnvironment::trace(Tracer& t) {
    DeclarativeEnvironment::trace(t);
    t.mark(this_value);
    t.mark(function);
    t.mark(new_target);
}

void GlobalEnvironment::trace(Tracer& t) {
    Environment::trace(t);
    t.mark(global);
    t.mark(global_this);
    t.mark(declarative);
}

PrivateName* PrivateEnvironment::resolve(const std::u16string& name) {
    for (PrivateEnvironment* e = this; e; e = e->outer)
        if (auto it = e->names.find(name); it != e->names.end()) return it->second;
    return nullptr;
}

void PrivateEnvironment::trace(Tracer& t) {
    t.mark(outer);
    for (auto& [n, p] : names) t.mark(p);
}

void ScriptFunction::trace(Tracer& t) {
    FunctionObject::trace(t);
    t.mark(env);
    t.mark(private_env);
    t.mark(home_object);
    t.mark(module);
    for (auto& f : fields) {
        t.mark(f.key.symbol);
        t.mark(f.private_name);
        t.mark(f.initialiser);
    }
    if (field_name) t.mark(field_name->symbol);
    for (auto& m : private_methods) {
        t.mark(m.name);
        t.mark(m.value);
        t.mark(m.getter);
        t.mark(m.setter);
    }
}

void Activation::trace(Tracer& t) {
    coroutine.trace_stack(t);
    t.mark(resume_value);
    t.mark(yielded);
    t.mark(result);
    t.mark(function);
    t.mark(lexical);
    t.mark(variable);
    for (const Value& v : args) t.mark(v);
}

void GeneratorObject::trace(Tracer& t) {
    Object::trace(t);
    if (activation) activation->trace(t);
    for (auto& r : queue) {
        t.mark(r.value);
        t.mark(r.promise);
        t.mark(r.resolve);
        t.mark(r.reject);
    }
}

GeneratorObject::GeneratorObject(Object* prototype, bool async) : Object(prototype), async(async) {}
GeneratorObject::~GeneratorObject() = default;

void GeneratorObject::finalise() {
    if (activation) activation->coroutine.abort();
}

void AsyncState::trace(Tracer& t) {
    if (activation) activation->trace(t);
    t.mark(capability.promise);
    t.mark(capability.resolve);
    t.mark(capability.reject);
    t.mark(keep_alive);
}

void AsyncState::finalise() {
    if (activation) activation->coroutine.abort();
}

void ModuleRecord::trace(Tracer& t) {
    t.mark(env);
    t.mark(namespace_object);
    t.mark(meta);
    t.mark(evaluation_error);
    for (auto& [k, m] : loaded) t.mark(m);
}

// ---- The call stack, for errors ----

std::vector<SourcePosition> current_stack() {
    std::vector<SourcePosition> out;
    for (Frame* f = t_frame; f && out.size() < 10; f = f->caller) {
        SourcePosition p;
        if (f->program) p.url = f->program->url;
        if (f->node) {
            p.line = f->node->line;
            p.column = f->node->column;
        }
        if (f->function)
            if (Property* name = f->function->properties.find(PropertyKey(u"name")); name && name->value.is_string())
                p.function = name->value.as_string()->text;
        out.push_back(p);
    }
    return out;
}

namespace {

// ---- Identifiers (9.1.2.1 ResolveBinding, and the references it gives) ----

Value read_binding(Binding& b, const std::u16string& name) {
    if (b.module) {
        if (b.target_name == u"*namespace*") return Value(module_namespace(b.module));
        Binding* target = b.module->env ? b.module->env->find(b.target_name) : nullptr;
        if (!target || target->value.is_empty())
            throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
        return read_binding(*target, b.target_name);
    }
    if (b.value.is_empty()) throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
    return b.value;
}

// The binding a name resolves to from an environment, or for a global
// object's property, the global environment. Null if unresolvable.
struct Resolved {
    Binding* binding = nullptr;
    GlobalEnvironment* global_object = nullptr;
};

Resolved resolve(const std::u16string& name, Environment* env) {
    for (Environment* e = env; e; e = e->outer) {
        if (auto* g = dynamic_cast<GlobalEnvironment*>(e)) {
            if (Binding* b = g->declarative->find(name)) return {b, nullptr};
            if (g->global->has_property(PropertyKey(name))) return {nullptr, g};
            return {};
        }
        if (Binding* b = e->find(name)) return {b, nullptr};
    }
    return {};
}

Value get_identifier(const std::u16string& name) {
    Resolved r = resolve(name, t_frame->lexical);
    if (r.binding) return read_binding(*r.binding, name);
    if (r.global_object) return r.global_object->global->get(PropertyKey(name));
    throw_reference_error(narrow(name) + " is not defined");
}

void set_identifier(const std::u16string& name, Value v) {
    Resolved r = resolve(name, t_frame->lexical);
    if (r.binding) {
        Binding& b = *r.binding;
        if (b.module || !b.is_mutable) {
            if (b.value.is_empty() && !b.module)
                throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
            throw_type_error("Assignment to constant variable.");
        }
        if (b.value.is_empty()) throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
        b.value = v;
        return;
    }
    if (r.global_object) {
        Object* g = r.global_object->global;
        if (!g->set(PropertyKey(name), v, Value(g)))
            throw_type_error("Cannot assign to read only property '" + narrow(name) + "' of object");
        return;
    }
    throw_reference_error(narrow(name) + " is not defined");
}

// InitializeReferencedBinding: a let, const, class or parameter
// binding's first value.
void initialise_binding(Environment* env, const std::u16string& name, Value v) {
    if (auto* g = dynamic_cast<GlobalEnvironment*>(env)) env = g->declarative;
    Binding* b = env->find(name);
    if (!b) throw_reference_error(narrow(name) + " is not defined");
    b->value = v;
}

// GetThisEnvironment (9.4.3).
Environment* this_environment() {
    for (Environment* e = t_frame->lexical; e; e = e->outer)
        if (e->has_this_binding()) return e;
    return nullptr;
}

Value resolve_this() {
    Environment* e = this_environment();
    if (auto* f = dynamic_cast<FunctionEnvironment*>(e)) {
        if (f->this_status == FunctionEnvironment::ThisStatus::Uninitialised)
            throw_reference_error("Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
        return f->this_value;
    }
    if (auto* g = dynamic_cast<GlobalEnvironment*>(e)) return Value(g->global_this);
    return Value();
}

// ---- Describing expressions, for error messages ----

std::u16string describe(const Node* n) {
    switch (n->kind) {
    case Node::Kind::Identifier: return static_cast<const Identifier*>(n)->name;
    case Node::Kind::This: return u"this";
    case Node::Kind::Super: return u"super";
    case Node::Kind::Member: {
        auto* m = static_cast<const Member*>(n);
        std::u16string object = describe(m->object.get());
        if (m->property.computed) return object + u"[...]";
        return object + u"." + m->property.name;
    }
    case Node::Kind::Call: return describe(static_cast<const Call*>(n)->callee.get()) + u"(...)";
    case Node::Kind::OptionalChain: return describe(static_cast<const OptionalChain*>(n)->expression.get());
    default: return u"(intermediate value)";
    }
}

std::string key_text(const PropertyKey& key) {
    if (key.is_symbol()) return "Symbol(" + narrow(key.symbol->description.value_or(u"")) + ")";
    return narrow(key.string);
}

// ---- Property access ----

Value get_property(Value base, const PropertyKey& key) {
    if (base.is_nullish())
        throw_type_error("Cannot read properties of " + narrow(to_u16string(base)) + " (reading '" + key_text(key) + "')");
    if (base.is_object()) return base.as_object()->get(key, base);
    // Primitives: their prototype's property, with the primitive as this.
    if (base.is_string()) {
        const std::u16string& s = base.as_string()->text;
        if (!key.is_symbol()) {
            if (key.string == u"length") return Value(static_cast<double>(s.size()));
            if (auto i = key.array_index(); i && *i < s.size()) return Value(make_string(std::u16string(1, s[*i])));
        }
        return current_realm()->string_prototype->get(key, base);
    }
    if (base.is_number()) return current_realm()->number_prototype->get(key, base);
    if (base.is_boolean()) return current_realm()->boolean_prototype->get(key, base);
    if (base.is_symbol()) return current_realm()->symbol_prototype->get(key, base);
    return to_object(base)->get(key, base);
}

void set_property(Value base, const PropertyKey& key, Value v) {
    if (base.is_nullish())
        throw_type_error("Cannot set properties of " + narrow(to_u16string(base)) + " (setting '" + key_text(key) + "')");
    Object* o = base.is_object() ? base.as_object() : to_object(base);
    if (!o->set(key, v, base)) {
        if (!base.is_object()) throw_type_error("Cannot create property '" + key_text(key) + "' on " + narrow(type_of(base)));
        throw_type_error("Cannot assign to read only property '" + key_text(key) + "' of object");
    }
}

// ---- Private names (7.3.27 onwards) ----

PrivateElement* find_private(Object* o, PrivateName* name) {
    for (auto& e : o->private_elements)
        if (e.name == name) return &e;
    return nullptr;
}

Value private_get(Value base, PrivateName* name) {
    PrivateElement* e = base.is_object() ? find_private(base.as_object(), name) : nullptr;
    if (!e) throw_type_error("Cannot read private member " + narrow(name->description) + " from an object whose class did not declare it");
    if (e->kind != PrivateElement::Kind::Accessor) return e->value;
    if (e->getter.is_undefined()) throw_type_error("'" + narrow(name->description) + "' was defined without a getter");
    return call(e->getter, base);
}

void private_set(Value base, PrivateName* name, Value v) {
    PrivateElement* e = base.is_object() ? find_private(base.as_object(), name) : nullptr;
    if (!e) throw_type_error("Cannot write private member " + narrow(name->description) + " to an object whose class did not declare it");
    if (e->kind == PrivateElement::Kind::Field) {
        e->value = v;
    } else if (e->kind == PrivateElement::Kind::Method) {
        throw_type_error("Private method is not writable");
    } else {
        if (e->setter.is_undefined()) throw_type_error("'" + narrow(name->description) + "' was defined without a setter");
        call(e->setter, base, Args(&v, 1));
    }
}

PrivateName* resolve_private(const std::u16string& name) {
    PrivateName* p = t_frame->privates ? t_frame->privates->resolve(name) : nullptr;
    if (!p) throw_syntax_error("Private field '" + narrow(name) + "' must be declared in an enclosing class");
    return p;
}

// ---- References (6.2.5) ----

struct Reference {
    enum class Kind { Binding, Property, Private, Super } kind;
    std::u16string name;
    Value base;
    PropertyKey key;
    PrivateName* private_name = nullptr;
    Value this_value;
};

PropertyKey evaluate_key(const PropertyName& p);

Object* super_base() {
    auto* env = dynamic_cast<FunctionEnvironment*>(this_environment());
    if (!env || !env->function || !env->function->home_object) throw_syntax_error("'super' keyword unexpected here");
    return env->function->home_object->get_prototype_of();
}

Reference evaluate_reference(const Node* n) {
    if (n->kind == Node::Kind::Identifier) return {Reference::Kind::Binding, static_cast<const Identifier*>(n)->name, {}, {}, nullptr, {}};
    if (n->kind == Node::Kind::Member) {
        auto* m = static_cast<const Member*>(n);
        if (m->object->kind == Node::Kind::Super) {
            Value this_value = resolve_this();
            PropertyKey key = evaluate_key(m->property);
            Object* base = super_base();
            return {Reference::Kind::Super, {}, Value(base), key, nullptr, this_value};
        }
        Value base = evaluate(m->object.get());
        if (m->optional && base.is_nullish()) throw ShortCircuit{};
        if (m->property.is_private) {
            return {Reference::Kind::Private, {}, base, {}, resolve_private(m->property.name), {}};
        }
        PropertyKey key;
        if (m->property.computed) {
            Value k = evaluate(m->property.computed.get());
            if (base.is_nullish())
                throw_type_error("Cannot read properties of " + narrow(to_u16string(base)) + " (reading '" +
                                 narrow(k.is_symbol() ? u"Symbol()" : to_u16string(k)) + "')");
            key = to_property_key(k);
        } else {
            key = PropertyKey(m->property.name);
        }
        return {Reference::Kind::Property, {}, base, key, nullptr, {}};
    }
    throw_syntax_error("Invalid left-hand side in assignment");
}

Value get_value(const Reference& r) {
    switch (r.kind) {
    case Reference::Kind::Binding: return get_identifier(r.name);
    case Reference::Kind::Property: return get_property(r.base, r.key);
    case Reference::Kind::Private: return private_get(r.base, r.private_name);
    case Reference::Kind::Super: return r.base.is_object() ? r.base.as_object()->get(r.key, r.this_value) : Value();
    }
    return Value();
}

void put_value(const Reference& r, Value v) {
    switch (r.kind) {
    case Reference::Kind::Binding: set_identifier(r.name, v); return;
    case Reference::Kind::Property: set_property(r.base, r.key, v); return;
    case Reference::Kind::Private: private_set(r.base, r.private_name, v); return;
    case Reference::Kind::Super:
        if (!r.base.is_object() || !r.base.as_object()->set(r.key, v, r.this_value))
            throw_type_error("Cannot assign to read only property '" + key_text(r.key) + "' of object");
        return;
    }
}

// ---- Functions ----

// The function kinds' prototypes for [[Prototype]].
Object* function_prototype_for(const FunctionNode* node) {
    Realm* realm = current_realm();
    if (node->is_async && node->is_generator) return realm->async_generator_function_prototype;
    if (node->is_generator) return realm->generator_function_prototype;
    if (node->is_async) return realm->async_function_prototype;
    return realm->function_prototype;
}

double expected_argument_count(const FunctionNode* node) {
    double n = 0;
    for (const auto& p : node->params) {
        if (p->kind == Node::Kind::AssignmentPattern || p->kind == Node::Kind::RestElement) break;
        n++;
    }
    return n;
}

bool is_anonymous_function_definition(const Node* n) {
    if (n->kind == Node::Kind::Function) {
        auto* f = static_cast<const FunctionNode*>(n);
        return f->name.empty() && !f->is_method;
    }
    if (n->kind == Node::Kind::Class) return static_cast<const ClassNode*>(n)->name.empty();
    return false;
}

Value evaluate_class(const ClassNode* c, const std::optional<PropertyKey>& binding_name, const PropertyKey& name);

// NamedEvaluation (8.4.5): an anonymous function or class takes the
// name it's assigned to.
Value evaluate_named(const Node* n, const PropertyKey& name) {
    if (!is_anonymous_function_definition(n)) return evaluate(n);
    if (n->kind == Node::Kind::Class) return evaluate_class(static_cast<const ClassNode*>(n), std::nullopt, name);
    ScriptFunction* f = instantiate_function(static_cast<const FunctionNode*>(n), t_frame->lexical, t_frame->privates);
    set_function_name(f, name);
    return Value(f);
}

}  // namespace

ScriptFunction* instantiate_function(const FunctionNode* node, Environment* env, PrivateEnvironment* privates) {
    Realm* realm = current_realm();
    auto* f = heap().make<ScriptFunction>(realm, function_prototype_for(node), node, env, privates, t_frame->program,
                                          t_frame->module);
    f->constructor = !node->is_arrow && !node->is_method && !node->is_generator && !node->is_async;
    f->define(u"length", Value(expected_argument_count(node)), kConfigurable);
    std::u16string name = node->name == u"*default*" ? u"default" : node->name;
    f->define(u"name", Value(make_string(name)), kConfigurable);
    if (node->is_generator) {
        Object* proto = make_object(node->is_async ? realm->async_generator_prototype : realm->generator_prototype);
        f->define(u"prototype", Value(proto), kWritable);
    } else if (f->constructor) {
        Object* proto = make_object();
        proto->define(u"constructor", Value(f));
        f->define(u"prototype", Value(proto), kWritable);
    }
    return f;
}

namespace {

// A named function expression's name, bound inside it.
ScriptFunction* instantiate_function_expression(const FunctionNode* node) {
    if (node->name.empty() || node->is_arrow) return instantiate_function(node, t_frame->lexical, t_frame->privates);
    auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
    ScriptFunction* f = instantiate_function(node, env, t_frame->privates);
    env->create(node->name, false, Value(f));
    return f;
}

// CreateUnmappedArgumentsObject (10.4.4.6).
Object* make_arguments(Args args) {
    Realm* realm = current_realm();
    auto* o = heap().make<SlotObject>(realm->object_prototype, ObjectKind::Arguments);
    o->define(u"length", Value(static_cast<double>(args.size())));
    for (size_t i = 0; i < args.size(); i++) o->define(PropertyKey(static_cast<uint32_t>(i)), args[i], kDefaultAttributes);
    o->define(symbols().iterator, Value(realm->array_prototype_values));
    o->define_accessor(u"callee", Value(realm->throw_type_error), Value(realm->throw_type_error), 0);
    return o;
}

void bind_pattern(const Node* target, Value v, Environment* initialise_in);

// IteratorBindingInitialization of formal parameters, over the
// arguments list.
void bind_parameters(const FunctionNode* node, Args args, Environment* env) {
    for (size_t i = 0; i < node->params.size(); i++) {
        const Node* p = node->params[i].get();
        if (p->kind == Node::Kind::RestElement) {
            ValueList rest;
            for (size_t k = i; k < args.size(); k++) rest.push_back(args[k]);
            bind_pattern(static_cast<const RestElement*>(p)->target.get(), Value(make_array(rest)), env);
            return;
        }
        bind_pattern(p, i < args.size() ? args[i] : Value(), env);
    }
}

// FunctionDeclarationInstantiation (10.2.11), in strict mode.
void instantiate_function_declarations(ScriptFunction* f, Args args, FunctionEnvironment* env) {
    const FunctionNode* node = f->node;
    for (const auto& name : node->param_names) env->create(name, true);
    bool has_parameter_expressions = !node->simple_params;
    bool arguments_needed = node->uses_arguments && !node->is_arrow &&
                            std::find(node->param_names.begin(), node->param_names.end(), u"arguments") ==
                                node->param_names.end();
    if (arguments_needed && !has_parameter_expressions) {
        for (const auto* h : node->hoisted_functions)
            if (h->name == u"arguments") arguments_needed = false;
        for (const auto& l : node->body_scope.lexical)
            if (l.name == u"arguments") arguments_needed = false;
    }
    if (arguments_needed) env->create(u"arguments", false, Value(make_arguments(args)));
    if (node->simple_params) {
        for (size_t i = 0; i < node->params.size(); i++)
            env->find(static_cast<const Identifier*>(node->params[i].get())->name)->value = i < args.size() ? args[i] : Value();
    } else {
        bind_parameters(node, args, env);
    }
    Environment* var_env = env;
    if (!has_parameter_expressions) {
        for (const auto& name : node->var_names)
            if (!env->find(name)) env->create(name, true, Value());
    } else {
        auto* separate = heap().make<DeclarativeEnvironment>(env);
        for (const auto& name : node->var_names) {
            Binding* param = env->find(name);
            separate->create(name, true, param ? param->value : Value());
        }
        var_env = separate;
        t_frame->variable = separate;
        t_frame->lexical = separate;
    }
    auto* var_decl = static_cast<DeclarativeEnvironment*>(var_env);
    for (const auto& l : node->body_scope.lexical) var_decl->create(l.name, !l.is_const);
    for (const FunctionNode* h : node->hoisted_functions)
        var_decl->find(h->name)->value = Value(instantiate_function(h, var_env, t_frame->privates));
}

void initialise_instance_elements(Object* o, ScriptFunction* constructor);

// The body, once its this is bound: the value it returns.
Value evaluate_body(ScriptFunction* f, Args args, FunctionEnvironment* env) {
    instantiate_function_declarations(f, args, env);
    const FunctionNode* node = f->node;
    if (node->expression_body)
        return f->field_name ? evaluate_named(node->expression_body.get(), *f->field_name)
                             : evaluate(node->expression_body.get());
    Completion c = execute_list(node->body);
    if (c.type == Completion::Type::Return) return c.value.is_empty() ? Value() : c.value;
    return Value();
}

Value class_default_constructor(ScriptFunction* f, Args args, FunctionEnvironment* env);

// PrepareForOrdinaryCall and OrdinaryCallEvaluateBody (10.2.1), for each
// kind of function.
Value ordinary_call(ScriptFunction* f, Value this_value, Args args, Object* new_target) {
    auto* env = heap().make<FunctionEnvironment>(f->env, f, new_target);
    const FunctionNode* node = f->node;
    if (node->is_arrow) {
        env->this_status = FunctionEnvironment::ThisStatus::Lexical;
    } else if (node->constructor != FunctionNode::Constructor::Derived || !new_target) {
        env->this_status = FunctionEnvironment::ThisStatus::Initialised;
        env->this_value = this_value;
    }
    Frame frame;
    frame.function = f;
    frame.lexical = env;
    frame.variable = env;
    frame.privates = f->private_env;
    frame.module = f->module;
    frame.program = f->program;
    frame.node = node;
    FrameScope scope(frame);

    if (f->default_constructor) return class_default_constructor(f, args, env);

    Realm* realm = current_realm();
    if (node->is_generator) {
        // FunctionDeclarationInstantiation now, the body on resumption.
        instantiate_function_declarations(f, args, env);
        Value proto = f->get(u"prototype");
        Object* fallback = node->is_async ? realm->async_generator_prototype : realm->generator_prototype;
        auto* gen = heap().make<GeneratorObject>(proto.is_object() ? proto.as_object() : fallback, node->is_async);
        auto act = std::make_unique<Activation>();
        Activation* a = act.get();
        a->function = f;
        a->lexical = frame.lexical;
        a->variable = frame.variable;
        gen->activation = std::move(act);
        a->coroutine.set_body([a, gen] {
            Frame body;
            body.function = a->function;
            body.lexical = a->lexical;
            body.variable = a->variable;
            body.privates = a->function->private_env;
            body.module = a->function->module;
            body.program = a->function->program;
            body.activation = a;
            body.async_owner = gen;
            FrameScope s(body);
            try {
                Completion c = execute_list(a->function->node->body);
                a->result = c.type == Completion::Type::Return && !c.value.is_empty() ? c.value : Value();
                a->threw = false;
            } catch (const ThrowCompletion& e) {
                a->result = e.value;
                a->threw = true;
            } catch (const ReturnRequest& r) {
                a->result = r.value;
                a->threw = false;
            }
            a->done = true;
            if (gen->async) async_generator_finished(gen);
        });
        return Value(gen);
    }
    if (node->is_async) {
        PromiseCapability cap = new_promise_capability(Value(realm->promise_constructor));
        auto* state = heap().make<AsyncState>();
        state->capability = cap;
        auto act = std::make_unique<Activation>();
        Activation* a = act.get();
        a->function = f;
        a->lexical = env;
        a->variable = env;
        a->args.assign(args.begin(), args.end());
        state->activation = std::move(act);
        a->coroutine.set_body([a, state] {
            Frame body;
            body.function = a->function;
            body.lexical = a->lexical;
            body.variable = a->variable;
            body.privates = a->function->private_env;
            body.module = a->function->module;
            body.program = a->function->program;
            body.activation = a;
            body.async_owner = state;
            FrameScope s(body);
            try {
                Value v = evaluate_body(a->function, a->args, static_cast<FunctionEnvironment*>(a->lexical));
                a->result = v;
                a->threw = false;
            } catch (const ThrowCompletion& e) {
                a->result = e.value;
                a->threw = true;
            }
            a->done = true;
            call(a->threw ? state->capability.reject : state->capability.resolve, Value(), Args(&a->result, 1));
        });
        start_async(state);
        return Value(cap.promise);
    }
    return evaluate_body(f, args, env);
}

}  // namespace

void start_async(AsyncState* state) { state->activation->coroutine.resume(); }

Value ScriptFunction::call(Value this_value, Args args) {
    if (node->is_class_constructor || default_constructor) {
        Property* name = properties.find(PropertyKey(u"name"));
        std::u16string n = name && name->value.is_string() ? name->value.as_string()->text : u"";
        throw_type_error("Class constructor " + narrow(n) + " cannot be invoked without 'new'");
    }
    return ordinary_call(this, this_value, args, nullptr);
}

// [[Construct]] (10.2.2).
Value ScriptFunction::construct(Args args, Object* new_target) {
    bool derived = node->constructor == FunctionNode::Constructor::Derived;
    Value this_argument;
    if (!derived) {
        Object* proto = get_prototype_from_constructor(new_target, &Realm::object_prototype);
        this_argument = Value(make_object(proto));
    }
    // The base case initialises the instance before the body runs.
    Value result;
    {
        auto* env = heap().make<FunctionEnvironment>(this->env, this, new_target);
        if (!derived) {
            env->this_status = FunctionEnvironment::ThisStatus::Initialised;
            env->this_value = this_argument;
        }
        Frame frame;
        frame.function = this;
        frame.lexical = env;
        frame.variable = env;
        frame.privates = private_env;
        frame.module = module;
        frame.program = program;
        frame.node = node;
        FrameScope scope(frame);
        if (!derived) initialise_instance_elements(this_argument.as_object(), this);
        result = default_constructor ? class_default_constructor(this, args, env) : evaluate_body(this, args, env);
        if (result.is_object()) return result;
        if (!derived) return this_argument;
        if (!result.is_undefined()) throw_type_error("Derived constructors may only return object or undefined");
        if (env->this_status != FunctionEnvironment::ThisStatus::Initialised)
            throw_reference_error("Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
        return env->this_value;
    }
}

namespace {

// ---- Classes (15.7) ----

// DefineField (7.3.33).
void define_field(Object* receiver, const ClassField& field) {
    Value value;
    if (field.initialiser.is_object()) value = call(field.initialiser, Value(receiver));
    if (field.private_name) {
        if (find_private(receiver, field.private_name))
            throw_type_error("Cannot initialize " + narrow(field.private_name->description) + " twice on the same object");
        receiver->private_elements.push_back({field.private_name, PrivateElement::Kind::Field, value, {}, {}});
    } else {
        create_data_property_or_throw(receiver, field.key, value);
    }
}

void add_private_method(Object* o, const PrivateElement& m) {
    if (find_private(o, m.name)) throw_type_error("Cannot initialize private methods of class twice on the same object");
    o->private_elements.push_back(m);
}

// InitializeInstanceElements (7.3.34).
void initialise_instance_elements(Object* o, ScriptFunction* constructor) {
    for (const auto& m : constructor->private_methods) add_private_method(o, m);
    for (const auto& f : constructor->fields) define_field(o, f);
}

// SuperCall (13.3.7.1).
Value super_call(Args args) {
    auto* env = dynamic_cast<FunctionEnvironment*>(this_environment());
    ScriptFunction* active = env->function;
    Object* super_constructor = active->get_prototype_of();
    if (!super_constructor || !super_constructor->is_constructor())
        throw_type_error("Super constructor is not a constructor");
    Value result = construct(Value(super_constructor), args, env->new_target);
    if (env->this_status == FunctionEnvironment::ThisStatus::Initialised)
        throw_reference_error("Super constructor may only be called once");
    env->this_status = FunctionEnvironment::ThisStatus::Initialised;
    env->this_value = result;
    initialise_instance_elements(result.as_object(), active);
    return result;
}

Value class_default_constructor(ScriptFunction* f, Args args, FunctionEnvironment*) {
    if (f->node->constructor == FunctionNode::Constructor::Derived) return super_call(args);
    return Value();
}

PropertyKey evaluate_key(const PropertyName& p) {
    if (p.computed) return to_property_key(evaluate(p.computed.get()));
    return PropertyKey(p.name);
}

FunctionNode& default_constructor_node(bool derived) {
    static FunctionNode base, sub;
    static bool init = [] {
        base.is_class_constructor = sub.is_class_constructor = true;
        base.constructor = FunctionNode::Constructor::Base;
        sub.constructor = FunctionNode::Constructor::Derived;
        return true;
    }();
    (void)init;
    return derived ? sub : base;
}

// ClassDefinitionEvaluation (15.7.14).
Value evaluate_class(const ClassNode* c, const std::optional<PropertyKey>& binding_name, const PropertyKey& name) {
    Realm* realm = current_realm();
    Environment* outer_env = t_frame->lexical;
    auto* class_env = heap().make<DeclarativeEnvironment>(outer_env);
    if (binding_name) class_env->create(binding_name->string, false);
    auto* privates = heap().make<PrivateEnvironment>(t_frame->privates);
    for (const auto& e : c->elements)
        if (e.key.is_private && !privates->names.count(e.key.name))
            privates->names[e.key.name] = heap().make<PrivateName>(e.key.name);

    Object* proto_parent = realm->object_prototype;
    Object* constructor_parent = realm->function_prototype;
    Environment* saved_lexical = t_frame->lexical;
    PrivateEnvironment* saved_privates = t_frame->privates;
    struct Restore {
        Environment*& l;
        PrivateEnvironment*& p;
        Environment* lv;
        PrivateEnvironment* pv;
        ~Restore() {
            l = lv;
            p = pv;
        }
    } restore{t_frame->lexical, t_frame->privates, saved_lexical, saved_privates};
    t_frame->lexical = class_env;
    if (c->superclass) {
        Value super_class = evaluate(c->superclass.get());
        if (super_class.is_null()) {
            proto_parent = nullptr;
        } else {
            if (!is_constructor(super_class))
                throw_type_error("Class extends value " + narrow(to_u16string(super_class.is_object() ? Value(make_string("[object]")) : super_class)) + " is not a constructor or null");
            Value p = super_class.as_object()->get(u"prototype");
            if (!p.is_object() && !p.is_null()) throw_type_error("Class extends value does not have valid prototype property");
            proto_parent = p.is_null() ? nullptr : p.as_object();
            constructor_parent = super_class.as_object();
        }
    }
    t_frame->privates = privates;
    Object* proto = heap().make<Object>(proto_parent);

    // The constructor.
    const FunctionNode* ctor_node = c->constructor ? c->constructor.get() : &default_constructor_node(c->superclass != nullptr);
    auto* f = heap().make<ScriptFunction>(realm, constructor_parent, ctor_node, class_env, privates, t_frame->program,
                                          t_frame->module);
    f->constructor = true;
    f->default_constructor = !c->constructor;
    f->home_object = proto;
    f->class_node = c;
    f->define(u"length", Value(expected_argument_count(ctor_node)), kConfigurable);
    std::u16string class_name = name.is_symbol() ? u"[" + name.symbol->description.value_or(u"") + u"]" : name.string;
    if (class_name == u"*default*") class_name = u"default";
    f->define(u"name", Value(make_string(class_name)), kConfigurable);
    f->define(u"prototype", Value(proto), 0);
    proto->define(u"constructor", Value(f));

    std::vector<ClassField> instance_fields;
    std::vector<std::pair<bool, ClassField>> static_items;  // (is a static block, field or block)
    std::vector<PrivateElement> instance_private, static_private;
    auto add_private_method_to = [](std::vector<PrivateElement>& list, PrivateElement m) {
        for (auto& existing : list) {
            if (existing.name == m.name && existing.kind == PrivateElement::Kind::Accessor &&
                m.kind == PrivateElement::Kind::Accessor) {
                if (!m.getter.is_undefined()) existing.getter = m.getter;
                if (!m.setter.is_undefined()) existing.setter = m.setter;
                return;
            }
        }
        list.push_back(std::move(m));
    };

    for (const ClassElement& e : c->elements) {
        Object* home = e.is_static ? static_cast<Object*>(f) : proto;
        auto* fn_node = static_cast<const FunctionNode*>(e.value.get());
        if (e.type == ClassElement::Type::StaticBlock) {
            ScriptFunction* block = instantiate_function(fn_node, class_env, privates);
            block->home_object = f;
            ClassField item;
            item.initialiser = Value(block);
            static_items.push_back({true, item});
            continue;
        }
        PrivateName* private_name = e.key.is_private ? privates->names.at(e.key.name) : nullptr;
        PropertyKey key = private_name ? PropertyKey(e.key.name) : evaluate_key(e.key);
        if (e.type == ClassElement::Type::Field) {
            ClassField field;
            field.key = key;
            field.private_name = private_name;
            if (fn_node->expression_body) {
                ScriptFunction* init = instantiate_function(fn_node, class_env, privates);
                init->home_object = home;
                init->field_name = key;
                field.initialiser = Value(init);
            }
            if (e.is_static) static_items.push_back({false, field});
            else instance_fields.push_back(field);
            continue;
        }
        ScriptFunction* method = instantiate_function(fn_node, class_env, privates);
        method->home_object = home;
        std::u16string prefix = e.type == ClassElement::Type::Getter ? u"get" : e.type == ClassElement::Type::Setter ? u"set" : u"";
        set_function_name(method, key, prefix);
        if (private_name) {
            PrivateElement pe{private_name, PrivateElement::Kind::Method, Value(method), {}, {}};
            if (e.type != ClassElement::Type::Method) {
                pe.kind = PrivateElement::Kind::Accessor;
                pe.value = Value();
                (e.type == ClassElement::Type::Getter ? pe.getter : pe.setter) = Value(method);
            }
            add_private_method_to(e.is_static ? static_private : instance_private, pe);
            continue;
        }
        if (e.type == ClassElement::Type::Method) {
            define_property_or_throw(home, key, Descriptor::data(Value(method), kWritable | kConfigurable));
        } else {
            Descriptor d;
            (e.type == ClassElement::Type::Getter ? d.get : d.set) = Value(method);
            d.enumerable = false;
            d.configurable = true;
            define_property_or_throw(home, key, d);
        }
    }
    if (binding_name) class_env->find(binding_name->string)->value = Value(f);
    f->fields = std::move(instance_fields);
    f->private_methods = std::move(instance_private);
    for (const auto& m : static_private) add_private_method(f, m);
    for (const auto& [is_block, item] : static_items) {
        if (is_block) call(item.initialiser, Value(f));
        else define_field(f, item);
    }
    return Value(f);
}

// ---- Patterns: BindingInitialization and destructuring assignment ----

// CopyDataProperties (7.3.25).
void copy_data_properties(Object* target, Value source, const std::vector<PropertyKey>& excluded) {
    if (source.is_nullish()) return;
    Object* from = to_object(source);
    for (const PropertyKey& key : from->own_property_keys()) {
        if (std::find(excluded.begin(), excluded.end(), key) != excluded.end()) continue;
        auto desc = from->get_own_property(key);
        if (desc && desc->enumerable.value_or(false)) create_data_property_or_throw(target, key, from->get(key, Value(from)));
    }
}

// Puts a value where a pattern's leaf says: initialising a binding when
// initialise_in is set, else assigning.
void assign_leaf(const Node* target, Value v, Environment* initialise_in) {
    if (target->kind == Node::Kind::Identifier) {
        const auto& name = static_cast<const Identifier*>(target)->name;
        if (initialise_in) initialise_binding(initialise_in, name, v);
        else set_identifier(name, v);
        return;
    }
    put_value(evaluate_reference(target), v);
}

std::optional<PropertyKey> name_of_target(const Node* target) {
    if (target->kind == Node::Kind::Identifier) return PropertyKey(static_cast<const Identifier*>(target)->name);
    return std::nullopt;
}

void bind_pattern(const Node* target, Value v, Environment* initialise_in) {
    switch (target->kind) {
    case Node::Kind::AssignmentPattern: {
        auto* a = static_cast<const AssignmentPattern*>(target);
        if (v.is_undefined()) {
            auto name = name_of_target(a->target.get());
            v = name ? evaluate_named(a->default_value.get(), *name) : evaluate(a->default_value.get());
        }
        bind_pattern(a->target.get(), v, initialise_in);
        return;
    }
    case Node::Kind::ObjectPattern: {
        auto* p = static_cast<const ObjectPattern*>(target);
        if (v.is_nullish()) throw_type_error("Cannot destructure '" + narrow(to_u16string(v)) + "' as it is " + narrow(to_u16string(v)) + ".");
        std::vector<PropertyKey> seen;
        for (const auto& prop : p->properties) {
            PropertyKey key = evaluate_key(prop.key);
            seen.push_back(key);
            const Node* value_target = prop.value.get();
            // A member target's reference comes before the value.
            if (value_target->kind == Node::Kind::Member && !initialise_in) {
                Reference r = evaluate_reference(value_target);
                put_value(r, get_v(v, key));
                continue;
            }
            if (value_target->kind == Node::Kind::AssignmentPattern &&
                static_cast<const AssignmentPattern*>(value_target)->target->kind == Node::Kind::Member && !initialise_in) {
                auto* a = static_cast<const AssignmentPattern*>(value_target);
                Reference r = evaluate_reference(a->target.get());
                Value got = get_v(v, key);
                if (got.is_undefined()) got = evaluate(a->default_value.get());
                put_value(r, got);
                continue;
            }
            bind_pattern(value_target, get_v(v, key), initialise_in);
        }
        if (p->rest) {
            Object* rest = make_object();
            copy_data_properties(rest, v, seen);
            if (p->rest->kind == Node::Kind::Member && !initialise_in) put_value(evaluate_reference(p->rest.get()), Value(rest));
            else bind_pattern(p->rest.get(), Value(rest), initialise_in);
        }
        return;
    }
    case Node::Kind::ArrayPattern: {
        auto* p = static_cast<const ArrayPattern*>(target);
        IteratorRecord it = get_iterator(v);
        try {
            for (const auto& element : p->elements) {
                std::optional<Reference> ref;
                const Node* leaf = element.get();
                if (leaf && !initialise_in) {
                    const Node* inner = leaf->kind == Node::Kind::AssignmentPattern ? static_cast<const AssignmentPattern*>(leaf)->target.get() : leaf;
                    if (inner->kind == Node::Kind::Member) ref = evaluate_reference(inner);
                }
                Value value;
                if (!it.done) {
                    std::optional<Value> next = iterator_step_value(it);
                    if (next) value = *next;
                }
                if (!leaf) continue;
                if (ref) {
                    if (leaf->kind == Node::Kind::AssignmentPattern && value.is_undefined())
                        value = evaluate(static_cast<const AssignmentPattern*>(leaf)->default_value.get());
                    put_value(*ref, value);
                } else {
                    bind_pattern(leaf, value, initialise_in);
                }
            }
            if (p->rest) {
                std::optional<Reference> ref;
                if (p->rest->kind == Node::Kind::Member && !initialise_in) ref = evaluate_reference(p->rest.get());
                ValueList rest;
                while (!it.done)
                    if (auto next = iterator_step_value(it)) rest.push_back(*next);
                Value array(make_array(rest));
                if (ref) put_value(*ref, array);
                else bind_pattern(p->rest.get(), array, initialise_in);
            }
        } catch (const ThrowCompletion&) {
            if (!it.done) iterator_close_on_throw(it);
            throw;
        }
        if (!it.done) iterator_close(it);
        return;
    }
    default: assign_leaf(target, v, initialise_in); return;
    }
}

// ---- Operators ----

double exponentiate(double base, double exponent) {
    if (std::isnan(exponent)) return NAN;
    if ((base == 1 || base == -1) && std::isinf(exponent)) return NAN;
    return std::pow(base, exponent);
}

// IsLessThan (7.2.13): true, false, or nullopt for undefined (a NaN).
std::optional<bool> is_less_than(Value x, Value y, bool left_first) {
    Value px, py;
    if (left_first) {
        px = to_primitive(x, Hint::Number);
        py = to_primitive(y, Hint::Number);
    } else {
        py = to_primitive(y, Hint::Number);
        px = to_primitive(x, Hint::Number);
    }
    if (px.is_string() && py.is_string()) return px.as_string()->text < py.as_string()->text;
    double nx = to_number(px), ny = to_number(py);
    if (std::isnan(nx) || std::isnan(ny)) return std::nullopt;
    return nx < ny;
}

Value apply_operator(const std::u16string& op, Value l, Value r) {
    if (op == u"+") {
        Value lp = to_primitive(l), rp = to_primitive(r);
        if (lp.is_string() || rp.is_string()) return Value(make_string(to_u16string(lp) + to_u16string(rp)));
        return Value(to_number(lp) + to_number(rp));
    }
    if (op == u"-") return Value(to_number(l) - to_number(r));
    if (op == u"*") return Value(to_number(l) * to_number(r));
    if (op == u"/") return Value(to_number(l) / to_number(r));
    if (op == u"%") {
        double a = to_number(l), b = to_number(r);
        if (std::isinf(b) && std::isfinite(a)) return Value(a);
        return Value(std::fmod(a, b));
    }
    if (op == u"**") return Value(exponentiate(to_number(l), to_number(r)));
    if (op == u"<<") return Value(static_cast<double>(static_cast<int32_t>(static_cast<uint32_t>(to_int32(l)) << (to_uint32(r) & 31))));
    if (op == u">>") return Value(static_cast<double>(to_int32(l) >> (to_uint32(r) & 31)));
    if (op == u">>>") return Value(static_cast<double>(to_uint32(l) >> (to_uint32(r) & 31)));
    if (op == u"&") return Value(static_cast<double>(to_int32(l) & to_int32(r)));
    if (op == u"|") return Value(static_cast<double>(to_int32(l) | to_int32(r)));
    if (op == u"^") return Value(static_cast<double>(to_int32(l) ^ to_int32(r)));
    throw_syntax_error("Unknown operator");
}

Value evaluate_binary(const Binary* b) {
    const auto& op = b->op;
    Value l = evaluate(b->left.get());
    Value r = evaluate(b->right.get());
    if (op == u"===") return Value(is_strictly_equal(l, r));
    if (op == u"!==") return Value(!is_strictly_equal(l, r));
    if (op == u"==") return Value(is_loosely_equal(l, r));
    if (op == u"!=") return Value(!is_loosely_equal(l, r));
    if (op == u"<") return Value(is_less_than(l, r, true).value_or(false));
    if (op == u">") return Value(is_less_than(r, l, false).value_or(false));
    if (op == u"<=") {
        auto v = is_less_than(r, l, false);
        return Value(v.has_value() && !*v);
    }
    if (op == u">=") {
        auto v = is_less_than(l, r, true);
        return Value(v.has_value() && !*v);
    }
    if (op == u"instanceof") return Value(instance_of(l, r));
    if (op == u"in") {
        if (!r.is_object())
            throw_type_error("Cannot use 'in' operator to search for '" + narrow(l.is_symbol() ? u"Symbol()" : to_u16string(l)) +
                             "' in " + narrow(r.is_string() ? r.as_string()->text : to_u16string(r)));
        return Value(r.as_object()->has_property(to_property_key(l)));
    }
    return apply_operator(op, l, r);
}

// ---- Calls ----

ValueList evaluate_arguments(const NodeList& args) {
    ValueList out;
    for (const auto& a : args) {
        if (a->kind == Node::Kind::Spread) {
            Value iterable = evaluate(static_cast<const Spread*>(a.get())->argument.get());
            IteratorRecord it = get_iterator(iterable);
            while (auto v = iterator_step_value(it)) out.push_back(*v);
        } else {
            out.push_back(evaluate(a.get()));
        }
    }
    return out;
}

Value evaluate_call(const Call* c) {
    const Node* callee = c->callee.get();
    if (callee->kind == Node::Kind::Super) {
        ValueList args = evaluate_arguments(c->arguments);
        return super_call(args);
    }
    Value f, this_value;
    if (callee->kind == Node::Kind::Member) {
        Reference r = evaluate_reference(callee);
        f = get_value(r);
        this_value = r.kind == Reference::Kind::Super ? r.this_value : r.base;
    } else if (callee->kind == Node::Kind::OptionalChain) {
        // (a?.b)() keeps a?.b's this.
        try {
            auto* inner = static_cast<const OptionalChain*>(callee)->expression.get();
            if (inner->kind == Node::Kind::Member) {
                Reference r = evaluate_reference(inner);
                f = get_value(r);
                this_value = r.base;
            } else {
                f = evaluate(inner);
            }
        } catch (const ShortCircuit&) {
            f = Value();
        }
    } else {
        f = evaluate(callee);
    }
    if (c->optional && f.is_nullish()) throw ShortCircuit{};
    ValueList args = evaluate_arguments(c->arguments);
    if (!is_callable(f)) throw_type_error(narrow(describe(callee)) + " is not a function");
    t_frame->node = c;
    return call(f, this_value, args);
}

// GetTemplateObject (13.2.8.4): one frozen array per site.
Object* template_object(const TemplateLiteral* t) {
    Realm* realm = current_realm();
    auto it = realm->template_registry.find(t);
    if (it != realm->template_registry.end()) return it->second;
    ValueList cooked, raw;
    for (size_t i = 0; i < t->cooked.size(); i++) {
        cooked.push_back(t->cooked_invalid[i] ? Value() : Value(make_string(t->cooked[i])));
        raw.push_back(Value(make_string(t->raw[i])));
    }
    ArrayObject* template_array = make_array(cooked);
    ArrayObject* raw_array = make_array(raw);
    set_integrity_level(raw_array, true);
    template_array->define(u"raw", Value(raw_array), 0);
    set_integrity_level(template_array, true);
    realm->template_registry[t] = template_array;
    return template_array;
}

// ---- Object literals (13.2.5) ----

Value evaluate_object(const ObjectLiteral* o) {
    Object* obj = make_object();
    for (const auto& p : o->properties) {
        switch (p.type) {
        case ObjectProperty::Type::Spread: copy_data_properties(obj, evaluate(p.value.get()), {}); break;
        case ObjectProperty::Type::Shorthand:
            if (p.value->kind == Node::Kind::Assign) throw_syntax_error("Invalid shorthand property initializer");
            create_data_property_or_throw(obj, PropertyKey(p.key.name), evaluate(p.value.get()));
            break;
        case ObjectProperty::Type::Value: {
            PropertyKey key = evaluate_key(p.key);
            if (!p.key.computed && p.key.name == u"__proto__") {
                Value v = evaluate(p.value.get());
                if (v.is_object() || v.is_null()) obj->set_prototype_of(v.is_null() ? nullptr : v.as_object());
                break;
            }
            Value v = evaluate_named(p.value.get(), key);
            create_data_property_or_throw(obj, key, v);
            break;
        }
        case ObjectProperty::Type::Method:
        case ObjectProperty::Type::Getter:
        case ObjectProperty::Type::Setter: {
            PropertyKey key = evaluate_key(p.key);
            ScriptFunction* f = instantiate_function(static_cast<const FunctionNode*>(p.value.get()), t_frame->lexical, t_frame->privates);
            f->home_object = obj;
            if (p.type == ObjectProperty::Type::Method) {
                set_function_name(f, key);
                define_property_or_throw(obj, key, Descriptor::data(Value(f)));
            } else {
                set_function_name(f, key, p.type == ObjectProperty::Type::Getter ? u"get" : u"set");
                Descriptor d;
                (p.type == ObjectProperty::Type::Getter ? d.get : d.set) = Value(f);
                d.enumerable = true;
                d.configurable = true;
                define_property_or_throw(obj, key, d);
            }
            break;
        }
        }
    }
    return Value(obj);
}

// ---- Generators: yield and yield* (15.5.5) ----

Activation* current_activation() {
    Activation* a = t_frame->activation;
    if (!a) throw_syntax_error("yield or await outside a generator or async function");
    return a;
}

bool in_async_generator() {
    return t_frame->async_owner && dynamic_cast<GeneratorObject*>(t_frame->async_owner) &&
           static_cast<GeneratorObject*>(t_frame->async_owner)->async;
}

// GeneratorYield: suspends with a value, giving what it's resumed with,
// or throwing it, or a return request.
Value generator_yield(Value value, bool raw) {
    Activation* a = current_activation();
    a->yielded = value;
    a->yield_raw = raw;
    a->coroutine.suspend();
    if (a->resume_kind == Resumption::Throw) throw ThrowCompletion{a->resume_value};
    if (a->resume_kind == Resumption::Return) throw ReturnRequest{a->resume_value};
    return a->resume_value;
}

// AsyncGeneratorYield (27.6.3.8): completes the request at the queue's
// front, then goes on with the next request if one's waiting, else
// suspends until one comes.
Value async_generator_yield(Value value) {
    value = await_value(value);
    Activation* a = current_activation();
    auto* gen = static_cast<GeneratorObject*>(t_frame->async_owner);
    async_generator_complete_step(gen, false, value, false);
    if (!gen->queue.empty()) {
        a->resume_kind = gen->queue.front().kind;
        a->resume_value = gen->queue.front().value;
    } else {
        gen->state = GeneratorObject::State::SuspendedYield;
        a->coroutine.suspend();
    }
    if (a->resume_kind == Resumption::Throw) throw ThrowCompletion{a->resume_value};
    if (a->resume_kind == Resumption::Return) {
        // A return request awaits its value first (27.6.3.8 step 9).
        Value awaited = await_value(a->resume_value);
        throw ReturnRequest{awaited};
    }
    return a->resume_value;
}

Value evaluate_yield(const Yield* y) {
    bool async = in_async_generator();
    if (!y->delegate) {
        Value v = y->argument ? evaluate(y->argument.get()) : Value();
        return async ? async_generator_yield(v) : generator_yield(create_iter_result(v, false), true);
    }
    // yield* (15.5.5 step 7 onwards).
    Value iterable = evaluate(y->argument.get());
    IteratorRecord it = get_iterator(iterable, async);
    Resumption kind = Resumption::Next;
    Value received;
    for (;;) {
        Value inner_result;
        if (kind == Resumption::Next) {
            inner_result = call(it.next_method, Value(it.iterator), Args(&received, 1));
        } else if (kind == Resumption::Throw) {
            Value thrower = get_method(Value(it.iterator), u"throw");
            if (thrower.is_undefined()) {
                if (async) {
                    Value ret = get_method(Value(it.iterator), u"return");
                    if (!ret.is_undefined()) await_value(call(ret, Value(it.iterator)));
                } else {
                    iterator_close(it);
                }
                throw_type_error("The iterator does not provide a 'throw' method");
            }
            inner_result = call(thrower, Value(it.iterator), Args(&received, 1));
        } else {
            Value ret = get_method(Value(it.iterator), u"return");
            if (ret.is_undefined()) {
                if (async) received = await_value(received);
                throw ReturnRequest{received};
            }
            inner_result = call(ret, Value(it.iterator), Args(&received, 1));
        }
        if (async) inner_result = await_value(inner_result);
        if (!inner_result.is_object()) throw_type_error("Iterator result is not an object");
        bool done = to_boolean(inner_result.as_object()->get(u"done"));
        if (done) {
            Value v = inner_result.as_object()->get(u"value");
            if (kind == Resumption::Return) throw ReturnRequest{v};
            return v;
        }
        // Pass the inner result through, and see what comes back.
        Activation* a = current_activation();
        try {
            if (async) {
                received = async_generator_yield(inner_result.as_object()->get(u"value"));
            } else {
                received = generator_yield(inner_result, true);
            }
            kind = Resumption::Next;
        } catch (const ThrowCompletion& e) {
            kind = Resumption::Throw;
            received = e.value;
        } catch (const ReturnRequest& r) {
            kind = Resumption::Return;
            received = r.value;
        }
        (void)a;
    }
}

}  // namespace

// Await (27.7.5.3).
Value await_value(Value v) {
    Activation* a = current_activation();
    Cell* owner = t_frame->async_owner;
    Realm* realm = current_realm();
    Object* promise = promise_resolve(realm->promise_constructor, v);
    auto resume = [a](Resumption kind) {
        return [a, kind](NativeFunction& self, Value, Args args, Object*) -> Value {
            (void)self;
            a->resume_kind = kind;
            a->resume_value = arg(args, 0);
            a->coroutine.resume();
            return Value();
        };
    };
    NativeFunction* on_fulfilled = make_function(u"", 1, resume(Resumption::Next));
    NativeFunction* on_rejected = make_function(u"", 1, resume(Resumption::Throw));
    // The functions keep the coroutine's owner alive while they wait.
    on_fulfilled->keep_alive = owner;
    on_rejected->keep_alive = owner;
    perform_promise_then(promise, Value(on_fulfilled), Value(on_rejected), nullptr);
    a->coroutine.suspend();
    if (a->resume_kind == Resumption::Throw) throw ThrowCompletion{a->resume_value};
    return a->resume_value;
}

namespace {

// ---- Expressions ----

Value evaluate_update(const Update* u) {
    Reference r = evaluate_reference(u->argument.get());
    double old = to_number(get_value(r));
    double now = u->increment ? old + 1 : old - 1;
    put_value(r, Value(now));
    return Value(u->prefix ? now : old);
}

Value evaluate_assign(const Assign* a) {
    const auto& op = a->op;
    const Node* target = a->target.get();
    if (op == u"=") {
        if (target->kind == Node::Kind::ObjectPattern || target->kind == Node::Kind::ArrayPattern) {
            Value v = evaluate(a->value.get());
            bind_pattern(target, v, nullptr);
            return v;
        }
        Reference r = evaluate_reference(target);
        Value v = target->kind == Node::Kind::Identifier
                      ? evaluate_named(a->value.get(), PropertyKey(static_cast<const Identifier*>(target)->name))
                      : evaluate(a->value.get());
        put_value(r, v);
        return v;
    }
    Reference r = evaluate_reference(target);
    Value current = get_value(r);
    if (op == u"&&=" || op == u"||=" || op == u"?\?=") {
        bool keep = op == u"&&=" ? !to_boolean(current) : op == u"||=" ? to_boolean(current) : !current.is_nullish();
        if (keep) return current;
        Value v = target->kind == Node::Kind::Identifier
                      ? evaluate_named(a->value.get(), PropertyKey(static_cast<const Identifier*>(target)->name))
                      : evaluate(a->value.get());
        put_value(r, v);
        return v;
    }
    Value rhs = evaluate(a->value.get());
    Value v = apply_operator(op.substr(0, op.size() - 1), current, rhs);
    put_value(r, v);
    return v;
}

Value evaluate_unary(const Unary* u) {
    const auto& op = u->op;
    if (op == u"typeof") {
        if (u->argument->kind == Node::Kind::Identifier) {
            const auto& name = static_cast<const Identifier*>(u->argument.get())->name;
            Resolved r = resolve(name, t_frame->lexical);
            if (!r.binding && !r.global_object) return Value(make_string("undefined"));
        }
        return Value(make_string(type_of(evaluate(u->argument.get()))));
    }
    if (op == u"delete") {
        const Node* arg = u->argument.get();
        if (arg->kind == Node::Kind::OptionalChain) {
            try {
                arg = static_cast<const OptionalChain*>(arg)->expression.get();
                if (arg->kind != Node::Kind::Member) {
                    evaluate(arg);
                    return Value(true);
                }
                Reference r = evaluate_reference(arg);
                Object* o = to_object(r.base);
                if (!o->delete_property(r.key)) throw_type_error("Cannot delete property '" + key_text(r.key) + "'");
                return Value(true);
            } catch (const ShortCircuit&) {
                return Value(true);
            }
        }
        if (arg->kind != Node::Kind::Member) {
            evaluate(arg);
            return Value(true);
        }
        Reference r = evaluate_reference(arg);
        if (r.kind == Reference::Kind::Super) throw_reference_error("Unsupported reference to 'super'");
        Object* o = to_object(r.base);
        if (!o->delete_property(r.key)) throw_type_error("Cannot delete property '" + key_text(r.key) + "' of object");
        return Value(true);
    }
    Value v = evaluate(u->argument.get());
    if (op == u"!") return Value(!to_boolean(v));
    if (op == u"void") return Value();
    if (op == u"-") return Value(-to_number(v));
    if (op == u"+") return Value(to_number(v));
    if (op == u"~") return Value(static_cast<double>(~to_int32(v)));
    throw_syntax_error("Unknown operator");
}

}  // namespace

Value evaluate(const Node* n) {
    switch (n->kind) {
    case Node::Kind::Number: return Value(static_cast<const NumberLiteral*>(n)->value);
    case Node::Kind::String: return Value(make_string(static_cast<const StringLiteral*>(n)->value));
    case Node::Kind::Boolean: return Value(static_cast<const BooleanLiteral*>(n)->value);
    case Node::Kind::Null: return Value::null();
    case Node::Kind::Identifier: return get_identifier(static_cast<const Identifier*>(n)->name);
    case Node::Kind::This: return resolve_this();
    case Node::Kind::Template: {
        auto* t = static_cast<const TemplateLiteral*>(n);
        std::u16string out = t->cooked[0];
        for (size_t i = 0; i < t->expressions.size(); i++) {
            Value v = evaluate(t->expressions[i].get());
            if (v.is_symbol()) throw_type_error("Cannot convert a Symbol value to a string");
            out += to_u16string(v);
            out += t->cooked[i + 1];
        }
        return Value(make_string(std::move(out)));
    }
    case Node::Kind::TaggedTemplate: {
        auto* t = static_cast<const TaggedTemplate*>(n);
        Value f, this_value;
        if (t->tag->kind == Node::Kind::Member) {
            Reference r = evaluate_reference(t->tag.get());
            f = get_value(r);
            this_value = r.kind == Reference::Kind::Super ? r.this_value : r.base;
        } else {
            f = evaluate(t->tag.get());
        }
        ValueList args{Value(template_object(t->quasi.get()))};
        for (const auto& e : t->quasi->expressions) args.push_back(evaluate(e.get()));
        if (!is_callable(f)) throw_type_error(narrow(describe(t->tag.get())) + " is not a function");
        return call(f, this_value, args);
    }
    case Node::Kind::RegExp: {
        auto* r = static_cast<const RegExpLiteral*>(n);
        return regexp_create(Value(make_string(r->pattern)), Value(make_string(r->flags)));
    }
    case Node::Kind::Array: {
        auto* a = static_cast<const ArrayLiteral*>(n);
        ArrayObject* array = make_array();
        for (const auto& e : a->elements) {
            if (!e) {
                array->elements.push_back(Value::empty());
                array->length++;
            } else if (e->kind == Node::Kind::Spread) {
                IteratorRecord it = get_iterator(evaluate(static_cast<const Spread*>(e.get())->argument.get()));
                while (auto v = iterator_step_value(it)) array->push(*v);
            } else {
                array->push(evaluate(e.get()));
            }
        }
        return Value(array);
    }
    case Node::Kind::Object: return evaluate_object(static_cast<const ObjectLiteral*>(n));
    case Node::Kind::Function: return Value(instantiate_function_expression(static_cast<const FunctionNode*>(n)));
    case Node::Kind::Class: {
        auto* c = static_cast<const ClassNode*>(n);
        std::optional<PropertyKey> binding;
        if (!c->name.empty()) binding = PropertyKey(c->name);
        return evaluate_class(c, binding, PropertyKey(c->name));
    }
    case Node::Kind::Unary: return evaluate_unary(static_cast<const Unary*>(n));
    case Node::Kind::Update: return evaluate_update(static_cast<const Update*>(n));
    case Node::Kind::Binary: return evaluate_binary(static_cast<const Binary*>(n));
    case Node::Kind::Logical: {
        auto* l = static_cast<const Logical*>(n);
        Value left = evaluate(l->left.get());
        if (l->op == u"&&") return to_boolean(left) ? evaluate(l->right.get()) : left;
        if (l->op == u"||") return to_boolean(left) ? left : evaluate(l->right.get());
        return left.is_nullish() ? evaluate(l->right.get()) : left;
    }
    case Node::Kind::Assign: return evaluate_assign(static_cast<const Assign*>(n));
    case Node::Kind::Conditional: {
        auto* c = static_cast<const Conditional*>(n);
        return to_boolean(evaluate(c->test.get())) ? evaluate(c->consequent.get()) : evaluate(c->alternate.get());
    }
    case Node::Kind::Call: return evaluate_call(static_cast<const Call*>(n));
    case Node::Kind::New: {
        auto* nw = static_cast<const New*>(n);
        Value f = evaluate(nw->callee.get());
        ValueList args = evaluate_arguments(nw->arguments);
        if (!is_constructor(f)) throw_type_error(narrow(describe(nw->callee.get())) + " is not a constructor");
        t_frame->node = n;
        return construct(f, args);
    }
    case Node::Kind::Member: {
        Reference r = evaluate_reference(n);
        return get_value(r);
    }
    case Node::Kind::OptionalChain:
        try {
            return evaluate(static_cast<const OptionalChain*>(n)->expression.get());
        } catch (const ShortCircuit&) {
            return Value();
        }
    case Node::Kind::Sequence: {
        Value v;
        for (const auto& e : static_cast<const Sequence*>(n)->expressions) v = evaluate(e.get());
        return v;
    }
    case Node::Kind::Yield: return evaluate_yield(static_cast<const Yield*>(n));
    case Node::Kind::Await: return await_value(evaluate(static_cast<const Await*>(n)->argument.get()));
    case Node::Kind::NewTarget: {
        auto* env = dynamic_cast<FunctionEnvironment*>(this_environment());
        return env && env->new_target ? Value(env->new_target) : Value();
    }
    case Node::Kind::ImportMeta: {
        ModuleRecord* m = t_frame->module;
        if (!m) return Value();
        if (!m->meta) {
            m->meta = heap().make<Object>(nullptr);
            m->meta->define(u"url", Value(make_string(m->url)), kDefaultAttributes);
        }
        return Value(m->meta);
    }
    case Node::Kind::ImportCall: {
        Value specifier = evaluate(static_cast<const ImportCall*>(n)->specifier.get());
        std::u16string referrer = t_frame->program ? t_frame->program->url : u"";
        return import_dynamically(referrer, specifier);
    }
    case Node::Kind::PrivateIn: {
        auto* p = static_cast<const PrivateIn*>(n);
        Value o = evaluate(p->object.get());
        if (!o.is_object()) throw_type_error("Cannot use 'in' operator to search for '" + narrow(p->name) + "' in a non-object");
        return Value(find_private(o.as_object(), resolve_private(p->name)) != nullptr);
    }
    case Node::Kind::Super: throw_syntax_error("'super' keyword unexpected here");
    case Node::Kind::Spread: throw_syntax_error("Unexpected spread");
    default: throw_syntax_error("Unexpected expression");
    }
}

// ---- Statements ----

namespace {

using Labels = std::vector<std::u16string>;

bool loop_continues(const Completion& c, const Labels& labels) {
    if (c.type == Completion::Type::Normal) return true;
    if (c.type != Completion::Type::Continue) return false;
    if (c.target.empty()) return true;
    return std::find(labels.begin(), labels.end(), c.target) != labels.end();
}

Completion update_empty(Completion c, Value v) {
    if (c.value.is_empty()) c.value = v;
    return c;
}

// A break out of this loop ends it normally.
Completion loop_exit(Completion c, const Labels& labels, Value v) {
    if (c.type == Completion::Type::Break &&
        (c.target.empty() || std::find(labels.begin(), labels.end(), c.target) != labels.end())) {
        c.type = Completion::Type::Normal;
        c.target.clear();
    }
    return update_empty(c, v);
}

Completion execute_labelled(const Node* n, Labels& labels);

void execute_variable_declaration(const VariableDeclaration* d) {
    for (const auto& decl : d->declarators) {
        const Node* target = decl.target.get();
        if (d->type == VariableDeclaration::Type::Var) {
            if (!decl.init) continue;
            if (target->kind == Node::Kind::Identifier) {
                const auto& name = static_cast<const Identifier*>(target)->name;
                set_identifier(name, evaluate_named(decl.init.get(), PropertyKey(name)));
            } else {
                bind_pattern(target, evaluate(decl.init.get()), nullptr);
            }
            continue;
        }
        Value v;
        if (decl.init) {
            auto name = name_of_target(target);
            v = name ? evaluate_named(decl.init.get(), *name) : evaluate(decl.init.get());
        }
        bind_pattern(target, v, t_frame->lexical);
    }
}

// The names a pattern binds.
void pattern_names(const Node* n, std::vector<std::u16string>& out) {
    if (!n) return;
    switch (n->kind) {
    case Node::Kind::Identifier: out.push_back(static_cast<const Identifier*>(n)->name); break;
    case Node::Kind::AssignmentPattern: pattern_names(static_cast<const AssignmentPattern*>(n)->target.get(), out); break;
    case Node::Kind::RestElement: pattern_names(static_cast<const RestElement*>(n)->target.get(), out); break;
    case Node::Kind::ArrayPattern:
        for (const auto& e : static_cast<const ArrayPattern*>(n)->elements) pattern_names(e.get(), out);
        pattern_names(static_cast<const ArrayPattern*>(n)->rest.get(), out);
        break;
    case Node::Kind::ObjectPattern:
        for (const auto& p : static_cast<const ObjectPattern*>(n)->properties) pattern_names(p.value.get(), out);
        pattern_names(static_cast<const ObjectPattern*>(n)->rest.get(), out);
        break;
    default: break;
    }
}

// The names a for statement's let or const binds.
std::vector<std::u16string> declared_names(const VariableDeclaration* d) {
    std::vector<std::u16string> out;
    for (const auto& decl : d->declarators) pattern_names(decl.target.get(), out);
    return out;
}

struct LexicalScope {
    explicit LexicalScope(Environment* env) : saved(t_frame->lexical) { t_frame->lexical = env; }
    ~LexicalScope() { t_frame->lexical = saved; }
    Environment* saved;
};

Completion execute_for(const For* f, const Labels& labels) {
    LexicalScope outer(t_frame->lexical);
    std::vector<std::u16string> per_iteration;
    if (f->init && f->init->kind == Node::Kind::VariableDeclaration &&
        static_cast<const VariableDeclaration*>(f->init.get())->type != VariableDeclaration::Type::Var) {
        auto* d = static_cast<const VariableDeclaration*>(f->init.get());
        auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
        bool is_const = d->type == VariableDeclaration::Type::Const;
        for (const auto& name : declared_names(d)) env->create(name, !is_const);
        t_frame->lexical = env;
        execute_variable_declaration(d);
        if (!is_const) per_iteration = declared_names(d);
    } else if (f->init) {
        if (f->init->kind == Node::Kind::VariableDeclaration) execute_variable_declaration(static_cast<const VariableDeclaration*>(f->init.get()));
        else evaluate(f->init.get());
    }
    // CreatePerIterationEnvironment: each iteration's let bindings are
    // copies, so closures see that iteration's values.
    auto next_iteration = [&] {
        if (per_iteration.empty()) return;
        auto* last = static_cast<DeclarativeEnvironment*>(t_frame->lexical);
        auto* env = heap().make<DeclarativeEnvironment>(last->outer);
        for (const auto& name : per_iteration) env->create(name, true, last->find(name)->value);
        t_frame->lexical = env;
    };
    next_iteration();
    Value v;
    for (;;) {
        if (f->test && !to_boolean(evaluate(f->test.get()))) return Completion{Completion::Type::Normal, v, {}};
        Completion c = execute(f->body.get());
        if (!c.value.is_empty()) v = c.value;
        if (!loop_continues(c, labels)) return loop_exit(c, labels, v);
        next_iteration();
        if (f->update) evaluate(f->update.get());
    }
}

// EnumerateObjectProperties (14.7.5.9): own enumerable string keys, then
// the prototype's, skipping ones already seen or since deleted.
class ForInKeys {
public:
    explicit ForInKeys(Object* o) : object_(o) { load(); }
    std::optional<PropertyKey> next() {
        for (;;) {
            while (index_ < keys_.size()) {
                PropertyKey k = keys_[index_++];
                if (seen_.count(k.string)) continue;
                auto desc = object_->get_own_property(k);
                if (!desc) continue;
                seen_.insert(k.string);
                if (desc->enumerable.value_or(false)) return k;
            }
            object_ = object_->get_prototype_of();
            if (!object_) return std::nullopt;
            load();
        }
    }

private:
    void load() {
        keys_.clear();
        for (auto& k : object_->own_property_keys())
            if (!k.is_symbol()) keys_.push_back(k);
        index_ = 0;
    }
    Object* object_;
    std::vector<PropertyKey> keys_;
    size_t index_ = 0;
    std::set<std::u16string> seen_;
};

Completion execute_for_in_of(const ForInOf* f, const Labels& labels) {
    const Node* left = f->left.get();
    auto* decl = left->kind == Node::Kind::VariableDeclaration ? static_cast<const VariableDeclaration*>(left) : nullptr;
    bool lexical = decl && decl->type != VariableDeclaration::Type::Var;
    // The right side sees the left's names uninitialised (the TDZ).
    Value right;
    {
        LexicalScope tdz(t_frame->lexical);
        if (lexical) {
            auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
            for (const auto& name : declared_names(decl)) env->create(name, true);
            t_frame->lexical = env;
        }
        right = evaluate(f->right.get());
    }
    bool is_of = f->kind == Node::Kind::ForOf;
    std::optional<ForInKeys> keys;
    IteratorRecord it;
    if (!is_of) {
        if (right.is_nullish()) return Completion{};
        keys.emplace(to_object(right));
    } else {
        it = get_iterator(right, f->is_await);
    }
    const Node* target = decl ? decl->declarators[0].target.get() : left;
    Value v;
    for (;;) {
        Value next;
        if (!is_of) {
            auto k = keys->next();
            if (!k) return Completion{Completion::Type::Normal, v, {}};
            next = Value(make_string(k->string));
        } else {
            Value result = call(it.next_method, Value(it.iterator));
            if (f->is_await) result = await_value(result);
            if (!result.is_object()) throw_type_error("Iterator result is not an object");
            if (to_boolean(result.as_object()->get(u"done"))) return Completion{Completion::Type::Normal, v, {}};
            next = result.as_object()->get(u"value");
        }
        LexicalScope iteration(t_frame->lexical);
        Completion c;
        try {
            if (lexical) {
                auto* env = heap().make<DeclarativeEnvironment>(iteration.saved);
                bool is_const = decl->type == VariableDeclaration::Type::Const;
                for (const auto& name : declared_names(decl)) env->create(name, !is_const);
                t_frame->lexical = env;
                bind_pattern(target, next, env);
            } else {
                bind_pattern(target, next, nullptr);
            }
            c = execute(f->body.get());
        } catch (const ThrowCompletion&) {
            if (is_of) {
                if (f->is_await) {
                    try {
                        Value ret = get_method(Value(it.iterator), u"return");
                        if (!ret.is_undefined()) await_value(call(ret, Value(it.iterator)));
                    } catch (const ThrowCompletion&) {
                    }
                } else {
                    iterator_close_on_throw(it);
                }
            }
            throw;
        } catch (const ReturnRequest&) {
            if (is_of) iterator_close_on_throw(it);
            throw;
        }
        if (!c.value.is_empty()) v = c.value;
        if (!loop_continues(c, labels)) {
            if (is_of) {
                if (f->is_await) {
                    Value ret = get_method(Value(it.iterator), u"return");
                    if (!ret.is_undefined()) {
                        Value result = await_value(call(ret, Value(it.iterator)));
                        if (!result.is_object()) throw_type_error("iterator.return() did not return an object");
                    }
                } else {
                    iterator_close(it);
                }
            }
            return loop_exit(c, labels, v);
        }
    }
}

Completion execute_switch(const Switch* s) {
    Value d = evaluate(s->discriminant.get());
    auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
    instantiate_block(s->scope, env);
    LexicalScope scope(env);
    size_t start = s->cases.size();
    for (size_t i = 0; i < s->cases.size(); i++) {
        if (!s->cases[i].test) continue;
        if (is_strictly_equal(d, evaluate(s->cases[i].test.get()))) {
            start = i;
            break;
        }
    }
    if (start == s->cases.size()) {
        for (size_t i = 0; i < s->cases.size(); i++)
            if (!s->cases[i].test) start = i;
    }
    Value v;
    for (size_t i = start; i < s->cases.size(); i++) {
        Completion c = execute_list(s->cases[i].body);
        if (!c.value.is_empty()) v = c.value;
        if (c.type != Completion::Type::Normal) {
            if (c.type == Completion::Type::Break && c.target.empty()) return Completion{Completion::Type::Normal, v, {}};
            return update_empty(c, v);
        }
    }
    return Completion{Completion::Type::Normal, v, {}};
}

Completion execute_try(const Try* t) {
    // What's pending when the finally block runs: a throw, a return
    // request (a generator's return()), or the block's completion.
    std::optional<ThrowCompletion> thrown;
    std::optional<ReturnRequest> returning;
    Completion result;
    try {
        result = execute(t->block.get());
    } catch (const ThrowCompletion& e) {
        if (t->handler) {
            try {
                auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
                std::vector<std::u16string> names;
                pattern_names(t->param.get(), names);
                for (const auto& name : names) env->create(name, true);
                LexicalScope scope(env);
                if (t->param) bind_pattern(t->param.get(), e.value, env);
                result = execute(t->handler.get());
            } catch (const ThrowCompletion& e2) {
                thrown = e2;
            } catch (const ReturnRequest& r) {
                returning = r;
            }
        } else {
            thrown = e;
        }
    } catch (const ReturnRequest& r) {
        returning = r;
    }
    if (t->finalizer) {
        Completion f = execute(t->finalizer.get());
        if (f.type != Completion::Type::Normal) return f;
    }
    if (thrown) throw *thrown;
    if (returning) throw *returning;
    return update_empty(result, Value());
}

Completion execute_labelled(const Node* n, Labels& labels) {
    switch (n->kind) {
    case Node::Kind::Labelled: {
        auto* l = static_cast<const Labelled*>(n);
        labels.push_back(l->label);
        Completion c = execute_labelled(l->body.get(), labels);
        labels.pop_back();
        if (c.type == Completion::Type::Break && c.target == l->label) {
            c.type = Completion::Type::Normal;
            c.target.clear();
        }
        return c;
    }
    case Node::Kind::For: return execute_for(static_cast<const For*>(n), labels);
    case Node::Kind::ForIn:
    case Node::Kind::ForOf: return execute_for_in_of(static_cast<const ForInOf*>(n), labels);
    case Node::Kind::While: {
        auto* w = static_cast<const While*>(n);
        Value v;
        for (;;) {
            if (!to_boolean(evaluate(w->test.get()))) return Completion{Completion::Type::Normal, v, {}};
            Completion c = execute(w->body.get());
            if (!c.value.is_empty()) v = c.value;
            if (!loop_continues(c, labels)) return loop_exit(c, labels, v);
        }
    }
    case Node::Kind::DoWhile: {
        auto* d = static_cast<const DoWhile*>(n);
        Value v;
        for (;;) {
            Completion c = execute(d->body.get());
            if (!c.value.is_empty()) v = c.value;
            if (!loop_continues(c, labels)) return loop_exit(c, labels, v);
            if (!to_boolean(evaluate(d->test.get()))) return Completion{Completion::Type::Normal, v, {}};
        }
    }
    default: return execute(n);
    }
}

}  // namespace

void instantiate_block(const Scope& scope, DeclarativeEnvironment* env) {
    for (const auto& l : scope.lexical) env->create(l.name, !l.is_const);
    for (const FunctionNode* f : scope.functions) env->find(f->name)->value = Value(instantiate_function(f, env, t_frame->privates));
}

Completion execute_list(const NodeList& list) {
    Value v = Value::empty();
    for (const auto& s : list) {
        Completion c = execute(s.get());
        if (!c.value.is_empty()) v = c.value;
        if (c.type != Completion::Type::Normal) return update_empty(c, v);
    }
    return Completion{Completion::Type::Normal, v, {}};
}

Completion execute(const Node* n) {
    t_frame->node = n;
    switch (n->kind) {
    case Node::Kind::ExpressionStatement:
        return Completion{Completion::Type::Normal, evaluate(static_cast<const ExpressionStatement*>(n)->expression.get()), {}};
    case Node::Kind::VariableDeclaration:
        execute_variable_declaration(static_cast<const VariableDeclaration*>(n));
        return Completion{};
    case Node::Kind::FunctionDeclaration:
    case Node::Kind::Empty:
    case Node::Kind::Debugger:
    case Node::Kind::Import: return Completion{};
    case Node::Kind::ClassDeclaration: {
        auto* c = static_cast<const ClassDeclaration*>(n)->klass.get();
        Value f = evaluate_class(c, PropertyKey(c->name), PropertyKey(c->name));
        initialise_binding(t_frame->lexical, c->name, f);
        return Completion{};
    }
    case Node::Kind::Export: {
        auto* e = static_cast<const ExportDeclaration*>(n);
        if (e->declaration) return execute(e->declaration.get());
        if (e->default_expression) {
            const Node* d = e->default_expression.get();
            if (d->kind == Node::Kind::FunctionDeclaration) return Completion{};
            if (d->kind == Node::Kind::ClassDeclaration) {
                auto* c = static_cast<const ClassDeclaration*>(d)->klass.get();
                Value f = evaluate_class(c, PropertyKey(c->name), PropertyKey(u"default"));
                initialise_binding(t_frame->lexical, c->name, f);
                return Completion{};
            }
            Value v = evaluate_named(d, PropertyKey(u"default"));
            initialise_binding(t_frame->lexical, u"*default*", v);
        }
        return Completion{};
    }
    case Node::Kind::Block: {
        auto* b = static_cast<const Block*>(n);
        if (b->scope.lexical.empty()) return execute_list(b->body);
        auto* env = heap().make<DeclarativeEnvironment>(t_frame->lexical);
        instantiate_block(b->scope, env);
        LexicalScope scope(env);
        return execute_list(b->body);
    }
    case Node::Kind::If: {
        auto* i = static_cast<const If*>(n);
        Completion c;
        if (to_boolean(evaluate(i->test.get()))) c = execute(i->consequent.get());
        else if (i->alternate) c = execute(i->alternate.get());
        return update_empty(c, Value());
    }
    case Node::Kind::For:
    case Node::Kind::ForIn:
    case Node::Kind::ForOf:
    case Node::Kind::While:
    case Node::Kind::DoWhile:
    case Node::Kind::Labelled: {
        Labels labels;
        return execute_labelled(n, labels);
    }
    case Node::Kind::Return: {
        auto* r = static_cast<const Return*>(n);
        Value v = r->argument ? evaluate(r->argument.get()) : Value();
        // In an async generator, return awaits its value.
        if (r->argument && in_async_generator()) v = await_value(v);
        return Completion{Completion::Type::Return, v, {}};
    }
    case Node::Kind::Break: return Completion{Completion::Type::Break, Value::empty(), static_cast<const Jump*>(n)->label};
    case Node::Kind::Continue: return Completion{Completion::Type::Continue, Value::empty(), static_cast<const Jump*>(n)->label};
    case Node::Kind::Throw: throw ThrowCompletion{evaluate(static_cast<const Throw*>(n)->argument.get())};
    case Node::Kind::Try: return execute_try(static_cast<const Try*>(n));
    case Node::Kind::Switch: return execute_switch(static_cast<const Switch*>(n));
    default: return Completion{Completion::Type::Normal, evaluate(n), {}};
    }
}

// ---- Scripts (16.1) ----

Value run_script(std::shared_ptr<const Program> program) {
    Realm* realm = current_realm();
    auto* env = static_cast<GlobalEnvironment*>(realm->global_env);
    Frame frame;
    frame.lexical = env;
    frame.variable = env;
    frame.program = program;
    FrameScope scope(frame);
    // GlobalDeclarationInstantiation (16.1.7).
    for (const auto& l : program->scope.lexical) {
        if (env->var_names.count(l.name) || env->declarative->find(l.name))
            throw_syntax_error("Identifier '" + narrow(l.name) + "' has already been declared");
        auto desc = env->global->get_own_property(PropertyKey(l.name));
        if (desc && !desc->configurable.value_or(false))
            throw_syntax_error("Identifier '" + narrow(l.name) + "' has already been declared");
    }
    for (const auto& name : program->var_names)
        if (env->declarative->find(name)) throw_syntax_error("Identifier '" + narrow(name) + "' has already been declared");
    for (const FunctionNode* f : program->hoisted_functions) {
        ScriptFunction* fo = instantiate_function(f, env, nullptr);
        auto existing = env->global->get_own_property(PropertyKey(f->name));
        Descriptor d = !existing || existing->configurable.value_or(false)
                           ? Descriptor::data(Value(fo), kWritable | kEnumerable)
                           : [&] {
                                 Descriptor x;
                                 x.value = Value(fo);
                                 return x;
                             }();
        define_property_or_throw(env->global, PropertyKey(f->name), d);
        env->var_names.insert(f->name);
    }
    for (const auto& name : program->var_names) {
        if (!has_own_property(env->global, PropertyKey(name)))
            define_property_or_throw(env->global, PropertyKey(name), Descriptor::data(Value(), kWritable | kEnumerable));
        env->var_names.insert(name);
    }
    for (const auto& l : program->scope.lexical) env->declarative->create(l.name, !l.is_const);
    Completion c = execute_list(program->body);
    return c.value.is_empty() ? Value() : c.value;
}

Value function_to_string(Object* f) {
    if (auto* s = dynamic_cast<ScriptFunction*>(f)) {
        if (s->class_node) return Value(make_string(s->class_node->source_text));
        if (!s->node->source_text.empty()) return Value(make_string(s->node->source_text));
    }
    std::u16string name;
    if (Property* p = f->properties.find(PropertyKey(u"name")); p && p->value.is_string()) name = p->value.as_string()->text;
    return Value(make_string(u"function " + name + u"() { [native code] }"));
}

// ---- Resuming generators ----

namespace {

// AsyncGeneratorCompleteStep (27.6.3.4): settles the front request.
void async_generator_complete_step(GeneratorObject* gen, bool threw, Value value, bool done) {
    if (gen->queue.empty()) return;
    GeneratorObject::Request r = gen->queue.front();
    gen->queue.erase(gen->queue.begin());
    if (threw) {
        call(r.reject, Value(), Args(&value, 1));
    } else {
        Value result(create_iter_result(value, done));
        call(r.resolve, Value(), Args(&result, 1));
    }
}

void async_generator_resume_next(GeneratorObject* gen);

// AsyncGeneratorAwaitReturn (27.6.3.9).
void async_generator_await_return(GeneratorObject* gen) {
    gen->state = GeneratorObject::State::AwaitingReturn;
    Value value = gen->queue.front().value;
    Object* promise;
    try {
        promise = promise_resolve(current_realm()->promise_constructor, value);
    } catch (const ThrowCompletion& e) {
        gen->state = GeneratorObject::State::Completed;
        async_generator_complete_step(gen, true, e.value, true);
        async_generator_resume_next(gen);
        return;
    }
    auto settle = [](bool threw) {
        return [threw](NativeFunction& self, Value, Args args, Object*) -> Value {
            auto* g = static_cast<GeneratorObject*>(self.slots[0].as_object());
            g->state = GeneratorObject::State::Completed;
            async_generator_complete_step(g, threw, arg(args, 0), true);
            async_generator_resume_next(g);
            return Value();
        };
    };
    NativeFunction* fulfilled = make_function(u"", 1, settle(false));
    NativeFunction* rejected = make_function(u"", 1, settle(true));
    fulfilled->slots.push_back(Value(gen));
    rejected->slots.push_back(Value(gen));
    perform_promise_then(promise, Value(fulfilled), Value(rejected), nullptr);
}

// What AsyncGeneratorResume and AsyncGeneratorDrainQueue do between
// them: settle what can be settled now, and resume the body if there's
// a request for it.
void async_generator_resume_next(GeneratorObject* gen) {
    using S = GeneratorObject::State;
    while (!gen->queue.empty()) {
        if (gen->state == S::Executing || gen->state == S::AwaitingReturn) return;
        const GeneratorObject::Request& r = gen->queue.front();
        if (r.kind != Resumption::Next) {
            if (gen->state == S::SuspendedStart) gen->state = S::Completed;
            if (gen->state == S::Completed) {
                if (r.kind == Resumption::Return) {
                    async_generator_await_return(gen);
                    return;
                }
                async_generator_complete_step(gen, true, r.value, true);
                continue;
            }
        } else if (gen->state == S::Completed) {
            async_generator_complete_step(gen, false, Value(), true);
            continue;
        }
        Activation* a = gen->activation.get();
        gen->state = S::Executing;
        a->resume_kind = r.kind;
        a->resume_value = r.value;
        a->coroutine.resume();
        return;
    }
}

void async_generator_finished(GeneratorObject* gen) {
    gen->state = GeneratorObject::State::Completed;
    Activation* a = gen->activation.get();
    async_generator_complete_step(gen, a->threw, a->result, true);
    async_generator_resume_next(gen);
}

}  // namespace

// GeneratorResume and GeneratorResumeAbrupt (27.5.3.3, 27.5.3.4).
Value generator_resume(Value generator, Value value, Resumption kind) {
    auto* gen = generator.is_object() ? dynamic_cast<GeneratorObject*>(generator.as_object()) : nullptr;
    if (!gen || gen->async) throw_type_error("next method called on incompatible receiver");
    using S = GeneratorObject::State;
    if (gen->state == S::Executing) throw_type_error("Generator is already running");
    if (gen->state == S::SuspendedStart && kind != Resumption::Next) gen->state = S::Completed;
    if (gen->state == S::Completed) {
        if (kind == Resumption::Throw) throw ThrowCompletion{value};
        return Value(create_iter_result(kind == Resumption::Return ? value : Value(), true));
    }
    Activation* a = gen->activation.get();
    a->resume_kind = kind;
    a->resume_value = value;
    gen->state = S::Executing;
    a->coroutine.resume();
    if (a->done) {
        gen->state = S::Completed;
        if (a->threw) throw ThrowCompletion{a->result};
        return Value(create_iter_result(a->result, true));
    }
    gen->state = S::SuspendedYield;
    return a->yield_raw ? a->yielded : Value(create_iter_result(a->yielded, false));
}

// AsyncGeneratorEnqueue and the start of AsyncGeneratorResume (27.6.3).
Value async_generator_enqueue(Value generator, Value value, Resumption kind) {
    PromiseCapability cap = new_promise_capability(Value(current_realm()->promise_constructor));
    auto* gen = generator.is_object() ? dynamic_cast<GeneratorObject*>(generator.as_object()) : nullptr;
    if (!gen || !gen->async) {
        Value error(make_error(ErrorType::TypeError, u"next method called on incompatible receiver"));
        call(cap.reject, Value(), Args(&error, 1));
        return Value(cap.promise);
    }
    gen->queue.push_back({kind, value, cap.promise, cap.resolve, cap.reject});
    async_generator_resume_next(gen);
    return Value(cap.promise);
}

}  // namespace js
