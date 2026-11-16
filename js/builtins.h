#pragma once

// The built-in objects (sections 19 to 28), and what the interpreter
// needs from them.

#include "js/interpreter.h"
#include "js/runtime.h"

namespace js {

// Creates every intrinsic in the realm, and the global object's
// properties.
void install_builtins(Realm* realm);

// ---- Promises (27.2) ----

class PromiseObject : public Object {
public:
    explicit PromiseObject(Object* prototype) : Object(prototype) {}
    ObjectKind kind() const override { return ObjectKind::Promise; }
    enum class State { Pending, Fulfilled, Rejected } state = State::Pending;
    Value result;
    bool handled = false;
    struct Reaction {
        bool fulfill;
        Value capability_promise, capability_resolve, capability_reject;
        Value handler;  // undefined: pass through
    };
    std::vector<Reaction> fulfill_reactions, reject_reactions;
    void trace(Tracer& t) override;
};

struct PromiseCapability {
    Object* promise;
    Value resolve, reject;
};
PromiseCapability new_promise_capability(Value constructor);
Object* promise_resolve(Object* constructor, Value value);
void perform_promise_then(Object* promise, Value on_fulfilled, Value on_rejected, const PromiseCapability* result);

// %AsyncFromSyncIteratorPrototype% objects (27.1.6).
Object* make_async_from_sync_iterator(const IteratorRecord& sync);

// RegExpCreate (22.2.3.1).
Value regexp_create(Value pattern, Value flags);

// The generator objects' resumption, for %GeneratorPrototype%.
Value generator_resume(Value generator, Value value, Resumption kind);
Value async_generator_enqueue(Value generator, Value value, Resumption kind);

}  // namespace js
