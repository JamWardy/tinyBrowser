#pragma once

// Running bytecode: the environments globals and modules are found in
// by name (section 9.1), contexts, ECMAScript function objects (10.2),
// generators and async functions (27.3 to 27.7), classes (15.7),
// scripts and modules (16).

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>

#include "js/ast.h"
#include "js/compiler.h"
#include "js/object.h"
#include "js/runtime.h"

namespace js {

class ModuleRecord;

// ---- Environment records (9.1), for what's found by name ----

struct Binding {
    Value value = Value::empty();  // empty while uninitialised (the TDZ)
    bool is_mutable = true;
    // A module's import, read through to the exporting module's binding.
    ModuleRecord* module = nullptr;
    std::u16string target_name;
};

class Environment : public Cell {
public:
    explicit Environment(Environment* outer) : outer(outer) {}
    Environment* outer;
    // The binding for a name here, if there is one.
    virtual Binding* find(const std::u16string& name) = 0;
    void trace(Tracer& t) override { t.mark(outer); }
};

class DeclarativeEnvironment : public Environment {
public:
    using Environment::Environment;
    std::unordered_map<std::u16string, Binding> bindings;
    Binding* find(const std::u16string& name) override;
    void create(const std::u16string& name, bool is_mutable, Value initial = Value::empty());
    void trace(Tracer& t) override;
};

// The global environment: the global object's properties, and the
// top-level let, const and class declarations of every script.
class GlobalEnvironment : public Environment {
public:
    GlobalEnvironment(Object* global, Object* this_value)
        : Environment(nullptr), global(global), global_this(this_value), declarative(heap().make<DeclarativeEnvironment>(nullptr)) {}
    Object* global;
    Object* global_this;
    DeclarativeEnvironment* declarative;
    std::set<std::u16string> var_names;
    Binding* find(const std::u16string& name) override { return declarative->find(name); }
    void trace(Tracer& t) override;
};

// A context (V8's): the variables one scope's inner functions capture,
// and the context outside it. It's an object only so registers can hold
// it; scripts never see one.
class Context : public Object {
public:
    Context(Context* previous, size_t slots, Value initial) : Object(nullptr), previous(previous), slots(slots, initial) {}
    Context* previous;
    std::vector<Value> slots;
    void trace(Tracer& t) override;
};

// ---- Functions ----

struct ClassField {
    PropertyKey key;
    PrivateName* private_name = nullptr;
    Value initialiser;  // a ScriptFunction, or undefined
};

class ScriptFunction : public FunctionObject {
public:
    ScriptFunction(Realm* realm, Object* prototype, SharedFunctionInfo* shared, std::shared_ptr<ProgramInfo> program,
                   Context* context, ModuleRecord* module)
        : FunctionObject(prototype, realm), shared(shared), node(shared->node), program(std::move(program)),
          context(context), module(module) {}

    SharedFunctionInfo* shared;
    const FunctionNode* node;
    std::shared_ptr<ProgramInfo> program;  // keeps the tree and the bytecode alive
    Context* context;
    Object* home_object = nullptr;
    ModuleRecord* module;
    bool constructor = false;
    // A class constructor's fields and private methods, set on each
    // instance (InitializeInstanceElements).
    std::vector<ClassField> fields;
    std::vector<PrivateElement> private_methods;
    // Its static elements while the class is being defined, run when
    // it's finished, in order: (is a static block, field or block).
    std::vector<std::pair<bool, ClassField>> static_items;
    std::vector<PrivateElement> static_private_methods;
    // A class with no constructor written gets this one.
    bool default_constructor = false;
    const ClassNode* class_node = nullptr;
    // A field initialiser's field, whose name an anonymous function
    // assigned in it takes.
    std::optional<PropertyKey> field_name;

