#pragma once

// What interpreter.cpp and modules.cpp share; not for the rest.

#include "js/builtins.h"
#include "js/interpreter.h"

namespace js {

// A body running on a coroutine: a generator's, an async function's, or
// a module graph's evaluation. What it's resumed with goes in
// resume_kind and resume_value; what it yields, in yielded.
class Activation {
public:
    Activation() = default;
    Coroutine coroutine;
    Resumption resume_kind = Resumption::Next;
    Value resume_value;
    Value yielded;
    bool yield_raw = false;  // yielded is already an iterator result (yield* in a generator)
    bool done = false, threw = false;
    Value result;
    // What the body starts with.
    ScriptFunction* function = nullptr;
    Environment* lexical = nullptr;
    Environment* variable = nullptr;
    std::vector<Value> args;
    void trace(Tracer& t);
};

// An async function's call: its coroutine and its promise.
class AsyncState : public Cell {
public:
    ~AsyncState() override = default;
    std::unique_ptr<Activation> activation;
    PromiseCapability capability{};
    Cell* keep_alive = nullptr;
    void trace(Tracer& t) override;
    void finalise() override;
};

// An execution context (9.4), on the native stack.
struct Frame {
    Frame* caller = nullptr;
    ScriptFunction* function = nullptr;
    Environment* lexical = nullptr;
    Environment* variable = nullptr;
    PrivateEnvironment* privates = nullptr;
    ModuleRecord* module = nullptr;
    std::shared_ptr<const Program> program;
    const Node* node = nullptr;  // where it's got to, for errors
    Activation* activation = nullptr;
    Cell* async_owner = nullptr;  // what the activation belongs to
};

extern thread_local Frame* t_frame;

struct FrameScope {
    explicit FrameScope(Frame& f) : frame(f) {
        f.caller = t_frame;
        t_frame = &f;
    }
    ~FrameScope() { t_frame = frame.caller; }
    Frame& frame;
};

// A module's environment, which has a this binding (undefined).
class ModuleEnvironment : public DeclarativeEnvironment {
public:
    using DeclarativeEnvironment::DeclarativeEnvironment;
    bool has_this_binding() const override { return true; }
};

struct Completion {
    enum class Type { Normal, Return, Break, Continue } type = Type::Normal;
    Value value = Value::empty();
    std::u16string target;
};

Completion execute_list(const NodeList& list);
Completion execute(const Node* n);
Value evaluate(const Node* n);
void instantiate_block(const Scope& scope, DeclarativeEnvironment* env);
ScriptFunction* instantiate_function(const FunctionNode* node, Environment* env, PrivateEnvironment* privates);
Value await_value(Value v);
// Starts a body on a coroutine for an async state, resolving its promise
// with the result.
void start_async(AsyncState* state);

}  // namespace js
