#pragma once

// A coroutine built from a thread: its body runs on a thread of its own,
// and only one thread runs at a time, control passing back and forth.
// Generators and async functions run on these, as DESIGN.md says.

#include <condition_variable>
#include <functional>
#include <mutex>
#include <pthread.h>

namespace js {

class Tracer;

// Thrown inside a coroutine to unwind it when it's abandoned; scripts
// never catch it.
struct CoroutineAbort {};

class Coroutine {
public:
    explicit Coroutine(std::function<void()> body = nullptr);
    // The body, if it wasn't given at construction; before it starts.
    void set_body(std::function<void()> body) { body_ = std::move(body); }
    ~Coroutine();
    Coroutine(const Coroutine&) = delete;
    Coroutine& operator=(const Coroutine&) = delete;

    // From outside: runs the body until it suspends or finishes.
    void resume();
    // From inside the body: back to whoever resumed it, until resumed
    // again. Throws CoroutineAbort if it's being abandoned.
    void suspend();
    // Unwinds a suspended coroutine without running more of its script.
    void abort();

    // Marks what a suspended coroutine's stack refers to, scanning it
    // conservatively, as JavaScriptCore scans stacks.
    void trace_stack(Tracer& tracer) const;

    bool started() const { return started_; }
    bool finished() const { return finished_; }
    bool running() const { return running_; }

    // The coroutine whose body is running on this thread, if any.
    static Coroutine* current();

private:
    static void* entry(void* self);
    void wait_for(bool body_turn, std::unique_lock<std::mutex>& lock);

    std::function<void()> body_;
    pthread_t thread_{};
    std::mutex mutex_;
    std::condition_variable turn_changed_;
    bool body_turn_ = false;
    bool started_ = false, finished_ = false, running_ = false, aborting_ = false;
    // Where its stack was when it last suspended, for the collector to
    // scan from, up to the stack's top.
    const char* saved_sp_ = nullptr;
    const char* stack_top_ = nullptr;
};

}  // namespace js