    bool is_constructor() const override { return constructor; }
    Value call(Value this_value, Args args) override;
    Value construct(Args args, Object* new_target) override;
    void trace(Tracer& t) override;
};

// ---- Generators and async functions ----

// What a suspended body is resumed with (27.5.3.3).
enum class Resumption { Next, Throw, Return };

class GeneratorObject;

// A frame kept in the heap between runs: a generator's, an async
// function's, or a module's with top-level await.
class SuspendedFrame : public Cell {
public:
    enum class Kind { Generator, AsyncFunction, AsyncGenerator, Module } kind;
    ScriptFunction* function = nullptr;
    SharedFunctionInfo* shared = nullptr;
    std::shared_ptr<ProgramInfo> program;
    ModuleRecord* module = nullptr;
    std::vector<Value> registers;
    uint32_t resume_pc = 0;
    GeneratorObject* generator = nullptr;
    // An async function's or module's promise.
    Value promise, resolve, reject;
    void trace(Tracer& t) override;
};

class GeneratorObject : public Object {
public:
    GeneratorObject(Object* prototype, bool async) : Object(prototype), async(async) {}
    ObjectKind kind() const override { return async ? ObjectKind::AsyncGenerator : ObjectKind::Generator; }
    bool async;
    enum class State { SuspendedStart, SuspendedYield, Executing, AwaitingReturn, Completed } state = State::SuspendedStart;
    SuspendedFrame* frame = nullptr;
    // An async generator's queued requests (27.6.3.1).
    struct Request {
        Resumption kind;
        Value value;
        Object* promise;
        Value resolve, reject;
    };
    std::vector<Request> queue;
    void trace(Tracer& t) override;
};

// ---- Modules (16.2.1.6) ----

class ModuleRecord : public Cell {
public:
    std::shared_ptr<const Program> program;
    std::shared_ptr<ProgramInfo> compiled;
    std::u16string url;
    DeclarativeEnvironment* env = nullptr;
    Object* namespace_object = nullptr;
    Object* meta = nullptr;
    enum class Status { New, Linking, Linked, Evaluating, Evaluated } status = Status::New;
    Value evaluation_error = Value::empty();
    std::vector<std::u16string> requested;               // specifiers, in order
    std::map<std::u16string, ModuleRecord*> loaded;      // by specifier
    // The export entries, as the spec's ExportEntry records.
    struct ExportEntry {
        std::u16string export_name, module_request, import_name, local_name;
    };
    std::vector<ExportEntry> local_exports, indirect_exports, star_exports;
    void trace(Tracer& t) override;

    std::vector<std::u16string> exported_names(std::set<ModuleRecord*>& seen);
    // ResolveExport: the module and binding name an export comes from;
    // a null module means ambiguous, and nullopt not found. A binding
    // name of "*namespace*" is the module's namespace.
    std::optional<std::pair<ModuleRecord*, std::u16string>> resolve_export(
        const std::u16string& name, std::set<std::pair<ModuleRecord*, std::u16string>>& seen);
};

// ---- What the host gives the engine ----

class Host {
public:
    virtual ~Host() = default;
    // HostEnqueuePromiseJob: a job to run as a microtask; a callable.
    virtual void enqueue_job(Value job) = 0;
    // HostLoadImportedModule, done at once: the module a specifier names
    // from a referrer, fetched and parsed. Throws ThrowCompletion.
    virtual ModuleRecord* load_module(const std::u16string& referrer_url, const std::u16string& specifier) = 0;
    // HostPromiseRejectionTracker.
    virtual void promise_rejected(Object* promise, bool handled) = 0;
};
Host& host();
void set_host(Host* host);

// ---- Running code ----

// Sets up a realm with its intrinsics around the host's global object,
// which make_global creates once the realm's prototypes exist.
Realm* create_realm(const std::function<Object*(Realm*)>& make_global);

// ScriptEvaluation: runs a parsed script in the current realm, giving
// its completion value. Throws ThrowCompletion.
Value run_script(std::shared_ptr<const Program> program);

// A module record for parsed module source.
ModuleRecord* make_module(std::shared_ptr<const Program> program);
// Loads every module the graph needs, links and evaluates it, giving a
// promise for the end of evaluation.
Value run_module(ModuleRecord* module);

// Exposed for the built-ins.
Value make_regexp(const std::u16string& pattern, const std::u16string& flags);
Value function_to_string(Object* f);
Value import_dynamically(const std::u16string& referrer_url, Value specifier);
Object* module_namespace(ModuleRecord* module);

}  // namespace js
