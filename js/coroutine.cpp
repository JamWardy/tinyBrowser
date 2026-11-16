#include "js/coroutine.h"

#include <csetjmp>
#include <unordered_set>

#include "js/value.h"

namespace js {

namespace {

thread_local Coroutine* t_current = nullptr;

constexpr size_t kStackSize = 4 * 1024 * 1024;

}  // namespace

void Coroutine::trace_stack(Tracer& t) const {
    if (!started_ || finished_ || running_ || !saved_sp_) return;
    const char* p = reinterpret_cast<const char*>(reinterpret_cast<uintptr_t>(saved_sp_) & ~uintptr_t(7));
    for (; p + sizeof(void*) <= stack_top_; p += sizeof(void*)) {
        void* word = *reinterpret_cast<void* const*>(p);
        if (heap().is_cell(word)) t.mark(static_cast<Cell*>(word));
    }
}

Coroutine* Coroutine::current() { return t_current; }

Coroutine::Coroutine(std::function<void()> body) : body_(std::move(body)) {}

Coroutine::~Coroutine() {
    if (started_ && !finished_) abort();
    if (started_) pthread_join(thread_, nullptr);
}

void* Coroutine::entry(void* self) {
    auto* c = static_cast<Coroutine*>(self);
    t_current = c;
    c->stack_top_ = static_cast<const char*>(pthread_get_stackaddr_np(pthread_self()));
    {
        std::unique_lock<std::mutex> lock(c->mutex_);
        c->wait_for(true, lock);
    }
    try {
        if (c->aborting_) throw CoroutineAbort{};
        c->body_();
    } catch (const CoroutineAbort&) {
    }
    std::unique_lock<std::mutex> lock(c->mutex_);
    c->finished_ = true;
    c->running_ = false;
    c->body_turn_ = false;
    c->turn_changed_.notify_all();
    return nullptr;
}

void Coroutine::wait_for(bool body_turn, std::unique_lock<std::mutex>& lock) {
    turn_changed_.wait(lock, [&] { return body_turn_ == body_turn; });
}

void Coroutine::resume() {
    if (finished_) return;
    Coroutine* resumer = t_current;
    if (!started_) {
        started_ = true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, kStackSize);
        pthread_create(&thread_, &attr, entry, this);
        pthread_attr_destroy(&attr);
    }
    std::unique_lock<std::mutex> lock(mutex_);
    running_ = true;
    body_turn_ = true;
    turn_changed_.notify_all();
    wait_for(false, lock);
    running_ = false;
    t_current = resumer;
}

void Coroutine::suspend() {
    // Registers onto the stack, so the collector sees what they hold.
    jmp_buf registers;
    setjmp(registers);
    saved_sp_ = reinterpret_cast<const char*>(&registers);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        running_ = false;
        body_turn_ = false;
        turn_changed_.notify_all();
        wait_for(true, lock);
        running_ = true;
    }
    saved_sp_ = nullptr;
    t_current = this;
    if (aborting_) throw CoroutineAbort{};
}

void Coroutine::abort() {
    if (!started_ || finished_) return;
    aborting_ = true;
    resume();
}

}  // namespace js
