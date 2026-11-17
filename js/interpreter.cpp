// The bytecode interpreter, as V8's Ignition: one frame per call, its
// registers and accumulator, and a loop that dispatches on each opcode.

#include <algorithm>
#include <cmath>

#include "js/interpreter_internal.h"
#include "js/parser.h"

namespace js {

namespace {

Host* g_host = nullptr;

std::string narrow(const std::u16string& s) { return to_utf8(s); }

}  // namespace

Host& host() { return *g_host; }
void set_host(Host* h) { g_host = h; }

// ---- Environments and the heap's cells ----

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

void GlobalEnvironment::trace(Tracer& t) {
    Environment::trace(t);
    t.mark(global);
    t.mark(global_this);
    t.mark(declarative);
}

void Context::trace(Tracer& t) {
    Object::trace(t);
    t.mark(previous);
    for (const Value& v : slots) t.mark(v);
}

void ScriptFunction::trace(Tracer& t) {
    FunctionObject::trace(t);
    t.mark(context);
    t.mark(home_object);
    t.mark(module);
    for (auto& f : fields) {
        t.mark(f.key.symbol);
        t.mark(f.private_name);
        t.mark(f.initialiser);
    }
    for (auto& [is_block, f] : static_items) {
        t.mark(f.key.symbol);
        t.mark(f.private_name);
        t.mark(f.initialiser);
    }
    if (field_name) t.mark(field_name->symbol);
    for (auto* list : {&private_methods, &static_private_methods})
        for (auto& m : *list) {
            t.mark(m.name);
            t.mark(m.value);
            t.mark(m.getter);
            t.mark(m.setter);
        }
}

void SuspendedFrame::trace(Tracer& t) {
    t.mark(function);
    t.mark(module);
    t.mark(generator);
    for (const Value& v : registers) t.mark(v);
    t.mark(promise);
    t.mark(resolve);
    t.mark(reject);
}

void GeneratorObject::trace(Tracer& t) {
    Object::trace(t);
    t.mark(frame);
    for (auto& r : queue) {
        t.mark(r.value);
        t.mark(r.promise);
        t.mark(r.resolve);
        t.mark(r.reject);
    }
}

void ModuleRecord::trace(Tracer& t) {
    t.mark(env);
    t.mark(namespace_object);
    t.mark(meta);
    t.mark(evaluation_error);
    for (auto& [k, m] : loaded) t.mark(m);
}

// ---- Frames ----

namespace {

// One call's frame: the bytecode it runs, its registers and its
// accumulator.
struct Frame {
    Frame* caller = nullptr;
    ScriptFunction* function = nullptr;
    SharedFunctionInfo* shared = nullptr;
    const BytecodeArray* code = nullptr;
    Value* registers = nullptr;
    uint32_t register_count = 0;
    uint32_t pc = 0;  // the instruction running: its first byte
    Value accumulator;
    ModuleRecord* module = nullptr;
    Args arguments;  // the call's own, for arguments and rest
    SuspendedFrame* suspended = nullptr;
    // What it was resumed with, and how it last suspended.
    ResumeMode resume_mode = ResumeMode::Next;
    Value resume_value;
    SuspendKind suspend_kind = SuspendKind::Initial;
};

thread_local Frame* t_frame = nullptr;

struct FrameScope {
    explicit FrameScope(Frame& f) : frame(f) {
        f.caller = t_frame;
        t_frame = &f;
    }
    ~FrameScope() { t_frame = frame.caller; }
    Frame& frame;
};

}  // namespace

void trace_frames(Tracer& t) {
    for (Frame* f = t_frame; f; f = f->caller) {
        for (uint32_t i = 0; i < f->register_count; i++) t.mark(f->registers[i]);
        t.mark(f->accumulator);
        t.mark(f->resume_value);
        t.mark(f->function);
        t.mark(f->module);
        t.mark(f->suspended);
    }
}

std::vector<SourcePosition> current_stack() {
    std::vector<SourcePosition> out;
    for (Frame* f = t_frame; f && out.size() < 10; f = f->caller) {
        SourcePosition p;
        if (f->shared && f->shared->program) p.url = f->shared->program->program->url;
        if (f->code) {
            BytecodeArray::Position pos = f->code->position_at(f->pc);
            p.line = pos.line;
            p.column = pos.column;
        }
        if (f->function)
            if (Property* name = f->function->properties.find(PropertyKey(u"name")); name && name->value.is_string())
                p.function = name->value.as_string()->text;
        out.push_back(p);
    }
    return out;
}

namespace {

// ---- Property access ----

std::string key_text(const PropertyKey& key) {
    if (key.is_symbol()) return "Symbol(" + narrow(key.symbol->description.value_or(u"")) + ")";
    return narrow(key.string);
}

Value get_property(Value base, const PropertyKey& key) {
    if (base.is_object()) return base.as_object()->get(key, base);
    if (base.is_nullish())
        throw_type_error("Cannot read properties of " + narrow(to_u16string(base)) + " (reading '" + key_text(key) + "')");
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

PropertyKey constant_key(const BytecodeArray& code, uint32_t k) { return PropertyKey(code.constants[k].value.as_string()->text); }

// ---- Private names (7.3.27 onwards) ----

PrivateElement* find_private(Object* o, PrivateName* name) {
    for (auto& e : o->private_elements)
        if (e.name == name) return &e;
    return nullptr;
}

PrivateName* as_private_name(Value v) { return static_cast<PrivateName*>(v.as_object()); }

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

// ---- Variables found by name ----

GlobalEnvironment* global_environment() { return static_cast<GlobalEnvironment*>(current_realm()->global_env); }

[[noreturn]] void throw_tdz(const std::u16string& name) {
    throw_reference_error("Cannot access '" + narrow(name) + "' before initialization");
}

Value read_binding(Binding& b, const std::u16string& name) {
    if (b.module) {
        if (b.target_name == u"*namespace*") return Value(module_namespace(b.module));
        Binding* target = b.module->env ? b.module->env->find(b.target_name) : nullptr;
        if (!target || target->value.is_empty()) throw_tdz(name);
        return read_binding(*target, b.target_name);
    }
    if (b.value.is_empty()) throw_tdz(name);
    return b.value;
}

Value load_global(const std::u16string& name, bool inside_typeof) {
    GlobalEnvironment* g = global_environment();
    if (Binding* b = g->declarative->find(name)) return read_binding(*b, name);
    PropertyKey key(name);
    if (g->global->has_property(key)) return g->global->get(key);
    if (inside_typeof) return Value();
    throw_reference_error(narrow(name) + " is not defined");
}

void store_global(const std::u16string& name, Value v, bool initialise) {
    GlobalEnvironment* g = global_environment();
    if (Binding* b = g->declarative->find(name)) {
        if (!initialise) {
            if (b->value.is_empty()) throw_tdz(name);
            if (!b->is_mutable) throw_type_error("Assignment to constant variable.");
        }
        b->value = v;
        return;
    }
    PropertyKey key(name);
    if (!initialise && !g->global->has_property(key)) throw_reference_error(narrow(name) + " is not defined");
    if (!g->global->set(key, v, Value(g->global)))
        throw_type_error("Cannot assign to read only property '" + narrow(name) + "' of object");
}

Value load_module_variable(ModuleRecord* m, const std::u16string& name) {
    Binding* b = m->env->find(name);
    if (!b) throw_reference_error(narrow(name) + " is not defined");
    return read_binding(*b, name);
}

void store_module_variable(ModuleRecord* m, const std::u16string& name, Value v, bool initialise) {
    Binding* b = m->env->find(name);
    if (!b) throw_reference_error(narrow(name) + " is not defined");
    if (!initialise) {
        if (b->module || !b->is_mutable) {
            if (b->value.is_empty() && !b->module) throw_tdz(name);
            throw_type_error("Assignment to constant variable.");
        }
        if (b->value.is_empty()) throw_tdz(name);
    }
    b->value = v;
}

// ---- Operators ----

double exponentiate(double base, double exponent) {
    if (std::isnan(exponent)) return NAN;
    if ((base == 1 || base == -1) && std::isinf(exponent)) return NAN;
    return std::pow(base, exponent);
}

// IsLessThan (7.2.13): true, false, or nullopt for undefined (a NaN).
std::optional<bool> is_less_than(Value x, Value y, bool left_first) {
    if (x.is_number() && y.is_number()) {
        double a = x.as_number(), b = y.as_number();
        if (std::isnan(a) || std::isnan(b)) return std::nullopt;
        return a < b;
    }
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

Value add(Value l, Value r) {
    if (l.is_number() && r.is_number()) return Value(l.as_number() + r.as_number());
    Value lp = to_primitive(l), rp = to_primitive(r);
    if (lp.is_string() && rp.is_string()) return Value(make_string(lp.as_string()->text + rp.as_string()->text));
    if (lp.is_string() || rp.is_string()) return Value(make_string(to_u16string(lp) + to_u16string(rp)));
    return Value(to_number(lp) + to_number(rp));
}

double modulo(double a, double b) {
    if (std::isinf(b) && std::isfinite(a)) return a;
    return std::fmod(a, b);
}

double to_double(Value v) { return v.is_number() ? v.as_number() : to_number(v); }

// The arithmetic and bitwise operators, on two values.
Value arithmetic(Bytecode op, Value l, Value r) {
    switch (op) {
    case Bytecode::Add: return add(l, r);
    case Bytecode::Sub: return Value(to_double(l) - to_double(r));
    case Bytecode::Mul: return Value(to_double(l) * to_double(r));
    case Bytecode::Div: return Value(to_double(l) / to_double(r));
    case Bytecode::Mod: return Value(modulo(to_double(l), to_double(r)));
    case Bytecode::Exp: return Value(exponentiate(to_double(l), to_double(r)));
    case Bytecode::BitwiseOr: return Value(static_cast<double>(to_int32(l) | to_int32(r)));
    case Bytecode::BitwiseXor: return Value(static_cast<double>(to_int32(l) ^ to_int32(r)));
    case Bytecode::BitwiseAnd: return Value(static_cast<double>(to_int32(l) & to_int32(r)));
    case Bytecode::ShiftLeft:
        return Value(static_cast<double>(static_cast<int32_t>(static_cast<uint32_t>(to_int32(l)) << (to_uint32(r) & 31))));
    case Bytecode::ShiftRight: return Value(static_cast<double>(to_int32(l) >> (to_uint32(r) & 31)));
    case Bytecode::ShiftRightLogical: return Value(static_cast<double>(to_uint32(l) >> (to_uint32(r) & 31)));
    default: throw_syntax_error("Unknown operator");
    }
}

// ---- Objects the bytecode makes ----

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

// A for-in loop's keys (EnumerateObjectProperties, 14.7.5.9): own
// enumerable string keys, then the prototype's, skipping ones already
// seen or since deleted. An object only so a register can hold it.
class ForInIterator : public Object {
public:
    explicit ForInIterator(Object* o) : Object(nullptr), object_(o) {
        if (o) load();
    }
    std::optional<PropertyKey> next() {
        while (object_) {
            while (index_ < keys_.size()) {
                PropertyKey k = keys_[index_++];
                if (seen_.count(k.string)) continue;
                auto desc = object_->get_own_property(k);
                if (!desc) continue;
                seen_.insert(k.string);
                if (desc->enumerable.value_or(false)) return k;
            }
            object_ = object_->get_prototype_of();
            if (object_) load();
        }
        return std::nullopt;
    }
    void trace(Tracer& t) override {
        Object::trace(t);
        t.mark(object_);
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

void add_private_method_to(std::vector<PrivateElement>& list, PrivateElement m) {
    for (auto& existing : list) {
        if (existing.name == m.name && existing.kind == PrivateElement::Kind::Accessor && m.kind == PrivateElement::Kind::Accessor) {
            if (!m.getter.is_undefined()) existing.getter = m.getter;
            if (!m.setter.is_undefined()) existing.setter = m.setter;
            return;
        }
    }
    list.push_back(std::move(m));
}

// The constructor a class with none written gets: for a derived class,
// constructor(...args) { super(...args); }.
SharedFunctionInfo* default_constructor_shared(bool derived) {
    static FunctionNode base_node, derived_node;
    static SharedFunctionInfo base, sub;
    static bool init = [] {
        base_node.is_class_constructor = derived_node.is_class_constructor = true;
        base_node.constructor = FunctionNode::Constructor::Base;
        derived_node.constructor = FunctionNode::Constructor::Derived;
        base.node = &base_node;
        sub.node = &derived_node;
        return true;
    }();
    (void)init;
    return derived ? &sub : &base;
}

Object* super_base(Value home_function) {
    auto* f = home_function.is_object() ? dynamic_cast<ScriptFunction*>(home_function.as_object()) : nullptr;
    if (!f || !f->home_object) throw_syntax_error("'super' keyword unexpected here");
    return f->home_object->get_prototype_of();
}

// ---- Generators and async functions ----

void resume_suspended(SuspendedFrame* s, ResumeMode mode, Value value);

// Await (27.7.5.3): the frame resumes as the promise settles.
void await_in(SuspendedFrame* s, Value v) {
    Object* promise = promise_resolve(current_realm()->promise_constructor, v);
    auto resume = [](ResumeMode mode) {
        return [mode](NativeFunction& self, Value, Args args, Object*) -> Value {
            resume_suspended(static_cast<SuspendedFrame*>(self.keep_alive), mode, arg(args, 0));
            return Value();
        };
    };
    NativeFunction* on_fulfilled = make_function(u"", 1, resume(ResumeMode::Next));
    NativeFunction* on_rejected = make_function(u"", 1, resume(ResumeMode::Throw));
    on_fulfilled->keep_alive = s;
    on_rejected->keep_alive = s;
    perform_promise_then(promise, Value(on_fulfilled), Value(on_rejected), nullptr);
}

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

void async_generator_finished(GeneratorObject* gen, bool threw, Value value) {
    gen->state = GeneratorObject::State::Completed;
    async_generator_complete_step(gen, threw, value, true);
    async_generator_resume_next(gen);
}

// ---- The runtime functions CallRuntime reaches ----

Value call_runtime(Runtime id, Frame& frame, Value* args, uint32_t count) {
    Realm* realm = current_realm();
    auto arg_at = [&](uint32_t i) { return i < count ? args[i] : Value(); };
    switch (id) {
    // ClassDefinitionEvaluation (15.7.14): the constructor and its
    // prototype; the elements come after.
    case Runtime::DefineClass: {
        const BytecodeArray& code = *frame.code;
        int ctor_k = static_cast<int>(args[0].as_number());
        auto* c = static_cast<const ClassNode*>(code.constants[static_cast<size_t>(args[1].as_number())].node);
        Value super_class = args[2];
        Object* proto_parent = realm->object_prototype;
        Object* constructor_parent = realm->function_prototype;
        if (!super_class.is_empty()) {
            if (super_class.is_null()) {
                proto_parent = nullptr;
            } else {
                if (!is_constructor(super_class))
                    throw_type_error("Class extends value " +
                                     narrow(to_u16string(super_class.is_object() ? Value(make_string("[object]")) : super_class)) +
                                     " is not a constructor or null");
                Value p = super_class.as_object()->get(u"prototype");
                if (!p.is_object() && !p.is_null()) throw_type_error("Class extends value does not have valid prototype property");
                proto_parent = p.is_null() ? nullptr : p.as_object();
                constructor_parent = super_class.as_object();
            }
        }
        Object* proto = heap().make<Object>(proto_parent);
        SharedFunctionInfo* shared = ctor_k >= 0 ? code.constants[ctor_k].function : default_constructor_shared(!super_class.is_empty());
        Value context = frame.registers[kContextRegister];
        auto* f = heap().make<ScriptFunction>(realm, constructor_parent, shared, frame.shared->program->shared_from_this(),
                                              context.is_object() ? static_cast<Context*>(context.as_object()) : nullptr, frame.module);
        f->constructor = true;
        f->default_constructor = ctor_k < 0;
        f->home_object = proto;
        f->class_node = c;
        f->define(u"length", Value(expected_argument_count(shared->node)), kConfigurable);
        f->define(u"name", Value(make_string(args[3].as_string()->text)), kConfigurable);
        f->define(u"prototype", Value(proto), 0);
        proto->define(u"constructor", Value(f));
        return Value(f);
    }
    case Runtime::DefineClassElement: {
        auto* f = static_cast<ScriptFunction*>(args[0].as_object());
        int flags = static_cast<int>(args[1].as_number());
        bool is_static = flags & 1, is_private = flags & 8;
        int kind = (flags >> 1) & 3;  // method, getter, setter
        auto* method = static_cast<ScriptFunction*>(args[3].as_object());
        Object* home = is_static ? static_cast<Object*>(f) : f->home_object;
        method->home_object = home;
        std::u16string prefix = kind == 1 ? u"get" : kind == 2 ? u"set" : u"";
        if (is_private) {
            PrivateName* name = as_private_name(args[2]);
            set_function_name(method, PropertyKey(name->description), prefix);
            PrivateElement pe{name, PrivateElement::Kind::Method, Value(method), {}, {}};
            if (kind != 0) {
                pe.kind = PrivateElement::Kind::Accessor;
                pe.value = Value();
                (kind == 1 ? pe.getter : pe.setter) = Value(method);
            }
            add_private_method_to(is_static ? f->static_private_methods : f->private_methods, pe);
            return Value();
        }
        PropertyKey key = to_property_key(args[2]);
        set_function_name(method, key, prefix);
        if (kind == 0) {
            define_property_or_throw(home, key, Descriptor::data(Value(method), kWritable | kConfigurable));
        } else {
            Descriptor d;
            (kind == 1 ? d.get : d.set) = Value(method);
            d.enumerable = false;
            d.configurable = true;
            define_property_or_throw(home, key, d);
        }
        return Value();
    }
    case Runtime::AddClassField: {
        auto* f = static_cast<ScriptFunction*>(args[0].as_object());
        int flags = static_cast<int>(args[1].as_number());
        bool is_static = flags & 1, is_private = flags & 8, is_block = flags & 16;
        ClassField field;
        field.initialiser = args[3];
        auto* init = args[3].is_object() ? static_cast<ScriptFunction*>(args[3].as_object()) : nullptr;
        if (init) init->home_object = is_static ? static_cast<Object*>(f) : f->home_object;
        if (is_block) {
            f->static_items.push_back({true, field});
            return Value();
        }
        if (is_private) {
            field.private_name = as_private_name(args[2]);
            field.key = PropertyKey(field.private_name->description);
        } else {
            field.key = to_property_key(args[2]);
        }
        if (init) init->field_name = field.key;
        if (is_static) f->static_items.push_back({false, field});
        else f->fields.push_back(field);
        return Value();
    }
    case Runtime::FinishClass: {
        auto* f = static_cast<ScriptFunction*>(args[0].as_object());
        for (const auto& m : f->static_private_methods) add_private_method(f, m);
        f->static_private_methods.clear();
        auto items = std::move(f->static_items);
        f->static_items.clear();
        for (const auto& [is_block, item] : items) {
            if (is_block) call(item.initialiser, Value(f));
            else define_field(f, item);
        }
        return Value();
    }
    case Runtime::CreatePrivateName: return Value(heap().make<PrivateName>(args[0].as_string()->text));
    // A method, getter or setter in an object literal (13.2.5.5).
    case Runtime::DefineMethod: {
        Object* object = args[0].as_object();
        int kind = static_cast<int>(args[1].as_number());
        PropertyKey key = to_property_key(args[2]);
        auto* f = static_cast<ScriptFunction*>(args[3].as_object());
        f->home_object = object;
        if (kind == 0) {
            set_function_name(f, key);
            define_property_or_throw(object, key, Descriptor::data(Value(f)));
        } else {
            set_function_name(f, key, kind == 1 ? u"get" : u"set");
            Descriptor d;
            (kind == 1 ? d.get : d.set) = Value(f);
            d.enumerable = true;
            d.configurable = true;
            define_property_or_throw(object, key, d);
        }
        return Value();
    }
    case Runtime::SetFunctionName:
        set_function_name(args[0].as_object(), to_property_key(args[1]));
        return Value();
    case Runtime::SetFieldInitialiserName: {
        auto* init = dynamic_cast<ScriptFunction*>(args[1].as_object());
        if (init && init->field_name) set_function_name(args[0].as_object(), *init->field_name);
        return Value();
    }
    case Runtime::InitializeInstanceElements:
        initialise_instance_elements(args[0].as_object(), static_cast<ScriptFunction*>(args[1].as_object()));
        return Value();
    case Runtime::DerivedConstructorResult: {
        if (args[0].is_object()) return args[0];
        if (!args[0].is_undefined()) throw_type_error("Derived constructors may only return object or undefined");
        if (args[1].is_empty())
            throw_reference_error("Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
        return args[1];
    }
    case Runtime::CopyDataProperties: {
        std::vector<PropertyKey> excluded;
        for (uint32_t i = 2; i < count; i++) excluded.push_back(to_property_key(args[i]));
        copy_data_properties(args[0].as_object(), args[1], excluded);
        return args[0];
    }
    case Runtime::SetPrototypeFromLiteral: {
        Value v = args[1];
        if (v.is_object() || v.is_null()) args[0].as_object()->set_prototype_of(v.is_null() ? nullptr : v.as_object());
        return Value();
    }
    case Runtime::ThrowPatternNullish: {
        std::string s = narrow(to_u16string(args[0]));
        throw_type_error("Cannot destructure '" + s + "' as it is " + s + ".");
    }
    // One step of yield* (15.5.5 step 7): the inner iterator's next,
    // throw or return, as the mode says. Mode 3 says it had no return
    // method; 4, no throw method, its return method in the result.
    case Runtime::YieldStarStep: {
        Value iterator = args[0];
        int mode = static_cast<int>(args[2].as_number());
        Value received = args[3];
        bool async = args[4].as_boolean();
        if (mode == static_cast<int>(ResumeMode::Next)) return call(args[1], iterator, Args(&received, 1));
        if (mode == static_cast<int>(ResumeMode::Throw)) {
            Value thrower = get_method(iterator, u"throw");
            if (thrower.is_undefined()) {
                if (async) {
                    args[2] = Value(4);
                    return get_method(iterator, u"return");
                }
                IteratorRecord record{iterator.as_object(), args[1], false};
                iterator_close(record);
                throw_type_error("The iterator does not provide a 'throw' method");
            }
            return call(thrower, iterator, Args(&received, 1));
        }
        Value ret = get_method(iterator, u"return");
        if (ret.is_undefined()) {
            args[2] = Value(3);
            return Value();
        }
        return call(ret, iterator, Args(&received, 1));
    }
    case Runtime::ThrowIteratorNoThrow: throw_type_error("The iterator does not provide a 'throw' method");
    case Runtime::IteratorClose: {
        IteratorRecord record{args[0].as_object(), Value(), false};
        if (args[1].as_boolean()) iterator_close_on_throw(record);
        else iterator_close(record);
        return Value();
    }
    case Runtime::GetMethod: return get_method(args[0], to_property_key(args[1]));
    case Runtime::DynamicImport: {
        std::u16string referrer = frame.shared && frame.shared->program ? frame.shared->program->program->url : u"";
        return import_dynamically(referrer, args[0]);
    }
    case Runtime::GetImportMeta: {
        ModuleRecord* m = frame.module;
        if (!m) return Value();
        if (!m->meta) {
            m->meta = heap().make<Object>(nullptr);
            m->meta->define(u"url", Value(make_string(m->url)), kDefaultAttributes);
        }
        return Value(m->meta);
    }
    case Runtime::GetGlobalThis: return Value(global_environment()->global_this);
    case Runtime::DeleteNonProperty: throw_reference_error("Unsupported reference to 'super'");
    }
    (void)arg_at;
    return Value();
}

// ---- The loop ----

enum class Exit { Returned, Suspended };

// Jumps to the innermost handler for the instruction running, with the
// exception in the accumulator: false if there's none in this frame.
bool find_handler(Frame& f, Value exception) {
    const BytecodeArray::Handler* h = f.code->handler_for(f.pc);
    if (!h) return false;
    f.registers[kContextRegister] = f.registers[h->context_register];
    f.accumulator = exception;
    f.pc = h->handler;
    return true;
}

Context* current_context(Frame& f) {
    Value c = f.registers[kContextRegister];
    return c.is_object() ? static_cast<Context*>(c.as_object()) : nullptr;
}

ValueList array_values(Value array) {
    auto* a = static_cast<ArrayObject*>(array.as_object());
    ValueList out;
    for (const Value& v : a->elements) out.push_back(v.is_empty() ? Value() : v);
    return out;
}

Exit dispatch(Frame& f) {
    const BytecodeArray& code = *f.code;
    const uint8_t* bytes = code.code.data();
    Value* regs = f.registers;
    Value& acc = f.accumulator;
    const uint32_t first_local = kFirstParameterRegister + code.parameter_count;
    uint32_t pc = f.pc;
    for (;;) {
        f.pc = pc;
        int scale = 1;
        auto op = static_cast<Bytecode>(bytes[pc++]);
        if (op == Bytecode::Wide || op == Bytecode::ExtraWide) {
            scale = op == Bytecode::Wide ? 2 : 4;
            op = static_cast<Bytecode>(bytes[pc++]);
        }
        const uint32_t opcode_at = pc - 1;
        auto U = [&]() -> uint32_t {
            uint32_t v = bytes[pc];
            if (scale >= 2) v |= static_cast<uint32_t>(bytes[pc + 1]) << 8;
            if (scale == 4) v |= static_cast<uint32_t>(bytes[pc + 2]) << 16 | static_cast<uint32_t>(bytes[pc + 3]) << 24;
            pc += scale;
            return v;
        };
        auto I = [&]() -> int32_t {
            uint32_t v = U();
            if (scale == 1) return static_cast<int8_t>(v);
            if (scale == 2) return static_cast<int16_t>(v);
            return static_cast<int32_t>(v);
        };
        auto jump_offset = [&](bool constant) -> uint32_t {
            uint32_t v = U();
            return constant ? code.constants[v].offset : v;
        };
        auto name_at = [&](uint32_t k) -> const std::u16string& { return code.constants[k].value.as_string()->text; };
        // A throw: to a handler here, or out of the frame.
        auto throw_value = [&](Value v) {
            if (!find_handler(f, v)) throw ThrowCompletion{v};
            pc = f.pc;
        };

        switch (op) {
        case Bytecode::Wide:
        case Bytecode::ExtraWide: break;
        case Bytecode::LdaZero: acc = Value(0); break;
        case Bytecode::LdaSmi: acc = Value(static_cast<double>(I())); break;
        case Bytecode::LdaUndefined: acc = Value(); break;
        case Bytecode::LdaNull: acc = Value::null(); break;
        case Bytecode::LdaTheHole: acc = Value::empty(); break;
        case Bytecode::LdaTrue: acc = Value(true); break;
        case Bytecode::LdaFalse: acc = Value(false); break;
        case Bytecode::LdaConstant: acc = code.constants[U()].value; break;
        case Bytecode::Ldar: acc = regs[U()]; break;
        case Bytecode::Star: regs[U()] = acc; break;
        case Bytecode::Star0: case Bytecode::Star1: case Bytecode::Star2: case Bytecode::Star3:
        case Bytecode::Star4: case Bytecode::Star5: case Bytecode::Star6: case Bytecode::Star7:
        case Bytecode::Star8: case Bytecode::Star9: case Bytecode::Star10: case Bytecode::Star11:
        case Bytecode::Star12: case Bytecode::Star13: case Bytecode::Star14: case Bytecode::Star15:
            regs[first_local + (static_cast<int>(op) - static_cast<int>(Bytecode::Star0))] = acc;
            break;
        case Bytecode::Mov: {
            uint32_t from = U(), to = U();
            regs[to] = regs[from];
            break;
        }
        case Bytecode::LdaGlobal: acc = load_global(name_at(U()), false); break;
        case Bytecode::LdaGlobalInsideTypeof: acc = load_global(name_at(U()), true); break;
        case Bytecode::StaGlobal: {
            uint32_t k = U(), init = U();
            store_global(name_at(k), acc, init);
            break;
        }
        case Bytecode::LdaModuleVariable: acc = load_module_variable(f.module, name_at(U())); break;
        case Bytecode::StaModuleVariable: {
            uint32_t k = U(), init = U();
            store_module_variable(f.module, name_at(k), acc, init);
            break;
        }
        case Bytecode::LdaContextSlot: {
            uint32_t slot = U(), depth = U();
            Context* c = current_context(f);
            while (depth--) c = c->previous;
            acc = c->slots[slot];
            break;
        }
        case Bytecode::LdaCurrentContextSlot: acc = current_context(f)->slots[U()]; break;
        case Bytecode::StaContextSlot: {
            uint32_t slot = U(), depth = U();
            Context* c = current_context(f);
            while (depth--) c = c->previous;
            c->slots[slot] = acc;
            break;
        }
        case Bytecode::StaCurrentContextSlot: current_context(f)->slots[U()] = acc; break;
        case Bytecode::PushContext: {
            uint32_t r = U();
            regs[r] = regs[kContextRegister];
            regs[kContextRegister] = acc;
            break;
        }
        case Bytecode::PopContext: regs[kContextRegister] = regs[U()]; break;
        case Bytecode::CreateFunctionContext:
            regs[kContextRegister] = Value(heap().make<Context>(current_context(f), U(), Value()));
            break;
        case Bytecode::CreateBlockContext: acc = Value(heap().make<Context>(current_context(f), U(), Value::empty())); break;
        case Bytecode::GetNamedProperty: {
            uint32_t o = U(), k = U();
            acc = get_property(regs[o], constant_key(code, k));
            break;
        }
        case Bytecode::GetKeyedProperty: {
            Value o = regs[U()];
            if (o.is_object() && acc.is_number() && o.as_object()->kind() == ObjectKind::Array) {
                double d = acc.as_number();
                auto* a = static_cast<ArrayObject*>(o.as_object());
                if (d >= 0 && d < static_cast<double>(a->elements.size()) && d == std::trunc(d)) {
                    const Value& v = a->elements[static_cast<size_t>(d)];
                    if (!v.is_empty()) {
                        acc = v;
                        break;
                    }
                }
            }
            if (o.is_nullish())
                throw_type_error("Cannot read properties of " + narrow(to_u16string(o)) + " (reading '" +
                                 narrow(acc.is_symbol() ? u"Symbol()" : to_u16string(acc)) + "')");
            acc = get_property(o, to_property_key(acc));
            break;
        }
        case Bytecode::SetNamedProperty: {
            uint32_t o = U(), k = U();
            set_property(regs[o], constant_key(code, k), acc);
            break;
        }
        case Bytecode::SetKeyedProperty: {
            uint32_t o = U(), k = U();
            set_property(regs[o], to_property_key(regs[k]), acc);
            break;
        }
        case Bytecode::DefineNamedOwnProperty: {
            uint32_t o = U(), k = U();
            create_data_property_or_throw(regs[o].as_object(), constant_key(code, k), acc);
            break;
        }
        case Bytecode::DefineKeyedOwnProperty: {
            uint32_t o = U(), k = U();
            create_data_property_or_throw(regs[o].as_object(), to_property_key(regs[k]), acc);
            break;
        }
        case Bytecode::GetSuperProperty: {
            uint32_t home = U(), self = U();
            PropertyKey key = to_property_key(acc);
            Object* base = super_base(regs[home]);
            acc = base ? base->get(key, regs[self]) : Value();
            break;
        }
        case Bytecode::SetSuperProperty: {
            uint32_t home = U(), self = U(), k = U();
            PropertyKey key = to_property_key(regs[k]);
            Object* base = super_base(regs[home]);
            if (!base || !base->set(key, acc, regs[self]))
                throw_type_error("Cannot assign to read only property '" + key_text(key) + "' of object");
            break;
        }
        case Bytecode::GetPrivateField: acc = private_get(regs[U()], as_private_name(acc)); break;
        case Bytecode::SetPrivateField: {
            uint32_t o = U(), name = U();
            private_set(regs[o], as_private_name(regs[name]), acc);
            break;
        }
        case Bytecode::TestPrivateIn: {
            Value o = regs[U()];
            PrivateName* name = as_private_name(acc);
            if (!o.is_object())
                throw_type_error("Cannot use 'in' operator to search for '" + narrow(name->description) + "' in a non-object");
            acc = Value(find_private(o.as_object(), name) != nullptr);
            break;
        }
        case Bytecode::DeletePropertyStrict: {
            Object* o = to_object(regs[U()]);
            PropertyKey key = to_property_key(acc);
            if (!o->delete_property(key)) throw_type_error("Cannot delete property '" + key_text(key) + "' of object");
            acc = Value(true);
            break;
        }
        case Bytecode::Add: {
            Value l = regs[U()];
            acc = l.is_number() && acc.is_number() ? Value(l.as_number() + acc.as_number()) : add(l, acc);
            break;
        }
        case Bytecode::Sub: case Bytecode::Mul: case Bytecode::Div: case Bytecode::Mod: case Bytecode::Exp:
        case Bytecode::BitwiseOr: case Bytecode::BitwiseXor: case Bytecode::BitwiseAnd:
        case Bytecode::ShiftLeft: case Bytecode::ShiftRight: case Bytecode::ShiftRightLogical:
            acc = arithmetic(op, regs[U()], acc);
            break;
        case Bytecode::AddSmi: {
            double n = I();
            acc = acc.is_number() ? Value(acc.as_number() + n) : add(acc, Value(n));
            break;
        }
        case Bytecode::SubSmi: case Bytecode::MulSmi: case Bytecode::DivSmi: case Bytecode::ModSmi:
        case Bytecode::BitwiseOrSmi: case Bytecode::BitwiseXorSmi: case Bytecode::BitwiseAndSmi:
        case Bytecode::ShiftLeftSmi: case Bytecode::ShiftRightSmi: case Bytecode::ShiftRightLogicalSmi: {
            Value n(static_cast<double>(I()));
            // Each Smi form is its register form plus this distance.
            auto base = static_cast<Bytecode>(static_cast<int>(op) - (static_cast<int>(Bytecode::AddSmi) - static_cast<int>(Bytecode::Add)));
            if (op >= Bytecode::BitwiseOrSmi) base = static_cast<Bytecode>(static_cast<int>(op) - (static_cast<int>(Bytecode::BitwiseOrSmi) - static_cast<int>(Bytecode::BitwiseOr)));
            acc = arithmetic(base, acc, n);
            break;
        }
        case Bytecode::Inc: acc = Value(to_double(acc) + 1); break;
        case Bytecode::Dec: acc = Value(to_double(acc) - 1); break;
        case Bytecode::Negate: acc = Value(-to_double(acc)); break;
        case Bytecode::BitwiseNot: acc = Value(static_cast<double>(~to_int32(acc))); break;
        case Bytecode::ToNumber:
        case Bytecode::ToNumeric: acc = Value(to_double(acc)); break;
        case Bytecode::ToString:
            if (acc.is_symbol()) throw_type_error("Cannot convert a Symbol value to a string");
            if (!acc.is_string()) acc = Value(to_string(acc));
            break;
        case Bytecode::ToName:
            if (!acc.is_string() && !acc.is_symbol()) {
                PropertyKey key = to_property_key(acc);
                acc = key.is_symbol() ? Value(key.symbol) : Value(make_string(key.string));
            }
            break;
        case Bytecode::LogicalNot: acc = Value(!acc.as_boolean()); break;
        case Bytecode::ToBooleanLogicalNot: acc = Value(!to_boolean(acc)); break;
        case Bytecode::TypeOf: acc = Value(make_string(type_of(acc))); break;
        case Bytecode::TestEqual: acc = Value(is_loosely_equal(regs[U()], acc)); break;
        case Bytecode::TestEqualStrict: acc = Value(is_strictly_equal(regs[U()], acc)); break;
        case Bytecode::TestLessThan: acc = Value(is_less_than(regs[U()], acc, true).value_or(false)); break;
        case Bytecode::TestGreaterThan: acc = Value(is_less_than(acc, regs[U()], false).value_or(false)); break;
        case Bytecode::TestLessThanOrEqual: {
            auto v = is_less_than(acc, regs[U()], false);
            acc = Value(v.has_value() && !*v);
            break;
        }
        case Bytecode::TestGreaterThanOrEqual: {
            auto v = is_less_than(regs[U()], acc, true);
            acc = Value(v.has_value() && !*v);
            break;
        }
        case Bytecode::TestInstanceOf: acc = Value(instance_of(regs[U()], acc)); break;
        case Bytecode::TestIn: {
            Value key = regs[U()];
            if (!acc.is_object())
                throw_type_error("Cannot use 'in' operator to search for '" +
                                 narrow(key.is_symbol() ? u"Symbol()" : to_u16string(key)) + "' in " +
                                 narrow(acc.is_string() ? acc.as_string()->text : to_u16string(acc)));
            acc = Value(acc.as_object()->has_property(to_property_key(key)));
            break;
        }
        case Bytecode::TestUndetectable: acc = Value(acc.is_nullish()); break;
        case Bytecode::TestNull: acc = Value(acc.is_null()); break;
        case Bytecode::TestUndefined: acc = Value(acc.is_undefined()); break;
        case Bytecode::Jump: case Bytecode::JumpConstant:
            pc = opcode_at + jump_offset(op == Bytecode::JumpConstant);
            break;
        case Bytecode::JumpLoop: pc = opcode_at - U(); break;
#define CONDITIONAL_JUMP(name, test)                                         \
    case Bytecode::name:                                                     \
    case Bytecode::name##Constant: {                                         \
        uint32_t d = jump_offset(op == Bytecode::name##Constant);            \
        if (test) pc = opcode_at + d;                                        \
        break;                                                               \
    }
            CONDITIONAL_JUMP(JumpIfTrue, acc.is_boolean() && acc.as_boolean())
            CONDITIONAL_JUMP(JumpIfFalse, acc.is_boolean() && !acc.as_boolean())
            CONDITIONAL_JUMP(JumpIfToBooleanTrue, to_boolean(acc))
            CONDITIONAL_JUMP(JumpIfToBooleanFalse, !to_boolean(acc))
            CONDITIONAL_JUMP(JumpIfNull, acc.is_null())
            CONDITIONAL_JUMP(JumpIfUndefined, acc.is_undefined())
            CONDITIONAL_JUMP(JumpIfNotUndefined, !acc.is_undefined())
            CONDITIONAL_JUMP(JumpIfUndefinedOrNull, acc.is_nullish())
            CONDITIONAL_JUMP(JumpIfNotUndefinedOrNull, !acc.is_nullish())
#undef CONDITIONAL_JUMP
        case Bytecode::SwitchOnSmiNoFeedback: {
            uint32_t table = U(), size = U();
            int32_t base = I();
            double v = acc.as_number() - base;
            if (v >= 0 && v < size) pc = code.constants[table + static_cast<uint32_t>(v)].offset;
            break;
        }
        case Bytecode::CallProperty: {
            uint32_t callee = U(), first = U(), count = U();
            if (!is_callable(regs[callee])) throw_type_error(narrow(code.callee_name_at(f.pc)) + " is not a function");
            acc = call(regs[callee], regs[first], Args(regs + first + 1, count - 1));
            break;
        }
        case Bytecode::CallUndefinedReceiver: {
            uint32_t callee = U(), first = U(), count = U();
            if (!is_callable(regs[callee])) throw_type_error(narrow(code.callee_name_at(f.pc)) + " is not a function");
            acc = call(regs[callee], Value(), Args(regs + first, count));
            break;
        }
        case Bytecode::CallWithSpread: {
            uint32_t callee = U(), receiver = U(), array = U();
            if (!is_callable(regs[callee])) throw_type_error(narrow(code.callee_name_at(f.pc)) + " is not a function");
            ValueList args = array_values(regs[array]);
            acc = call(regs[callee], regs[receiver], args);
            break;
        }
        case Bytecode::Construct: {
            uint32_t callee = U(), first = U(), count = U();
            if (!is_constructor(regs[callee])) throw_type_error(narrow(code.callee_name_at(f.pc)) + " is not a constructor");
            acc = construct(regs[callee], Args(regs + first, count), acc.as_object());
            break;
        }
        case Bytecode::ConstructWithSpread: {
            uint32_t callee = U(), array = U();
            if (!is_constructor(regs[callee])) throw_type_error(narrow(code.callee_name_at(f.pc)) + " is not a constructor");
            ValueList args = array_values(regs[array]);
            acc = construct(regs[callee], args, acc.as_object());
            break;
        }
        case Bytecode::CallRuntime: {
            uint32_t id = U(), first = U(), count = U();
            acc = call_runtime(static_cast<Runtime>(id), f, regs + first, count);
            break;
        }
        case Bytecode::GetSuperConstructor: {
            Object* parent = acc.as_object()->get_prototype_of();
            if (!parent || !parent->is_constructor()) throw_type_error("Super constructor is not a constructor");
            acc = Value(parent);
            break;
        }
        case Bytecode::ThrowReferenceErrorIfHole: {
            uint32_t k = U();
            if (acc.is_empty()) throw_tdz(name_at(k));
            break;
        }
        case Bytecode::ThrowSuperNotCalledIfHole:
            if (acc.is_empty())
                throw_reference_error("Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
            break;
        case Bytecode::ThrowSuperAlreadyCalledIfNotHole:
            if (!acc.is_empty()) throw_reference_error("Super constructor may only be called once");
            break;
        case Bytecode::ThrowConstAssignError: U(); throw_type_error("Assignment to constant variable.");
        case Bytecode::ThrowIfNotObject: {
            uint32_t which = U();
            if (!acc.is_object())
                throw_type_error(which == 0 ? "Iterator result " + narrow(to_u16string(acc.is_symbol() ? Value() : acc)) + " is not an object"
                                            : "iterator.return() did not return an object");
            break;
        }
        case Bytecode::CreateClosure:
            acc = Value(make_closure(code.constants[U()].function, current_context(f), f.module));
            break;
        case Bytecode::CreateObjectLiteral: acc = Value(make_object()); break;
        case Bytecode::CreateArrayLiteral: acc = Value(make_array()); break;
        case Bytecode::CreateRegExpLiteral: {
            uint32_t p = U(), fl = U();
            acc = regexp_create(code.constants[p].value, code.constants[fl].value);
            break;
        }
        case Bytecode::GetTemplateObject:
            acc = Value(template_object(static_cast<const TemplateLiteral*>(code.constants[U()].node)));
            break;
        case Bytecode::CreateUnmappedArguments: acc = Value(make_arguments(f.arguments)); break;
        case Bytecode::CreateRestParameter: {
            size_t from = code.parameter_count - 1;
            ValueList rest;
            for (size_t i = from; i < f.arguments.size(); i++) rest.push_back(f.arguments[i]);
            acc = Value(make_array(rest));
            break;
        }
        case Bytecode::StaInArrayLiteral: {
            auto* a = static_cast<ArrayObject*>(regs[U()].as_object());
            if (acc.is_empty()) {
                a->elements.push_back(Value::empty());
                a->length++;
            } else {
                a->push(acc);
            }
            break;
        }
        case Bytecode::SpreadIntoArray: {
            auto* a = static_cast<ArrayObject*>(regs[U()].as_object());
            IteratorRecord it = get_iterator(acc);
            while (auto v = iterator_step_value(it)) a->push(*v);
            break;
        }
        case Bytecode::GetIterator: {
            uint32_t r = U(), async = U();
            IteratorRecord it = get_iterator(acc, async);
            regs[r] = Value(it.iterator);
            regs[r + 1] = it.next_method;
            break;
        }
        // The next value, or undefined once done, the done register set.
        case Bytecode::IteratorStepValue: {
            uint32_t r = U(), done = U();
            if (regs[done].is_boolean() && regs[done].as_boolean()) {
                acc = Value();
                break;
            }
            regs[done] = Value(true);
            IteratorRecord it{regs[r].as_object(), regs[r + 1], false};
            auto v = iterator_step_value(it);
            if (v) {
                regs[done] = Value(false);
                acc = *v;
            } else {
                acc = Value();
            }
            break;
        }
        case Bytecode::ForInEnumerate:
            regs[U()] = Value(heap().make<ForInIterator>(acc.is_nullish() ? nullptr : to_object(acc)));
            break;
        case Bytecode::ForInNext: {
            auto* it = static_cast<ForInIterator*>(regs[U()].as_object());
            auto k = it->next();
            acc = k ? Value(make_string(k->string)) : Value();
            break;
        }
        case Bytecode::SuspendGenerator: {
            auto kind = static_cast<SuspendKind>(U());
            SuspendedFrame* s = f.suspended;
            s->resume_pc = pc;
            f.suspend_kind = kind;
            if (kind == SuspendKind::Await) {
                await_in(s, acc);
                return Exit::Suspended;
            }
            if (kind == SuspendKind::AsyncYield) {
                // AsyncGeneratorYield (27.6.3.8): settles the front request,
                // then goes straight on with the next if one's waiting.
                GeneratorObject* gen = s->generator;
                async_generator_complete_step(gen, false, acc, false);
                if (gen->queue.empty()) {
                    gen->state = GeneratorObject::State::SuspendedYield;
                    return Exit::Suspended;
                }
                f.resume_mode = static_cast<ResumeMode>(gen->queue.front().kind);
                f.resume_value = gen->queue.front().value;
                break;
            }
            return Exit::Suspended;
        }
        case Bytecode::ResumeGenerator:
            regs[U()] = Value(static_cast<double>(static_cast<int>(f.resume_mode)));
            acc = f.resume_value;
            break;
        case Bytecode::Throw:
        case Bytecode::ReThrow: throw_value(acc); break;
        case Bytecode::Return: return Exit::Returned;
        }
    }
}

// Runs a frame until it returns or suspends, its value in the
// accumulator; an exception no handler in it catches leaves it.
Exit run(Frame& f) {
    FrameScope scope(f);
    for (;;) {
        try {
            return dispatch(f);
        } catch (const ThrowCompletion& e) {
            if (!find_handler(f, e.value)) throw;
        }
    }
}

// The first registers: this, the closure, new.target, the context,
// then the arguments.
void fill_registers(Value* regs, ScriptFunction* f, Value this_value, Args args, Object* new_target) {
    regs[kThisRegister] = this_value;
    regs[kClosureRegister] = Value(f);
    regs[kNewTargetRegister] = new_target ? Value(new_target) : Value();
    regs[kContextRegister] = f->context ? Value(f->context) : Value();
    uint32_t params = f->shared->parameter_count();
    for (uint32_t i = 0; i < params; i++) regs[kFirstParameterRegister + i] = i < args.size() ? args[i] : Value();
}

Frame frame_for(SuspendedFrame* s) {
    Frame f;
    f.function = s->function;
    f.shared = s->shared;
    f.code = s->shared->bytecode.get();
    f.registers = s->registers.data();
    f.register_count = static_cast<uint32_t>(s->registers.size());
    f.module = s->module;
    f.suspended = s;
    f.pc = s->resume_pc;
    return f;
}

// The call of a generator, an async function or an async generator:
// its frame in the heap, run until it first suspends.
Value invoke_suspendable(ScriptFunction* f, const BytecodeArray& code, Value this_value, Args args) {
    Realm* realm = current_realm();
    const FunctionNode* node = f->node;
    auto* s = heap().make<SuspendedFrame>();
    s->kind = node->is_generator ? (node->is_async ? SuspendedFrame::Kind::AsyncGenerator : SuspendedFrame::Kind::Generator)
                                 : SuspendedFrame::Kind::AsyncFunction;
    s->function = f;
    s->shared = f->shared;
    s->program = f->program;
    s->module = f->module;
    s->registers.assign(code.register_count, Value());
    fill_registers(s->registers.data(), f, this_value, args, nullptr);
    Frame frame = frame_for(s);
    frame.arguments = args;
    if (node->is_generator) {
        Value proto = f->get(u"prototype");
        Object* fallback = node->is_async ? realm->async_generator_prototype : realm->generator_prototype;
        auto* gen = heap().make<GeneratorObject>(proto.is_object() ? proto.as_object() : fallback, node->is_async);
        gen->frame = s;
        s->generator = gen;
        // FunctionDeclarationInstantiation now; the body on resumption.
        run(frame);
        return Value(gen);
    }
    PromiseCapability cap = new_promise_capability(Value(realm->promise_constructor));
    s->promise = Value(cap.promise);
    s->resolve = cap.resolve;
    s->reject = cap.reject;
    try {
        if (run(frame) == Exit::Returned) call(cap.resolve, Value(), Args(&frame.accumulator, 1));
    } catch (const ThrowCompletion& e) {
        call(cap.reject, Value(), Args(&e.value, 1));
    }
    return Value(cap.promise);
}

Value invoke(ScriptFunction* f, Value this_value, Args args, Object* new_target) {
    const BytecodeArray& code = ensure_compiled(*f->shared);
    if (f->node->is_generator || f->node->is_async) return invoke_suspendable(f, code, this_value, args);
    // Most frames fit here; bigger ones go in the heap.
    Value small[24];
    std::vector<Value> big;
    Value* regs = small;
    if (code.register_count > 24) {
        big.resize(code.register_count);
        regs = big.data();
    }
    fill_registers(regs, f, this_value, args, new_target);
    Frame frame;
    frame.function = f;
    frame.shared = f->shared;
    frame.code = &code;
    frame.registers = regs;
    frame.register_count = code.register_count;
    frame.module = f->module;
    frame.arguments = args;
    run(frame);
    return frame.accumulator;
}

// Resumes an async function's, async generator's or module's frame: an
// await's promise has settled, or a request came.
void resume_suspended(SuspendedFrame* s, ResumeMode mode, Value value) {
    Frame frame = frame_for(s);
    frame.resume_mode = mode;
    frame.resume_value = value;
    if (s->kind == SuspendedFrame::Kind::AsyncGenerator) {
        GeneratorObject* gen = s->generator;
        gen->state = GeneratorObject::State::Executing;
        try {
            if (run(frame) == Exit::Returned) async_generator_finished(gen, false, frame.accumulator);
        } catch (const ThrowCompletion& e) {
            async_generator_finished(gen, true, e.value);
        }
        return;
    }
    try {
        if (run(frame) == Exit::Returned) call(s->resolve, Value(), Args(&frame.accumulator, 1));
    } catch (const ThrowCompletion& e) {
        call(s->reject, Value(), Args(&e.value, 1));
    }
}

// AsyncGeneratorAwaitReturn (27.6.3.9).
void async_generator_await_return(GeneratorObject* gen) {
    gen->state = GeneratorObject::State::AwaitingReturn;
    Value value = gen->queue.front().value;
    Object* promise;
    try {
        promise = promise_resolve(current_realm()->promise_constructor, value);
    } catch (const ThrowCompletion& e) {
        async_generator_finished(gen, true, e.value);
        return;
    }
    auto settle = [](bool threw) {
        return [threw](NativeFunction& self, Value, Args args, Object*) -> Value {
            async_generator_finished(static_cast<GeneratorObject*>(self.slots[0].as_object()), threw, arg(args, 0));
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
        resume_suspended(gen->frame, static_cast<ResumeMode>(r.kind), r.value);
        return;
    }
}

}  // namespace

// ---- Function objects ----

ScriptFunction* make_closure(SharedFunctionInfo* shared, Context* context, ModuleRecord* module) {
    Realm* realm = current_realm();
    const FunctionNode* node = shared->node;
    auto* f = heap().make<ScriptFunction>(realm, function_prototype_for(node), shared, shared->program->shared_from_this(),
                                          context, module);
    f->constructor = !node->is_arrow && !node->is_method && !node->is_generator && !node->is_async;
    f->define(u"length", Value(expected_argument_count(node)), kConfigurable);
    f->define(u"name", Value(make_string(shared->name)), kConfigurable);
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

Value ScriptFunction::call(Value this_value, Args args) {
    if (node->is_class_constructor || default_constructor) {
        Property* name = properties.find(PropertyKey(u"name"));
        std::u16string n = name && name->value.is_string() ? name->value.as_string()->text : u"";
        throw_type_error("Class constructor " + narrow(n) + " cannot be invoked without 'new'");
    }
    return invoke(this, this_value, args, nullptr);
}

// [[Construct]] (10.2.2).
Value ScriptFunction::construct(Args args, Object* new_target) {
    bool derived = node->constructor == FunctionNode::Constructor::Derived;
    if (default_constructor) {
        if (derived) {
            // super(...args).
            Object* parent = get_prototype_of();
            if (!parent || !parent->is_constructor()) throw_type_error("Super constructor is not a constructor");
            Value result = js::construct(Value(parent), args, new_target);
            initialise_instance_elements(result.as_object(), this);
            return result;
        }
        Object* proto = get_prototype_from_constructor(new_target, &Realm::object_prototype);
        Object* self = make_object(proto);
        initialise_instance_elements(self, this);
        return Value(self);
    }
    if (derived) return invoke(this, Value::empty(), args, new_target);
    Object* proto = get_prototype_from_constructor(new_target, &Realm::object_prototype);
    Value self(make_object(proto));
    // The base case initialises the instance before the body runs.
    initialise_instance_elements(self.as_object(), this);
    Value result = invoke(this, self, args, new_target);
    return result.is_object() ? result : self;
}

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
    Frame frame = frame_for(gen->frame);
    frame.resume_mode = static_cast<ResumeMode>(kind);
    frame.resume_value = value;
    gen->state = S::Executing;
    Exit exit;
    try {
        exit = run(frame);
    } catch (const ThrowCompletion&) {
        gen->state = S::Completed;
        throw;
    }
    if (exit == Exit::Returned) {
        gen->state = S::Completed;
        return Value(create_iter_result(frame.accumulator, true));
    }
    gen->state = S::SuspendedYield;
    if (frame.suspend_kind == SuspendKind::YieldRaw) return frame.accumulator;
    return Value(create_iter_result(frame.accumulator, false));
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

// ---- Scripts (16.1) and modules ----

Value run_script(std::shared_ptr<const Program> program) {
    Realm* realm = current_realm();
    auto* env = static_cast<GlobalEnvironment*>(realm->global_env);
    std::shared_ptr<ProgramInfo> info = prepare_program(program);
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
        ScriptFunction* fo = make_closure(info->shared_for(f), nullptr, nullptr);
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
    const BytecodeArray& code = ensure_compiled(info->top);
    std::vector<Value> regs(code.register_count);
    regs[kThisRegister] = Value(env->global_this);
    Frame frame;
    frame.shared = &info->top;
    frame.code = &code;
    frame.registers = regs.data();
    frame.register_count = code.register_count;
    run(frame);
    return frame.accumulator;
}

Value evaluate_module_body(ModuleRecord* m) {
    SharedFunctionInfo& top = m->compiled->top;
    const BytecodeArray& code = ensure_compiled(top);
    if (!m->program->has_top_level_await) {
        std::vector<Value> regs(code.register_count);
        Frame frame;
        frame.shared = &top;
        frame.code = &code;
        frame.registers = regs.data();
        frame.register_count = code.register_count;
        frame.module = m;
        run(frame);
        return Value();
    }
    // With top-level await: run as an async function's body.
    auto* s = heap().make<SuspendedFrame>();
    s->kind = SuspendedFrame::Kind::Module;
    s->shared = &top;
    s->program = m->compiled;
    s->module = m;
    s->registers.assign(code.register_count, Value());
    PromiseCapability cap = new_promise_capability(Value(current_realm()->promise_constructor));
    s->promise = Value(cap.promise);
    s->resolve = cap.resolve;
    s->reject = cap.reject;
    Frame frame = frame_for(s);
    try {
        if (run(frame) == Exit::Returned) call(cap.resolve, Value(), Args(&frame.accumulator, 1));
    } catch (const ThrowCompletion& e) {
        call(cap.reject, Value(), Args(&e.value, 1));
    }
    return Value(cap.promise);
}

Value function_to_string(Object* f) {
    if (auto* s = dynamic_cast<ScriptFunction*>(f)) {
        if (s->class_node) return Value(make_string(s->class_node->source_text));
        if (s->node && !s->node->source_text.empty()) return Value(make_string(s->node->source_text));
    }
    std::u16string name;
    if (Property* p = f->properties.find(PropertyKey(u"name")); p && p->value.is_string()) name = p->value.as_string()->text;
    return Value(make_string(u"function " + name + u"() { [native code] }"));
}

}  // namespace js
