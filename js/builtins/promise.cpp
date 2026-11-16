// Promise (27.2): its states, reactions as jobs for the host's
// microtask queue, and its combinators.

#include "js/builtins/internal.h"

namespace js {

void PromiseObject::trace(Tracer& t) {
    Object::trace(t);
    t.mark(result);
    for (auto* list : {&fulfill_reactions, &reject_reactions})
        for (const auto& r : *list) {
            t.mark(r.capability_promise);
            t.mark(r.capability_resolve);
            t.mark(r.capability_reject);
            t.mark(r.handler);
        }
}

namespace {

PromiseObject* as_promise(Value v) {
    return v.is_object() ? dynamic_cast<PromiseObject*>(v.as_object()) : nullptr;
}

// NewPromiseReactionJob (27.2.2.1): a job that runs the handler and
// settles the reaction's capability with what it gives.
void enqueue_reaction(const PromiseObject::Reaction& reaction, Value argument) {
    NativeFunction* job = make_function(u"", 0, [](NativeFunction& self, Value, Args, Object*) -> Value {
        bool fulfill = self.slots[0].as_boolean();
        Value handler = self.slots[1], argument = self.slots[2];
        Value promise = self.slots[3], resolve = self.slots[4], reject = self.slots[5];
        Value result;
        bool threw = false;
        if (handler.is_undefined()) {
            result = argument;
            threw = !fulfill;
        } else {
            try {
                result = call(handler, Value(), Args(&argument, 1));
            } catch (const ThrowCompletion& e) {
                result = e.value;
                threw = true;
            }
        }
        if (promise.is_undefined()) return Value();
        return call(threw ? reject : resolve, Value(), Args(&result, 1));
    });
    job->slots = {Value(reaction.fulfill), reaction.handler, argument, reaction.capability_promise,
                  reaction.capability_resolve, reaction.capability_reject};
    host().enqueue_job(Value(job));
}

void settle(PromiseObject* p, bool fulfilled, Value value) {
    auto reactions = fulfilled ? p->fulfill_reactions : p->reject_reactions;
    p->result = value;
    p->state = fulfilled ? PromiseObject::State::Fulfilled : PromiseObject::State::Rejected;
    p->fulfill_reactions.clear();
    p->reject_reactions.clear();
    if (!fulfilled && !p->handled) host().promise_rejected(p, false);
    for (const auto& r : reactions) enqueue_reaction(r, value);
}

// CreateResolvingFunctions (27.2.1.3).
std::pair<NativeFunction*, NativeFunction*> resolving_functions(PromiseObject* promise) {
    auto* already = heap().make<SlotObject>(nullptr, ObjectKind::Ordinary);
    already->slots = {Value(false)};
    NativeFunction* resolve = make_function(u"", 1, [](NativeFunction& self, Value, Args a, Object*) -> Value {
        auto* already = static_cast<SlotObject*>(self.slots[1].as_object());
        if (already->slots[0].as_boolean()) return Value();
        already->slots[0] = Value(true);
        auto* p = static_cast<PromiseObject*>(self.slots[0].as_object());
        Value resolution = arg(a, 0);
        if (resolution.is_object() && resolution.as_object() == p) {
            settle(p, false, Value(make_error(ErrorType::TypeError, u"Chaining cycle detected for promise #<Promise>")));
            return Value();
        }
        if (!resolution.is_object()) {
            settle(p, true, resolution);
            return Value();
        }
        Value then;
        try {
            then = resolution.as_object()->get(u"then");
        } catch (const ThrowCompletion& e) {
            settle(p, false, e.value);
            return Value();
        }
        if (!is_callable(then)) {
            settle(p, true, resolution);
            return Value();
        }
        // NewPromiseResolveThenableJob (27.2.2.2).
        NativeFunction* job = make_function(u"", 0, [](NativeFunction& job, Value, Args, Object*) -> Value {
            auto* p = static_cast<PromiseObject*>(job.slots[0].as_object());
            auto [res, rej] = resolving_functions(p);
            try {
                ValueList fns{Value(res), Value(rej)};
                call(job.slots[2], job.slots[1], fns);
            } catch (const ThrowCompletion& e) {
                call(Value(rej), Value(), Args(&e.value, 1));
            }
            return Value();
        });
        job->slots = {Value(p), resolution, then};
        host().enqueue_job(Value(job));
        return Value();
    });
    NativeFunction* reject = make_function(u"", 1, [](NativeFunction& self, Value, Args a, Object*) -> Value {
        auto* already = static_cast<SlotObject*>(self.slots[1].as_object());
        if (already->slots[0].as_boolean()) return Value();
        already->slots[0] = Value(true);
        settle(static_cast<PromiseObject*>(self.slots[0].as_object()), false, arg(a, 0));
        return Value();
    });
    resolve->slots = {Value(promise), Value(already)};
    reject->slots = {Value(promise), Value(already)};
    return {resolve, reject};
}

Value get_promise_resolve(Value constructor) {
    Value resolve = constructor.as_object()->get(u"resolve");
    if (!is_callable(resolve)) throw_type_error("Promise resolve is not a function");
    return resolve;
}

// The shared bookkeeping Promise.all and its kin keep: the values so far
// and how many are still to come.
struct Combinator {
    ArrayObject* values;
    SlotObject* remaining;  // slots[0]: the count
};

}  // namespace

PromiseCapability new_promise_capability(Value constructor) {
    if (!is_constructor(constructor)) throw_type_error("Promise resolver is not a constructor");
    if (constructor.as_object() == current_realm()->promise_constructor) {
        auto* p = heap().make<PromiseObject>(current_realm()->promise_prototype);
        auto [resolve, reject] = resolving_functions(p);
        return {p, Value(resolve), Value(reject)};
    }
    auto* holder = heap().make<SlotObject>(nullptr, ObjectKind::Ordinary);
    holder->slots = {Value(), Value()};
    NativeFunction* executor = make_function(u"", 2, [](NativeFunction& self, Value, Args a, Object*) -> Value {
        auto* h = static_cast<SlotObject*>(self.slots[0].as_object());
        if (!h->slots[0].is_undefined() || !h->slots[1].is_undefined()) throw_type_error("Promise executor has already been invoked with non-undefined arguments");
        h->slots[0] = arg(a, 0);
        h->slots[1] = arg(a, 1);
        return Value();
    });
    executor->slots = {Value(holder)};
    Value e(executor);
    Value promise = construct(constructor, Args(&e, 1));
    if (!is_callable(holder->slots[0]) || !is_callable(holder->slots[1])) throw_type_error("Promise resolve or reject function is not callable");
    return {promise.as_object(), holder->slots[0], holder->slots[1]};
}

Object* promise_resolve(Object* constructor, Value x) {
    if (PromiseObject* p = as_promise(x)) {
        if (same_value(p->get(u"constructor"), Value(constructor))) return p;
    }
    PromiseCapability cap = new_promise_capability(Value(constructor));
    call(cap.resolve, Value(), Args(&x, 1));
    return cap.promise;
}

void perform_promise_then(Object* promise, Value on_fulfilled, Value on_rejected, const PromiseCapability* result) {
    auto* p = static_cast<PromiseObject*>(promise);
    PromiseObject::Reaction f{true, {}, {}, {}, is_callable(on_fulfilled) ? on_fulfilled : Value()};
    PromiseObject::Reaction r{false, {}, {}, {}, is_callable(on_rejected) ? on_rejected : Value()};
    if (result) {
        for (auto* reaction : {&f, &r}) {
            reaction->capability_promise = Value(result->promise);
            reaction->capability_resolve = result->resolve;
            reaction->capability_reject = result->reject;
        }
    }
    if (p->state == PromiseObject::State::Pending) {
        p->fulfill_reactions.push_back(f);
        p->reject_reactions.push_back(r);
    } else if (p->state == PromiseObject::State::Fulfilled) {
        enqueue_reaction(f, p->result);
    } else {
        if (!p->handled) host().promise_rejected(p, true);
        enqueue_reaction(r, p->result);
    }
    p->handled = true;
}

void install_promise(Realm* r) {
    Object* proto = make_object();
    r->promise_prototype = proto;
    NativeFunction* ctor = make_class(r, u"Promise", 1, proto, [](NativeFunction&, Value, Args a, Object* new_target) -> Value {
        if (!new_target) throw_type_error("Promise constructor cannot be invoked without 'new'");
        Value executor = arg(a, 0);
        if (!is_callable(executor)) throw_type_error("Promise resolver " + to_utf8(type_of(executor)) + " is not a function");
        auto* p = heap().make<PromiseObject>(get_prototype_from_constructor(new_target, &Realm::promise_prototype));
        auto [resolve, reject] = resolving_functions(p);
        try {
            ValueList fns{Value(resolve), Value(reject)};
            call(executor, Value(), fns);
        } catch (const ThrowCompletion& e) {
            call(Value(reject), Value(), Args(&e.value, 1));
        }
        return Value(p);
    });
    r->promise_constructor = ctor;

    define_method(ctor, u"resolve", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        if (!self.is_object()) throw_type_error("PromiseResolve called on non-object");
        return Value(promise_resolve(self.as_object(), arg(a, 0)));
    });
    define_method(ctor, u"reject", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        PromiseCapability cap = new_promise_capability(self);
        Value reason = arg(a, 0);
        call(cap.reject, Value(), Args(&reason, 1));
        return Value(cap.promise);
    });
    define_method(ctor, u"withResolvers", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {
        PromiseCapability cap = new_promise_capability(self);
        Object* o = make_object();
        create_data_property_or_throw(o, u"promise", Value(cap.promise));
        create_data_property_or_throw(o, u"resolve", cap.resolve);
        create_data_property_or_throw(o, u"reject", cap.reject);
        return Value(o);
    });
    // all, allSettled and any: each element's settling recorded at its
    // index, the result settled once none remain.
    enum class Kind { All, AllSettled, Any };
    auto combinator = [](Kind kind) {
        return [kind](NativeFunction&, Value self, Args a, Object*) -> Value {
            PromiseCapability cap = new_promise_capability(self);
            try {
                Value resolve = get_promise_resolve(self);
                IteratorRecord it = get_iterator(arg(a, 0));
                ArrayObject* values = make_array();
                auto* remaining = heap().make<SlotObject>(nullptr, ObjectKind::Ordinary);
                remaining->slots = {Value(1)};
                auto finish = [kind](ArrayObject* values, PromiseCapability cap) {
                    Value v(values);
                    if (kind == Kind::Any) {
                        Object* e = make_error(ErrorType::AggregateError, u"All promises were rejected");
                        e->define(u"errors", v);
                        Value ev(e);
                        call(cap.reject, Value(), Args(&ev, 1));
                    } else {
                        call(cap.resolve, Value(), Args(&v, 1));
                    }
                };
                double index = 0;
                for (;;) {
                    std::optional<Value> next;
                    try {
                        next = iterator_step_value(it);
                    } catch (const ThrowCompletion&) {
                        it.done = true;
                        throw;
                    }
                    if (!next) {
                        double left = remaining->slots[0].as_number() - 1;
                        remaining->slots[0] = Value(left);
                        if (left == 0) finish(values, cap);
                        return Value(cap.promise);
                    }
                    values->push(Value());
                    Value p = call(resolve, self, Args(&*next, 1));
                    auto element = [](Kind kind, bool rejected) {
                        return [kind, rejected](NativeFunction& f, Value, Args args, Object*) -> Value {
                            auto* called = static_cast<SlotObject*>(f.slots[5].as_object());
                            if (called->slots[0].as_boolean()) return Value();
                            called->slots[0] = Value(true);
                            auto* values = static_cast<ArrayObject*>(f.slots[0].as_object());
                            auto* remaining = static_cast<SlotObject*>(f.slots[1].as_object());
                            double index = f.slots[2].as_number();
                            Value x = arg(args, 0);
                            if (kind == Kind::AllSettled) {
                                Object* o = make_object();
                                create_data_property_or_throw(o, u"status", Value(make_string(rejected ? "rejected" : "fulfilled")));
                                create_data_property_or_throw(o, rejected ? u"reason" : u"value", x);
                                x = Value(o);
                            }
                            values->define_own_property(PropertyKey(static_cast<uint32_t>(index)), Descriptor::data(x));
                            double left = remaining->slots[0].as_number() - 1;
                            remaining->slots[0] = Value(left);
                            if (left == 0) {
                                Value v(values);
                                if (kind == Kind::Any) {
                                    Object* e = make_error(ErrorType::AggregateError, u"All promises were rejected");
                                    e->define(u"errors", v);
                                    Value ev(e);
                                    call(f.slots[4], Value(), Args(&ev, 1));
                                } else {
                                    call(f.slots[3], Value(), Args(&v, 1));
                                }
                            }
                            return Value();
                        };
                    };
                    auto* called = heap().make<SlotObject>(nullptr, ObjectKind::Ordinary);
                    called->slots = {Value(false)};
                    auto make_element = [&](bool rejected) {
                        NativeFunction* f = make_function(u"", 1, element(kind, rejected));
                        f->slots = {Value(values), Value(remaining), Value(index), cap.resolve, cap.reject, Value(called)};
                        return Value(f);
                    };
                    remaining->slots[0] = Value(remaining->slots[0].as_number() + 1);
                    Value on_fulfilled, on_rejected;
                    if (kind == Kind::All) {
                        on_fulfilled = make_element(false);
                        on_rejected = cap.reject;
                    } else if (kind == Kind::AllSettled) {
                        on_fulfilled = make_element(false);
                        on_rejected = make_element(true);
                    } else {
                        on_fulfilled = cap.resolve;
                        on_rejected = make_element(true);
                    }
                    ValueList then_args{on_fulfilled, on_rejected};
                    invoke(p, u"then", then_args);
                    index++;
                }
            } catch (const ThrowCompletion& e) {
                call(cap.reject, Value(), Args(&e.value, 1));
                return Value(cap.promise);
            }
        };
    };
    define_method(ctor, u"all", 1, combinator(Kind::All));
    define_method(ctor, u"allSettled", 1, combinator(Kind::AllSettled));
    define_method(ctor, u"any", 1, combinator(Kind::Any));
    define_method(ctor, u"race", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        PromiseCapability cap = new_promise_capability(self);
        try {
            Value resolve = get_promise_resolve(self);
            IteratorRecord it = get_iterator(arg(a, 0));
            while (auto next = iterator_step_value(it)) {
                Value p = call(resolve, self, Args(&*next, 1));
                ValueList then_args{cap.resolve, cap.reject};
                invoke(p, u"then", then_args);
            }
        } catch (const ThrowCompletion& e) {
            call(cap.reject, Value(), Args(&e.value, 1));
        }
        return Value(cap.promise);
    });

    define_method(proto, u"then", 2, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        PromiseObject* p = as_promise(self);
        if (!p) throw_type_error("Method Promise.prototype.then called on incompatible receiver");
        Object* c = species_constructor(p, current_realm()->promise_constructor);
        PromiseCapability cap = new_promise_capability(Value(c));
        perform_promise_then(p, arg(a, 0), arg(a, 1), &cap);
        return Value(cap.promise);
    });
    define_method(proto, u"catch", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        ValueList args{Value(), arg(a, 0)};
        return invoke(self, u"then", args);
    });
    define_method(proto, u"finally", 1, [](NativeFunction&, Value self, Args a, Object*) -> Value {
        if (!self.is_object()) throw_type_error("Promise.prototype.finally called on non-object");
        Object* c = species_constructor(self.as_object(), current_realm()->promise_constructor);
        Value on_finally = arg(a, 0);
        if (!is_callable(on_finally)) {
            ValueList args{on_finally, on_finally};
            return invoke(self, u"then", args);
        }
        // Each passes the value or reason through once onFinally's
        // promise settles.
        auto through = [](bool rejected) {
            return [rejected](NativeFunction& f, Value, Args args, Object*) -> Value {
                Value result = call(f.slots[0], Value());
                Object* p = promise_resolve(f.slots[1].as_object(), result);
                Value v = arg(args, 0);
                NativeFunction* pass = make_function(u"", 0, [rejected](NativeFunction& g, Value, Args, Object*) -> Value {
                    if (rejected) throw ThrowCompletion{g.slots[0]};
                    return g.slots[0];
                });
                pass->slots = {v};
                ValueList then_args{Value(pass)};
                return invoke(Value(p), u"then", then_args);
            };
        };
        NativeFunction* then_finally = make_function(u"", 1, through(false));
        NativeFunction* catch_finally = make_function(u"", 1, through(true));
        then_finally->slots = catch_finally->slots = {on_finally, Value(c)};
        ValueList args{Value(then_finally), Value(catch_finally)};
        return invoke(self, u"then", args);
    });
    proto->define(symbols().to_string_tag, Value(make_string("Promise")), kConfigurable);
}

}  // namespace js
