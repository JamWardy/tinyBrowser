// The bytecode generator, as V8's BytecodeGenerator: one pass over a
// function's tree, the result of each expression in the accumulator.

#include "js/compiler.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <set>

#include "js/runtime.h"

namespace js {

bool g_print_bytecode = false;

std::u16string shared_function_name(const SharedFunctionInfo* f) {
    if (!f) return u"";
    if (!f->node) return u"";
    return f->name;
}

SharedFunctionInfo* ProgramInfo::shared_for(const FunctionNode* node) {
    auto& slot = functions[node];
    if (!slot) {
        slot = std::make_unique<SharedFunctionInfo>();
        slot->node = node;
        slot->program = this;
        slot->scope = scopes->scope_of(node);
        slot->name = node->name == u"*default*" ? u"default" : node->name;
    }
    return slot.get();
}

std::shared_ptr<ProgramInfo> prepare_program(std::shared_ptr<const Program> program) {
    auto info = std::make_shared<ProgramInfo>();
    info->program = program;
    info->scopes = analyse_scopes(*program);
    info->top.program = info.get();
    info->top.scope = info->scopes->top;
    return info;
}

namespace {

using Label = BytecodeBuilder::Label;
using B = Bytecode;

// How an expression is described in "x is not a function".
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

bool is_anonymous_definition(const Node* n) {
    if (n->kind == Node::Kind::Function) {
        auto* f = static_cast<const FunctionNode*>(n);
        return f->name.empty() && !f->is_method;
    }
    if (n->kind == Node::Kind::Class) return static_cast<const ClassNode*>(n)->name.empty();
    return false;
}

// A small integer, as LdaSmi and the Smi operators take.
std::optional<int32_t> small_integer(const Node* n) {
    if (n->kind != Node::Kind::Number) return std::nullopt;
    double v = static_cast<const NumberLiteral*>(n)->value;
    if (v != std::trunc(v) || v < -1e9 || v > 1e9 || (v == 0 && std::signbit(v))) return std::nullopt;
    return static_cast<int32_t>(v);
}

enum class Store { Assign, Init, Raw };
enum class Command { Break, Continue, Return };

// What a break, continue or return passes through on its way out.
struct Control {
    enum class Kind { Breakable, TryFinally, Context } kind;
    explicit Control(Kind k) : kind(k) {}
    // Breakable: a loop, switch or labelled statement.
    std::vector<std::u16string> labels;
    bool is_loop = false, is_switch = false;
    Label* break_target = nullptr;
    Label* continue_target = nullptr;
    // TryFinally: the token and value registers, and the commands that
    // went through it, each with its token (0 is a rethrow).
    uint32_t token_register = 0, value_register = 0;
    Label* finally_label = nullptr;
    struct Entry {
        Command command;
        Control* target;
    };
    std::vector<Entry> commands;
    // Context: the register holding the context outside it.
    uint32_t saved_context = 0;

    int token_for(Command c, Control* target) {
        for (size_t i = 0; i < commands.size(); i++)
            if (commands[i].command == c && commands[i].target == target) return static_cast<int>(i) + 1;
        commands.push_back({c, target});
        return static_cast<int>(commands.size());
    }
};

class Generator {
public:
    Generator(ProgramInfo& info, SharedFunctionInfo& shared)
        : info_(info), fn_(shared.node), b_(shared.parameter_count()), scope_(shared.scope),
          closure_(shared.scope) {
        first_temp_ = kFirstParameterRegister + shared.parameter_count() + closure_->register_count;
        next_temp_ = max_temp_ = first_temp_;
        if (fn_) {
            async_ = fn_->is_async;
            generator_ = fn_->is_generator;
            derived_ = fn_->constructor == FunctionNode::Constructor::Derived;
        } else {
            module_ = info.program->is_module;
            async_ = module_ && info.program->has_top_level_await;
        }
    }

    std::unique_ptr<BytecodeArray> generate() {
        if (fn_) function_body();
        else top_level();
        return b_.finish(max_temp_);
    }

private:
    // ---- Registers ----

    uint32_t temp() {
        uint32_t r = next_temp_++;
        max_temp_ = std::max(max_temp_, next_temp_);
        return r;
    }
    uint32_t temps(uint32_t n) {
        uint32_t first = next_temp_;
        next_temp_ += n;
        max_temp_ = std::max(max_temp_, next_temp_);
        return first;
    }
    struct RegisterScope {
        explicit RegisterScope(Generator& g) : g(g), saved(g.next_temp_) {}
        ~RegisterScope() { g.next_temp_ = saved; }
        Generator& g;
        uint32_t saved;
    };

    void position(const Node* n) {
        if (n && n->line) b_.set_position(n->line, n->column);
    }
    void smi(int64_t v) {
        if (v == 0) b_.emit(B::LdaZero);
        else b_.emit(B::LdaSmi, {v});
    }
    void constant_string(const std::u16string& s) { b_.emit(B::LdaConstant, {b_.add_string(s)}); }
    void mov(uint32_t from, uint32_t to) {
        if (from != to) b_.emit(B::Mov, {from, to});
    }
    // A call to a runtime function with these registers, contiguous.
    void runtime(Runtime id, uint32_t first, uint32_t count) {
        b_.emit(B::CallRuntime, {static_cast<int64_t>(id), first, count});
    }

    // ---- Variables ----

    bool known_initialised(const Variable* v) const {
        return initialised_.count(v) && v->scope->kind != ScopeInfo::Kind::Switch && v->scope->closure == closure_;
    }

    // How many contexts out from the current one a scope's is.
    uint32_t context_depth(const ScopeInfo* target) const {
        uint32_t depth = 0;
        for (const ScopeInfo* s = scope_; s && s != target; s = s->outer)
            if (s->needs_context()) depth++;
        return depth;
    }

    void load_slot(const Variable* v) {
        uint32_t depth = context_depth(v->scope);
        if (depth == 0) b_.emit(B::LdaCurrentContextSlot, {v->index});
        else b_.emit(B::LdaContextSlot, {v->index, depth});
    }
    void store_slot(const Variable* v) {
        uint32_t depth = context_depth(v->scope);
        if (depth == 0) b_.emit(B::StaCurrentContextSlot, {v->index});
        else b_.emit(B::StaContextSlot, {v->index, depth});
    }

    void load_raw(const Variable* v) {
        if (v->location == Variable::Location::Register) b_.load_register(v->index);
        else load_slot(v);
    }

    void load_variable(const std::u16string& name, bool inside_typeof = false) {
        Resolution r = resolve(scope_, name);
        Variable* v = r.variable;
        if (!v) {
            if (name == u".this") {
                if (module_) b_.emit(B::LdaUndefined);
                else runtime(Runtime::GetGlobalThis, 0, 0);
                return;
            }
            if (name == u".new_target" || name == u".function") {
                b_.emit(B::LdaUndefined);
                return;
            }
            b_.emit(inside_typeof ? B::LdaGlobalInsideTypeof : B::LdaGlobal, {b_.add_string(name)});
            return;
        }
        switch (v->location) {
        case Variable::Location::Global:
            b_.emit(inside_typeof ? B::LdaGlobalInsideTypeof : B::LdaGlobal, {b_.add_string(name)});
            return;
        case Variable::Location::Module: b_.emit(B::LdaModuleVariable, {b_.add_string(name)}); return;
        default: break;
        }
        load_raw(v);
        if (v->kind == Variable::Kind::This && v->scope->function &&
            v->scope->function->constructor == FunctionNode::Constructor::Derived)
            b_.emit(B::ThrowSuperNotCalledIfHole);
        else if (v->lexical() && !known_initialised(v))
            b_.emit(B::ThrowReferenceErrorIfHole, {b_.add_string(name)});
    }

    // Stores the accumulator, which it keeps.
    void store_variable(const std::u16string& name, Store mode) {
        Resolution r = resolve(scope_, name);
        Variable* v = r.variable;
        if (!v || v->location == Variable::Location::Global) {
            b_.emit(B::StaGlobal, {b_.add_string(name), mode == Store::Assign ? 0 : 1});
            return;
        }
        if (v->location == Variable::Location::Module) {
            b_.emit(B::StaModuleVariable, {b_.add_string(name), mode == Store::Assign ? 0 : 1});
            return;
        }
        if (mode == Store::Assign) {
            bool check = v->lexical() && !known_initialised(v);
            if (v->immutable() || check) {
                RegisterScope rs(*this);
                uint32_t value = temp();
                b_.store_register(value);
                if (check) {
                    load_raw(v);
                    b_.emit(B::ThrowReferenceErrorIfHole, {b_.add_string(name)});
                }
                if (v->immutable()) {
                    b_.emit(B::ThrowConstAssignError, {b_.add_string(name)});
                    return;
                }
                b_.load_register(value);
            }
        }
        if (v->location == Variable::Location::Register) b_.store_register(v->index);
        else store_slot(v);
        if (mode == Store::Init) initialised_.insert(v);
    }

    // ---- Scopes ----

    struct ScopeEntry {
        ScopeInfo* saved = nullptr;
        bool pushed = false;
        Control control{Control::Kind::Context};
    };

    // Enters a scope: its context pushed, if it has one, and its let,
    // const and class bindings set to the hole.
    void enter(ScopeInfo* s, ScopeEntry& e) {
        e.saved = scope_;
        if (s && s->needs_context()) {
            e.control.saved_context = temp();
            b_.emit(B::CreateBlockContext, {s->context_slots});
            b_.emit(B::PushContext, {e.control.saved_context});
            e.pushed = true;
            controls_.push_back(&e.control);
        }
        if (s) scope_ = s;
        if (s) set_holes(s);
    }
    void leave(ScopeEntry& e) {
        if (e.pushed) {
            b_.emit(B::PopContext, {e.control.saved_context});
            controls_.pop_back();
        }
        scope_ = e.saved;
    }

    void set_holes(ScopeInfo* s) {
        for (const auto& v : s->variables) {
            if (!v->lexical() || v->location != Variable::Location::Register) continue;
            b_.emit(B::LdaTheHole);
            b_.store_register(v->index);
            initialised_.erase(v.get());
        }
    }

    // A block's function declarations, made as it's entered.
    void hoist_functions(const std::vector<FunctionNode*>& functions) {
        for (const FunctionNode* f : functions) {
            b_.emit(B::CreateClosure, {function_constant(f)});
            store_variable(f->name, Store::Init);
        }
    }

    uint32_t function_constant(const FunctionNode* f) {
        SharedFunctionInfo* shared = info_.shared_for(f);
        return b_.add_constant({BytecodeArray::Constant::Kind::Function, Value(), shared, nullptr, 0});
    }

    // ---- Control flow ----

    void command(Command c, Control* target) {
        for (size_t i = controls_.size(); i-- > 0;) {
            Control* ctl = controls_[i];
            if (c != Command::Return && ctl == target) {
                b_.jump(B::Jump, c == Command::Break ? *ctl->break_target : *ctl->continue_target);
                return;
            }
            if (ctl->kind == Control::Kind::Context) {
                b_.emit(B::PopContext, {ctl->saved_context});
            } else if (ctl->kind == Control::Kind::TryFinally) {
                if (c == Command::Return) b_.store_register(ctl->value_register);
                smi(ctl->token_for(c, target));
                b_.store_register(ctl->token_register);
                b_.jump(B::Jump, *ctl->finally_label);
                return;
            }
        }
        emit_return();
    }

    // The function's return, with the accumulator.
    void emit_return() {
        if (derived_ && !fn_->is_arrow) {
            RegisterScope rs(*this);
            uint32_t args = temps(2);
            b_.store_register(args);
            load_raw(resolve(scope_, u".this").variable);
            b_.store_register(args + 1);
            runtime(Runtime::DerivedConstructorResult, args, 2);
        }
        b_.emit(B::Return);
    }

    // try { body } finally { finalizer }, as V8 compiles it: whatever
    // leaves the body sets a token and goes through the finally block,
    // which then carries on as the token says.
    void try_finally(const std::function<void()>& body, const std::function<void(uint32_t token)>& finalizer) {
        RegisterScope rs(*this);
        Control tf(Control::Kind::TryFinally);
        tf.token_register = temp();
        tf.value_register = temp();
        Label finally_label;
        tf.finally_label = &finally_label;
        uint32_t context = temp();
        mov(kContextRegister, context);
        size_t start = b_.boundary();
        controls_.push_back(&tf);
        body();
        controls_.pop_back();
        size_t end = b_.boundary();
        smi(-1);
        b_.store_register(tf.token_register);
        b_.jump(B::Jump, finally_label);
        // An exception: token 0, the value it threw.
        b_.add_handler(start, end, b_.boundary(), context);
        b_.store_register(tf.value_register);
        smi(0);
        b_.store_register(tf.token_register);
        b_.bind(finally_label);
        finalizer(tf.token_register);
        // Carry on as the token says; -1 falls through.
        Label after;
        uint32_t table = b_.add_jump_table(tf.commands.size() + 1);
        b_.load_register(tf.token_register);
        b_.emit(B::SwitchOnSmiNoFeedback, {table, static_cast<int64_t>(tf.commands.size() + 1), 0});
        b_.jump(B::Jump, after);
        b_.bind_table_entry(table, 0);
        b_.load_register(tf.value_register);
        b_.emit(B::ReThrow);
        for (size_t i = 0; i < tf.commands.size(); i++) {
            b_.bind_table_entry(table, i + 1);
            if (tf.commands[i].command == Command::Return) b_.load_register(tf.value_register);
            command(tf.commands[i].command, tf.commands[i].target);
        }
        b_.bind(after);
    }

    Control* find_target(const Jump* j, bool is_continue) {
        for (size_t i = controls_.size(); i-- > 0;) {
            Control* c = controls_[i];
            if (c->kind != Control::Kind::Breakable) continue;
            if (j->label.empty()) {
                if (c->is_loop || (!is_continue && c->is_switch)) return c;
            } else if (std::find(c->labels.begin(), c->labels.end(), j->label) != c->labels.end()) {
                if (!is_continue || c->is_loop) return c;
            }
        }
        throw_syntax_error("Illegal break or continue");
    }

    // ---- Generators and await ----

    // Suspends with the accumulator, then on resumption acts on how:
    // throw throws, return returns, next gives the value.
    void suspend(SuspendKind kind, bool can_return) {
        RegisterScope rs(*this);
        uint32_t mode = temp(), value = temp();
        b_.emit(B::SuspendGenerator, {static_cast<int64_t>(kind)});
        b_.emit(B::ResumeGenerator, {mode});
        b_.store_register(value);
        Label next, returning;
        b_.load_register(mode);
        b_.jump(B::JumpIfToBooleanFalse, next);
        if (can_return) {
            smi(static_cast<int>(ResumeMode::Throw));
            b_.emit(B::TestEqualStrict, {mode});
            b_.jump(B::JumpIfFalse, returning);
        }
        b_.load_register(value);
        b_.emit(B::Throw);
        if (can_return) {
            b_.bind(returning);
            b_.load_register(value);
            // An async generator's return awaits its value.
            if (async_ && generator_) await();
            command(Command::Return, nullptr);
        }
        b_.bind(next);
        b_.load_register(value);
    }

    void await() { suspend(SuspendKind::Await, false); }

    void yield(const Yield* y) {
        if (y->delegate) return yield_star(y);
        if (y->argument) visit(y->argument.get());
        else b_.emit(B::LdaUndefined);
        if (async_) {
            await();
            suspend(SuspendKind::AsyncYield, true);
        } else {
            suspend(SuspendKind::Yield, true);
        }
    }

    // yield* (15.5.5), as a loop, as V8 compiles it.
    void yield_star(const Yield* y) {
        RegisterScope rs(*this);
        // iterator, next method, mode, received, async: YieldStarStep's
        // registers.
        uint32_t it = temps(5);
        uint32_t mode = it + 2, received = it + 3, async_flag = it + 4;
        uint32_t inner = temp();
        visit(y->argument.get());
        b_.emit(B::GetIterator, {it, async_ ? 1 : 0});
        b_.emit(B::LdaUndefined);
        b_.store_register(received);
        smi(0);
        b_.store_register(mode);
        b_.emit(async_ ? B::LdaTrue : B::LdaFalse);
        b_.store_register(async_flag);
        Label loop, done, not_done, returning, no_throw_method, end;
        b_.bind(loop);
        runtime(Runtime::YieldStarStep, it, 5);
        b_.store_register(inner);
        // Mode 3: return with no return method; 4: throw with no throw
        // method, the iterator to close first.
        smi(3);
        b_.emit(B::TestEqualStrict, {mode});
        b_.jump(B::JumpIfTrue, returning);
        smi(4);
        b_.emit(B::TestEqualStrict, {mode});
        b_.jump(B::JumpIfTrue, no_throw_method);
        b_.load_register(inner);
        if (async_) await();
        b_.emit(B::ThrowIfNotObject, {0});
        b_.store_register(inner);
        b_.emit(B::GetNamedProperty, {inner, b_.add_string(u"done")});
        b_.jump(B::JumpIfToBooleanFalse, not_done);
        b_.emit(B::GetNamedProperty, {inner, b_.add_string(u"value")});
        b_.store_register(received);
        smi(static_cast<int>(ResumeMode::Return));
        b_.emit(B::TestEqualStrict, {mode});
        b_.jump(B::JumpIfFalse, done);
        b_.load_register(received);
        command(Command::Return, nullptr);
        b_.bind(not_done);
        {
            RegisterScope inner_scope(*this);
            uint32_t resumed = temp();
            if (async_) {
                b_.emit(B::GetNamedProperty, {inner, b_.add_string(u"value")});
                b_.emit(B::SuspendGenerator, {static_cast<int64_t>(SuspendKind::AsyncYield)});
            } else {
                b_.load_register(inner);
                b_.emit(B::SuspendGenerator, {static_cast<int64_t>(SuspendKind::YieldRaw)});
            }
            b_.emit(B::ResumeGenerator, {resumed});
            b_.store_register(received);
            b_.load_register(resumed);
            b_.store_register(mode);
            if (async_) {
                // A return request awaits its value first.
                Label next;
                smi(static_cast<int>(ResumeMode::Return));
                b_.emit(B::TestEqualStrict, {mode});
                b_.jump(B::JumpIfFalse, next);
                b_.load_register(received);
                await();
                b_.store_register(received);
                b_.bind(next);
            }
        }
        b_.jump(B::Jump, loop);
        b_.bind(returning);
        b_.load_register(received);
        if (async_) await();
        command(Command::Return, nullptr);
        b_.bind(no_throw_method);
        // inner holds the return method, or undefined.
        if (async_) {
            Label closed;
            b_.load_register(inner);
            b_.jump(B::JumpIfUndefined, closed);
            b_.emit(B::CallProperty, {inner, it, 1});
            await();
            b_.emit(B::ThrowIfNotObject, {1});
            b_.bind(closed);
        }
        runtime(Runtime::ThrowIteratorNoThrow, 0, 0);
        b_.bind(done);
        b_.load_register(received);
        b_.bind(end);
    }

    // ---- The top level and function bodies ----

    void top_level() {
        const Program& p = *info_.program;
        if (!module_) {
            result_ = temp();
            b_.emit(B::LdaUndefined);
            b_.store_register(result_);
        }
        for (const auto& s : p.body) statement(s.get());
        if (module_) b_.emit(B::LdaUndefined);
        else b_.load_register(result_);
        b_.emit(B::Return);
    }

    // FunctionDeclarationInstantiation (10.2.11), then the body.
    void function_body() {
        const FunctionNode* f = fn_;
        ScopeInfo* fs = closure_;
        if (fs->needs_context()) b_.emit(B::CreateFunctionContext, {fs->context_slots});
        for (const auto& owned : fs->variables) {
            const Variable* v = owned.get();
            if (v->location != Variable::Location::Context) continue;
            switch (v->kind) {
            case Variable::Kind::This: b_.load_register(kThisRegister); break;
            case Variable::Kind::NewTarget: b_.load_register(kNewTargetRegister); break;
            case Variable::Kind::Closure:
            case Variable::Kind::FunctionName: b_.load_register(kClosureRegister); break;
            case Variable::Kind::Parameter:
                if (!f->simple_params) continue;
                b_.load_register(kFirstParameterRegister + static_cast<uint32_t>(
                                     std::find(f->param_names.begin(), f->param_names.end(), v->name) - f->param_names.begin()));
                break;
            default:
                if (!v->lexical()) continue;
                b_.emit(B::LdaTheHole);
                break;
            }
            store_slot(v);
        }
        set_holes(fs);
        if (fs->find(u"arguments") && fs->find(u"arguments")->kind == Variable::Kind::Arguments) {
            b_.emit(B::CreateUnmappedArguments);
            store_variable(u"arguments", Store::Init);
        }
        if (!f->simple_params) {
            for (size_t i = 0; i < f->params.size(); i++) {
                const Node* p = f->params[i].get();
                uint32_t arg = kFirstParameterRegister + static_cast<uint32_t>(i);
                if (p->kind == Node::Kind::RestElement) {
                    b_.emit(B::CreateRestParameter);
                    b_.store_register(arg);
                    p = static_cast<const RestElement*>(p)->target.get();
                }
                destructure(p, arg, Store::Init);
            }
        }
        // A non-simple function's body has its own scope, its vars
        // starting with the values of parameters of the same name.
        ScopeEntry body_entry;
        auto body_scope = info_.scopes->body_scopes.find(f);
        if (body_scope != info_.scopes->body_scopes.end()) {
            ScopeInfo* bs = body_scope->second;
            enter(bs, body_entry);
            for (const auto& name : f->var_names) {
                Variable* v = bs->find(name);
                if (!v || v->kind != Variable::Kind::Var) continue;
                if (Variable* param = fs->find(name)) {
                    load_raw(param);
                } else if (v->location == Variable::Location::Context) {
                    b_.emit(B::LdaUndefined);
                } else {
                    continue;
                }
                store_variable(name, Store::Init);
            }
        }
        hoist_functions(f->hoisted_functions);
        if (generator_) suspend_initial();
        if (f->expression_body) {
            bool field = f->is_method && !f->is_arrow;
            if (field) {
                visit_named(f->expression_body.get(), nullptr, 0, true);
            } else {
                visit(f->expression_body.get());
            }
            command(Command::Return, nullptr);
        } else {
            for (const auto& s : f->body) statement(s.get());
            b_.emit(B::LdaUndefined);
            command(Command::Return, nullptr);
        }
    }

    // A generator stops after its declarations, until its first next().
    void suspend_initial() {
        RegisterScope rs(*this);
        uint32_t mode = temp();
        b_.emit(B::SuspendGenerator, {static_cast<int64_t>(SuspendKind::Initial)});
        b_.emit(B::ResumeGenerator, {mode});
    }

    // ---- Statements ----

    void reset_result() {
        if (result_ == 0) return;
        b_.emit(B::LdaUndefined);
        b_.store_register(result_);
    }

    void statement(const Node* n, std::vector<std::u16string> labels = {}) {
        if (!n) return;
        position(n);
        switch (n->kind) {
        case Node::Kind::ExpressionStatement: {
            RegisterScope rs(*this);
            visit(static_cast<const ExpressionStatement*>(n)->expression.get());
            if (result_) b_.store_register(result_);
            return;
        }
        case Node::Kind::VariableDeclaration: variable_declaration(static_cast<const VariableDeclaration*>(n)); return;
        case Node::Kind::FunctionDeclaration:
        case Node::Kind::Empty:
        case Node::Kind::Debugger:
        case Node::Kind::Import: return;
        case Node::Kind::ClassDeclaration: {
            RegisterScope rs(*this);
            auto* c = static_cast<const ClassDeclaration*>(n)->klass.get();
            klass(c, c->name);
            store_variable(c->name, Store::Init);
            return;
        }
        case Node::Kind::Export: {
            auto* e = static_cast<const ExportDeclaration*>(n);
            if (e->declaration) return statement(e->declaration.get());
            if (!e->default_expression) return;
            RegisterScope rs(*this);
            const Node* d = e->default_expression.get();
            if (d->kind == Node::Kind::FunctionDeclaration) return;
            if (d->kind == Node::Kind::ClassDeclaration) {
                auto* c = static_cast<const ClassDeclaration*>(d)->klass.get();
                klass(c, u"default");
                store_variable(c->name, Store::Init);
                return;
            }
            std::u16string name = u"default";
            visit_named(d, &name, 0, false);
            store_variable(u"*default*", Store::Init);
            return;
        }
        case Node::Kind::Block: {
            auto* b = static_cast<const Block*>(n);
            if (!labels.empty()) return labelled_block(n, labels);
            RegisterScope rs(*this);
            ScopeEntry e;
            enter(info_.scopes->scope_of(b), e);
            hoist_functions(b->scope.functions);
            for (const auto& s : b->body) statement(s.get());
            leave(e);
            return;
        }
        case Node::Kind::If: {
            if (!labels.empty()) return labelled_block(n, labels);
            auto* i = static_cast<const If*>(n);
            reset_result();
            Label otherwise, end;
            {
                RegisterScope rs(*this);
                condition(i->test.get(), otherwise);
            }
            statement(i->consequent.get());
            if (i->alternate) {
                b_.jump(B::Jump, end);
                b_.bind(otherwise);
                statement(i->alternate.get());
                b_.bind(end);
            } else {
                b_.bind(otherwise);
            }
            return;
        }
        case Node::Kind::Labelled: {
            auto* l = static_cast<const Labelled*>(n);
            labels.push_back(l->label);
            return statement(l->body.get(), labels);
        }
        case Node::Kind::For: return for_statement(static_cast<const For*>(n), labels);
        case Node::Kind::ForIn: return for_in(static_cast<const ForInOf*>(n), labels);
        case Node::Kind::ForOf: return for_of(static_cast<const ForInOf*>(n), labels);
        case Node::Kind::While: {
            auto* w = static_cast<const While*>(n);
            reset_result();
            Label header, brk;
            Control loop = breakable(labels, true, &brk, &header);
            b_.bind(header);
            {
                RegisterScope rs(*this);
                condition(w->test.get(), brk);
            }
            controls_.push_back(&loop);
            statement(w->body.get());
            controls_.pop_back();
            b_.jump(B::Jump, header);
            b_.bind(brk);
            return;
        }
        case Node::Kind::DoWhile: {
            auto* d = static_cast<const DoWhile*>(n);
            reset_result();
            Label header, cont, brk;
            Control loop = breakable(labels, true, &brk, &cont);
            b_.bind(header);
            controls_.push_back(&loop);
            statement(d->body.get());
            controls_.pop_back();
            b_.bind(cont);
            {
                RegisterScope rs(*this);
                condition(d->test.get(), brk);
            }
            b_.jump(B::Jump, header);
            b_.bind(brk);
            return;
        }
        case Node::Kind::Return: {
            auto* r = static_cast<const Return*>(n);
            if (r->argument) visit(r->argument.get());
            else b_.emit(B::LdaUndefined);
            // An async generator's return awaits its value.
            if (r->argument && async_ && generator_) await();
            command(Command::Return, nullptr);
            return;
        }
        case Node::Kind::Break: command(Command::Break, find_target(static_cast<const Jump*>(n), false)); return;
        case Node::Kind::Continue: command(Command::Continue, find_target(static_cast<const Jump*>(n), true)); return;
        case Node::Kind::Throw:
            visit(static_cast<const Throw*>(n)->argument.get());
            position(n);
            b_.emit(B::Throw);
            return;
        case Node::Kind::Try: {
            if (!labels.empty()) return labelled_block(n, labels);
            reset_result();
            auto* t = static_cast<const Try*>(n);
            if (t->finalizer) {
                try_finally([&] { try_catch(t); }, [&](uint32_t) { statement(t->finalizer.get()); });
            } else {
                try_catch(t);
            }
            return;
        }
        case Node::Kind::Switch: return switch_statement(static_cast<const Switch*>(n), labels);
        default: {
            RegisterScope rs(*this);
            visit(n);
            if (result_) b_.store_register(result_);
            return;
        }
        }
    }

    Control breakable(const std::vector<std::u16string>& labels, bool is_loop, Label* brk, Label* cont) {
        Control c(Control::Kind::Breakable);
        c.labels = labels;
        c.is_loop = is_loop;
        c.break_target = brk;
        c.continue_target = cont;
        return c;
    }

    // A labelled statement that isn't a loop: break leaves it.
    void labelled_block(const Node* n, const std::vector<std::u16string>& labels) {
        Label brk;
        Control c = breakable(labels, false, &brk, nullptr);
        controls_.push_back(&c);
        statement(n);
        controls_.pop_back();
        b_.bind(brk);
    }

    void try_catch(const Try* t) {
        if (!t->handler) {
            statement(t->block.get());
            return;
        }
        RegisterScope rs(*this);
        uint32_t context = temp();
        mov(kContextRegister, context);
        size_t start = b_.boundary();
        statement(t->block.get());
        size_t end = b_.boundary();
        Label done;
        b_.jump(B::Jump, done);
        b_.add_handler(start, end, b_.boundary(), context);
        uint32_t exception = temp();
        b_.store_register(exception);
        ScopeEntry e;
        enter(info_.scopes->scope_of(t), e);
        if (t->param) destructure(t->param.get(), exception, Store::Init);
        statement(t->handler.get());
        leave(e);
        b_.bind(done);
    }

    void variable_declaration(const VariableDeclaration* d) {
        for (const auto& decl : d->declarators) {
            RegisterScope rs(*this);
            const Node* target = decl.target.get();
            bool var = d->type == VariableDeclaration::Type::Var;
            if (var && !decl.init) continue;
            if (target->kind == Node::Kind::Identifier) {
                const auto& name = static_cast<const Identifier*>(target)->name;
                if (decl.init) visit_named(decl.init.get(), &name, 0, false);
                else b_.emit(B::LdaUndefined);
                store_variable(name, var ? Store::Assign : Store::Init);
                continue;
            }
            visit(decl.init.get());
            uint32_t value = temp();
            b_.store_register(value);
            destructure(target, value, var ? Store::Assign : Store::Init);
        }
    }

    // for (init; test; update), with a fresh context per iteration if
    // its let bindings are captured (CreatePerIterationEnvironment).
    void for_statement(const For* f, const std::vector<std::u16string>& labels) {
        RegisterScope rs(*this);
        reset_result();
        ScopeInfo* ls = info_.scopes->scope_of(f);
        ScopeEntry e;
        enter(ls, e);
        if (f->init) {
            if (f->init->kind == Node::Kind::VariableDeclaration) variable_declaration(static_cast<const VariableDeclaration*>(f->init.get()));
            else {
                RegisterScope inner(*this);
                visit(f->init.get());
            }
        }
        bool per_iteration = ls && ls->needs_context() && f->init &&
                             static_cast<const VariableDeclaration*>(f->init.get())->type == VariableDeclaration::Type::Let;
        if (per_iteration) copy_iteration_context(ls, e.control.saved_context);
        Label header, cont, brk;
        Control loop = breakable(labels, true, &brk, &cont);
        b_.bind(header);
        if (f->test) {
            RegisterScope inner(*this);
            condition(f->test.get(), brk);
        }
        controls_.push_back(&loop);
        statement(f->body.get());
        controls_.pop_back();
        b_.bind(cont);
        if (per_iteration) copy_iteration_context(ls, e.control.saved_context);
        if (f->update) {
            RegisterScope inner(*this);
            visit(f->update.get());
        }
        b_.jump(B::Jump, header);
        b_.bind(brk);
        leave(e);
    }

    // A new context for the next iteration, with this one's values.
    void copy_iteration_context(ScopeInfo* s, uint32_t saved_context) {
        RegisterScope rs(*this);
        std::vector<std::pair<const Variable*, uint32_t>> values;
        for (const auto& v : s->variables) {
            if (v->location != Variable::Location::Context) continue;
            uint32_t r = temp();
            load_slot(v.get());
            b_.store_register(r);
            values.push_back({v.get(), r});
        }
        b_.emit(B::PopContext, {saved_context});
        b_.emit(B::CreateBlockContext, {s->context_slots});
        b_.emit(B::PushContext, {saved_context});
        for (auto [v, r] : values) {
            b_.load_register(r);
            store_slot(v);
        }
    }

    // The left side of a for-in or for-of, for one iteration's value.
    void bind_iteration(const ForInOf* f, uint32_t value) {
        const Node* left = f->left.get();
        if (left->kind == Node::Kind::VariableDeclaration) {
            auto* d = static_cast<const VariableDeclaration*>(left);
            destructure(d->declarators[0].target.get(), value,
                        d->type == VariableDeclaration::Type::Var ? Store::Assign : Store::Init);
        } else {
            destructure(left, value, Store::Assign);
        }
    }

    // A for-in or for-of's iteration scope: entered fresh each time.
    struct IterationScope {
        ScopeInfo* scope;
        bool lexical;
    };
    IterationScope iteration_scope(const ForInOf* f) {
        ScopeInfo* s = info_.scopes->scope_of(f);
        return {s, s != nullptr};
    }

    void for_in(const ForInOf* f, const std::vector<std::u16string>& labels) {
        RegisterScope rs(*this);
        reset_result();
        IterationScope is = iteration_scope(f);
        uint32_t iterator = temp(), value = temp();
        {
            // The right side sees the left's names uninitialised.
            ScopeEntry tdz;
            enter(is.scope, tdz);
            visit(f->right.get());
            leave(tdz);
        }
        b_.emit(B::ForInEnumerate, {iterator});
        Label header, brk;
        Control loop = breakable(labels, true, &brk, &header);
        b_.bind(header);
        b_.emit(B::ForInNext, {iterator});
        b_.jump(B::JumpIfUndefined, brk);
        b_.store_register(value);
        Label cont;
        loop.continue_target = &cont;
        controls_.push_back(&loop);
        ScopeEntry e;
        enter(is.scope, e);
        bind_iteration(f, value);
        statement(f->body.get());
        leave(e);
        b_.bind(cont);
        controls_.pop_back();
        b_.jump(B::Jump, header);
        b_.bind(brk);
    }

    // for-of and for-await-of (14.7.5.6): the iterator is closed by a
    // finally block if the loop's left early.
    void for_of(const ForInOf* f, const std::vector<std::u16string>& labels) {
        RegisterScope rs(*this);
        reset_result();
        IterationScope is = iteration_scope(f);
        bool is_await = f->is_await;
        uint32_t it = temps(2), done = temp(), value = temp();
        {
            ScopeEntry tdz;
            enter(is.scope, tdz);
            visit(f->right.get());
            leave(tdz);
        }
        b_.emit(B::GetIterator, {it, is_await ? 1 : 0});
        b_.emit(B::LdaFalse);
        b_.store_register(done);
        try_finally(
            [&] {
                Label header, brk, cont;
                Control loop = breakable(labels, true, &brk, &cont);
                b_.bind(header);
                if (is_await) {
                    b_.emit(B::LdaTrue);
                    b_.store_register(done);
                    b_.emit(B::CallProperty, {it + 1, it, 1});
                    await();
                    b_.emit(B::ThrowIfNotObject, {0});
                    b_.store_register(value);
                    b_.emit(B::GetNamedProperty, {value, b_.add_string(u"done")});
                    b_.jump(B::JumpIfToBooleanTrue, brk);
                    b_.emit(B::GetNamedProperty, {value, b_.add_string(u"value")});
                    b_.store_register(value);
                    b_.emit(B::LdaFalse);
                    b_.store_register(done);
                } else {
                    b_.emit(B::IteratorStepValue, {it, done});
                    b_.store_register(value);
                    b_.load_register(done);
                    b_.jump(B::JumpIfTrue, brk);
                }
                controls_.push_back(&loop);
                ScopeEntry e;
                enter(is.scope, e);
                bind_iteration(f, value);
                statement(f->body.get());
                leave(e);
                b_.bind(cont);
                controls_.pop_back();
                b_.jump(B::Jump, header);
                b_.bind(brk);
                // Done, or left by break: the finally block decides.
            },
            [&](uint32_t token) { close_iterator(it, done, token, is_await); });
    }

    // IteratorClose or AsyncIteratorClose, unless the iterator's done;
    // quietly when an exception is leaving (token 0).
    void close_iterator(uint32_t it, uint32_t done, uint32_t token, bool is_await) {
        RegisterScope rs(*this);
        Label skip;
        b_.load_register(done);
        b_.jump(B::JumpIfTrue, skip);
        if (!is_await) {
            uint32_t args = temps(2);
            mov(it, args);
            b_.emit(B::LdaZero);
            b_.emit(B::TestEqualStrict, {token});
            b_.store_register(args + 1);
            runtime(Runtime::IteratorClose, args, 2);
            b_.bind(skip);
            return;
        }
        // Async: the return method's result is awaited; an error from it
        // is dropped if an exception's already leaving.
        uint32_t args = temps(2), method = temp(), saved_context = temp();
        mov(it, args);
        constant_string(u"return");
        b_.store_register(args + 1);
        runtime(Runtime::GetMethod, args, 2);
        b_.jump(B::JumpIfUndefined, skip);
        b_.store_register(method);
        Label throwing, after;
        smi(0);
        b_.emit(B::TestEqualStrict, {token});
        b_.jump(B::JumpIfTrue, throwing);
        b_.emit(B::CallProperty, {method, it, 1});
        await();
        b_.emit(B::ThrowIfNotObject, {1});
        b_.jump(B::Jump, skip);
        b_.bind(throwing);
        mov(kContextRegister, saved_context);
        size_t start = b_.boundary();
        b_.emit(B::CallProperty, {method, it, 1});
        await();
        size_t end = b_.boundary();
        b_.jump(B::Jump, skip);
        b_.add_handler(start, end, b_.boundary(), saved_context);
        b_.bind(after);
        b_.bind(skip);
    }

    void switch_statement(const Switch* s, const std::vector<std::u16string>& labels) {
        RegisterScope rs(*this);
        reset_result();
        uint32_t discriminant = temp();
        visit(s->discriminant.get());
        b_.store_register(discriminant);
        ScopeEntry e;
        enter(info_.scopes->scope_of(s), e);
        hoist_functions(s->scope.functions);
        Label brk;
        Control c = breakable(labels, false, &brk, nullptr);
        c.is_switch = true;
        std::vector<Label> cases(s->cases.size());
        int default_case = -1;
        for (size_t i = 0; i < s->cases.size(); i++) {
            if (!s->cases[i].test) {
                default_case = static_cast<int>(i);
                continue;
            }
            RegisterScope inner(*this);
            visit(s->cases[i].test.get());
            b_.emit(B::TestEqualStrict, {discriminant});
            b_.jump(B::JumpIfTrue, cases[i]);
        }
        if (default_case >= 0) b_.jump(B::Jump, cases[default_case]);
        else b_.jump(B::Jump, brk);
        controls_.push_back(&c);
        for (size_t i = 0; i < s->cases.size(); i++) {
            b_.bind(cases[i]);
            for (const auto& st : s->cases[i].body) statement(st.get());
        }
        controls_.pop_back();
        b_.bind(brk);
        leave(e);
    }

    // ---- Patterns ----

    // Puts the value in a register where a pattern says: initialising
    // bindings, or assigning.
    void destructure(const Node* target, uint32_t value, Store mode) {
        RegisterScope rs(*this);
        switch (target->kind) {
        case Node::Kind::Identifier:
            b_.load_register(value);
            store_variable(static_cast<const Identifier*>(target)->name, mode);
            return;
        case Node::Kind::AssignmentPattern: {
            auto* a = static_cast<const AssignmentPattern*>(target);
            Label have;
            uint32_t v = temp();
            b_.load_register(value);
            b_.store_register(v);
            b_.jump(B::JumpIfNotUndefined, have);
            std::u16string name;
            bool named = a->target->kind == Node::Kind::Identifier;
            if (named) name = static_cast<const Identifier*>(a->target.get())->name;
            visit_named(a->default_value.get(), named ? &name : nullptr, 0, false);
            b_.store_register(v);
            b_.bind(have);
            destructure(a->target.get(), v, mode);
            return;
        }
        case Node::Kind::ObjectPattern: return object_pattern(static_cast<const ObjectPattern*>(target), value, mode);
        case Node::Kind::ArrayPattern: return array_pattern(static_cast<const ArrayPattern*>(target), value, mode);
        default: {
            // A member expression: its reference, then the value.
            auto* m = static_cast<const Member*>(target);
            MemberReference ref = member_reference(m);
            b_.load_register(value);
            store_member(ref);
            return;
        }
        }
    }

    // A leaf whose reference comes before the value it gets, as a member
    // target's does.
    void destructure_leaf(const Node* target, const std::function<void()>& get, Store mode) {
        RegisterScope rs(*this);
        const Node* inner = target;
        const AssignmentPattern* with_default = nullptr;
        if (inner->kind == Node::Kind::AssignmentPattern) {
            with_default = static_cast<const AssignmentPattern*>(inner);
            inner = with_default->target.get();
        }
        if (inner->kind == Node::Kind::Member && mode == Store::Assign) {
            MemberReference ref = member_reference(static_cast<const Member*>(inner));
            get();
            if (with_default) {
                Label have;
                uint32_t v = temp();
                b_.store_register(v);
                b_.jump(B::JumpIfNotUndefined, have);
                visit(with_default->default_value.get());
                b_.store_register(v);
                b_.bind(have);
                b_.load_register(v);
            }
            store_member(ref);
            return;
        }
        get();
        uint32_t v = temp();
        b_.store_register(v);
        destructure(target, v, mode);
    }

    void object_pattern(const ObjectPattern* p, uint32_t value, Store mode) {
        RegisterScope rs(*this);
        Label ok;
        b_.load_register(value);
        b_.jump(B::JumpIfNotUndefinedOrNull, ok);
        runtime(Runtime::ThrowPatternNullish, value, 1);
        b_.bind(ok);
        // With a rest: the target, the source, then each key, contiguous.
        uint32_t n = static_cast<uint32_t>(p->properties.size());
        uint32_t block = p->rest ? temps(n + 2) : 0;
        if (p->rest) mov(value, block + 1);
        for (uint32_t i = 0; i < n; i++) {
            const PatternProperty& prop = p->properties[i];
            uint32_t key = p->rest ? block + 2 + i : temp();
            property_key(prop.key, key);
            destructure_leaf(prop.value.get(), [&] {
                b_.load_register(key);
                b_.emit(B::GetKeyedProperty, {value});
            }, mode);
        }
        if (p->rest) {
            b_.emit(B::CreateObjectLiteral);
            b_.store_register(block);
            runtime(Runtime::CopyDataProperties, block, n + 2);
            destructure_leaf(p->rest.get(), [&] { b_.load_register(block); }, mode);
        }
    }

    // An array pattern (8.6.2): the iterator closed afterwards unless
    // it's done, quietly if an exception's leaving.
    void array_pattern(const ArrayPattern* p, uint32_t value, Store mode) {
        RegisterScope rs(*this);
        uint32_t it = temps(2), done = temp(), context = temp();
        b_.load_register(value);
        b_.emit(B::GetIterator, {it, 0});
        b_.emit(B::LdaFalse);
        b_.store_register(done);
        mov(kContextRegister, context);
        size_t start = b_.boundary();
        for (const auto& element : p->elements) {
            if (!element) {
                b_.emit(B::IteratorStepValue, {it, done});
                continue;
            }
            destructure_leaf(element.get(), [&] { b_.emit(B::IteratorStepValue, {it, done}); }, mode);
        }
        if (p->rest) {
            uint32_t array = temp(), v = temp();
            b_.emit(B::CreateArrayLiteral);
            b_.store_register(array);
            Label loop, end;
            b_.bind(loop);
            b_.emit(B::IteratorStepValue, {it, done});
            b_.store_register(v);
            b_.load_register(done);
            b_.jump(B::JumpIfTrue, end);
            b_.load_register(v);
            b_.emit(B::StaInArrayLiteral, {array});
            b_.jump(B::Jump, loop);
            b_.bind(end);
            destructure_leaf(p->rest.get(), [&] { b_.load_register(array); }, mode);
        }
        size_t end = b_.boundary();
        uint32_t args = temps(2);
        Label finished, closed;
        b_.load_register(done);
        b_.jump(B::JumpIfTrue, finished);
        mov(it, args);
        b_.emit(B::LdaFalse);
        b_.store_register(args + 1);
        runtime(Runtime::IteratorClose, args, 2);
        b_.jump(B::Jump, finished);
        b_.add_handler(start, end, b_.boundary(), context);
        uint32_t exception = temp();
        b_.store_register(exception);
        b_.load_register(done);
        b_.jump(B::JumpIfTrue, closed);
        mov(it, args);
        b_.emit(B::LdaTrue);
        b_.store_register(args + 1);
        runtime(Runtime::IteratorClose, args, 2);
        b_.bind(closed);
        b_.load_register(exception);
        b_.emit(B::ReThrow);
        b_.bind(finished);
    }

    // A property name's key, in a register: computed ones converted
    // once (ToPropertyKey), before what follows them.
    void property_key(const PropertyName& p, uint32_t into) {
        if (p.is_private) {
            load_variable(p.name);
        } else if (p.computed) {
            visit(p.computed.get());
            b_.emit(B::ToName);
        } else {
            constant_string(p.name);
        }
        b_.store_register(into);
    }

    // ---- Members ----

    struct MemberReference {
        enum class Kind { Named, Keyed, Super, Private } kind;
        uint32_t object = 0, key = 0, home = 0;
        std::u16string name;
    };

    MemberReference member_reference(const Member* m) {
        MemberReference r;
        if (m->object->kind == Node::Kind::Super) {
            r.kind = MemberReference::Kind::Super;
            r.home = temp();
            r.object = temp();
            r.key = temp();
            load_variable(u".function");
            b_.store_register(r.home);
            load_variable(u".this");
            b_.store_register(r.object);
            property_key(m->property, r.key);
            return r;
        }
        r.object = temp();
        visit(m->object.get());
        if (m->optional && chain_) b_.jump(B::JumpIfUndefinedOrNull, *chain_);
        b_.store_register(r.object);
        if (m->property.is_private) {
            r.kind = MemberReference::Kind::Private;
            r.key = temp();
            load_variable(m->property.name);
            b_.store_register(r.key);
        } else if (m->property.computed) {
            r.kind = MemberReference::Kind::Keyed;
            r.key = temp();
            visit(m->property.computed.get());
            b_.emit(B::ToName);
            b_.store_register(r.key);
        } else {
            r.kind = MemberReference::Kind::Named;
            r.name = m->property.name;
        }
        return r;
    }

    void load_member(const MemberReference& r) {
        switch (r.kind) {
        case MemberReference::Kind::Named: b_.emit(B::GetNamedProperty, {r.object, b_.add_string(r.name)}); break;
        case MemberReference::Kind::Keyed:
            b_.load_register(r.key);
            b_.emit(B::GetKeyedProperty, {r.object});
            break;
        case MemberReference::Kind::Super:
            b_.load_register(r.key);
            b_.emit(B::GetSuperProperty, {r.home, r.object});
            break;
        case MemberReference::Kind::Private:
            b_.load_register(r.key);
            b_.emit(B::GetPrivateField, {r.object});
            break;
        }
    }

    // Stores the accumulator, which it keeps.
    void store_member(const MemberReference& r) {
        switch (r.kind) {
        case MemberReference::Kind::Named: b_.emit(B::SetNamedProperty, {r.object, b_.add_string(r.name)}); break;
        case MemberReference::Kind::Keyed: b_.emit(B::SetKeyedProperty, {r.object, r.key}); break;
        case MemberReference::Kind::Super: b_.emit(B::SetSuperProperty, {r.home, r.object, r.key}); break;
        case MemberReference::Kind::Private: b_.emit(B::SetPrivateField, {r.object, r.key}); break;
        }
    }

    // ---- Expressions ----

    // Jumps to if_false unless the expression's true.
    void condition(const Node* n, Label& if_false) {
        if (n->kind == Node::Kind::Unary && static_cast<const Unary*>(n)->op == u"!") {
            visit(static_cast<const Unary*>(n)->argument.get());
            b_.jump(B::JumpIfToBooleanTrue, if_false);
            return;
        }
        visit(n);
        if (n->kind == Node::Kind::Binary) {
            const auto& op = static_cast<const Binary*>(n)->op;
            if (op == u"<" || op == u">" || op == u"<=" || op == u">=" || op == u"==" || op == u"===" || op == u"!=" ||
                op == u"!==" || op == u"in" || op == u"instanceof") {
                b_.jump(B::JumpIfFalse, if_false);
                return;
            }
        }
        b_.jump(B::JumpIfToBooleanFalse, if_false);
    }

    // NamedEvaluation (8.4.5): an anonymous function or class takes the
    // name it's assigned to, static or, from a register, computed. A
    // field initialiser's takes its field's.
    void visit_named(const Node* n, const std::u16string* name, uint32_t key_register, bool field) {
        if (!is_anonymous_definition(n)) return visit(n);
        if (n->kind == Node::Kind::Class) {
            klass(static_cast<const ClassNode*>(n), name ? *name : u"");
        } else {
            auto* f = static_cast<const FunctionNode*>(n);
            if (name) info_.shared_for(f)->name = *name;
            b_.emit(B::CreateClosure, {function_constant(f)});
        }
        if (key_register || field) {
            RegisterScope rs(*this);
            uint32_t args = temps(2);
            b_.store_register(args);
            mov(field ? kClosureRegister : key_register, args + 1);
            runtime(field ? Runtime::SetFieldInitialiserName : Runtime::SetFunctionName, args, 2);
            b_.load_register(args);
        }
    }

    void visit(const Node* n) {
        switch (n->kind) {
        case Node::Kind::Number: {
            if (auto i = small_integer(n)) return smi(*i);
            b_.emit(B::LdaConstant, {b_.add_value(Value(static_cast<const NumberLiteral*>(n)->value))});
            return;
        }
        case Node::Kind::String: return constant_string(static_cast<const StringLiteral*>(n)->value);
        case Node::Kind::Boolean: b_.emit(static_cast<const BooleanLiteral*>(n)->value ? B::LdaTrue : B::LdaFalse); return;
        case Node::Kind::Null: b_.emit(B::LdaNull); return;
        case Node::Kind::Identifier: return load_variable(static_cast<const Identifier*>(n)->name);
        case Node::Kind::This: return load_variable(u".this");
        case Node::Kind::NewTarget: return load_variable(u".new_target");
        case Node::Kind::Template: return template_literal(static_cast<const TemplateLiteral*>(n));
        case Node::Kind::TaggedTemplate: return tagged_template(static_cast<const TaggedTemplate*>(n));
        case Node::Kind::RegExp: {
            auto* r = static_cast<const RegExpLiteral*>(n);
            b_.emit(B::CreateRegExpLiteral, {b_.add_string(r->pattern), b_.add_string(r->flags)});
            return;
        }
        case Node::Kind::Array: return array_literal(static_cast<const ArrayLiteral*>(n));
        case Node::Kind::Object: return object_literal(static_cast<const ObjectLiteral*>(n));
        case Node::Kind::Function:
            b_.emit(B::CreateClosure, {function_constant(static_cast<const FunctionNode*>(n))});
            return;
        case Node::Kind::Class: {
            auto* c = static_cast<const ClassNode*>(n);
            return klass(c, c->name);
        }
        case Node::Kind::Unary: return unary(static_cast<const Unary*>(n));
        case Node::Kind::Update: return update(static_cast<const Update*>(n));
        case Node::Kind::Binary: return binary(static_cast<const Binary*>(n));
        case Node::Kind::Logical: {
            auto* l = static_cast<const Logical*>(n);
            Label end;
            visit(l->left.get());
            if (l->op == u"&&") b_.jump(B::JumpIfToBooleanFalse, end);
            else if (l->op == u"||") b_.jump(B::JumpIfToBooleanTrue, end);
            else b_.jump(B::JumpIfNotUndefinedOrNull, end);
            visit(l->right.get());
            b_.bind(end);
            return;
        }
        case Node::Kind::Assign: return assign(static_cast<const Assign*>(n));
        case Node::Kind::Conditional: {
            auto* c = static_cast<const Conditional*>(n);
            Label otherwise, end;
            {
                RegisterScope rs(*this);
                condition(c->test.get(), otherwise);
            }
            visit(c->consequent.get());
            b_.jump(B::Jump, end);
            b_.bind(otherwise);
            visit(c->alternate.get());
            b_.bind(end);
            return;
        }
        case Node::Kind::Call: return call(static_cast<const Call*>(n));
        case Node::Kind::New: return construct(static_cast<const New*>(n));
        case Node::Kind::Member: {
            RegisterScope rs(*this);
            MemberReference r = member_reference(static_cast<const Member*>(n));
            position(n);
            load_member(r);
            return;
        }
        case Node::Kind::OptionalChain: {
            Label shortcut, end;
            Label* saved = chain_;
            chain_ = &shortcut;
            visit(static_cast<const OptionalChain*>(n)->expression.get());
            chain_ = saved;
            b_.jump(B::Jump, end);
            b_.bind(shortcut);
            b_.emit(B::LdaUndefined);
            b_.bind(end);
            return;
        }
        case Node::Kind::Sequence:
            for (const auto& e : static_cast<const Sequence*>(n)->expressions) visit(e.get());
            return;
        case Node::Kind::Yield: return yield(static_cast<const Yield*>(n));
        case Node::Kind::Await:
            visit(static_cast<const Await*>(n)->argument.get());
            await();
            return;
        case Node::Kind::ImportMeta: runtime(Runtime::GetImportMeta, 0, 0); return;
        case Node::Kind::ImportCall: {
            RegisterScope rs(*this);
            uint32_t specifier = temp();
            visit(static_cast<const ImportCall*>(n)->specifier.get());
            b_.store_register(specifier);
            runtime(Runtime::DynamicImport, specifier, 1);
            return;
        }
        case Node::Kind::PrivateIn: {
            RegisterScope rs(*this);
            auto* p = static_cast<const PrivateIn*>(n);
            uint32_t object = temp();
            visit(p->object.get());
            b_.store_register(object);
            load_variable(p->name);
            b_.emit(B::TestPrivateIn, {object});
            return;
        }
        case Node::Kind::Super: throw_syntax_error("'super' keyword unexpected here");
        case Node::Kind::Spread: throw_syntax_error("Unexpected spread");
        default: throw_syntax_error("Unexpected expression");
        }
    }

    void template_literal(const TemplateLiteral* t) {
        if (t->expressions.empty()) return constant_string(t->cooked[0]);
        RegisterScope rs(*this);
        uint32_t text = temp();
        constant_string(t->cooked[0]);
        b_.store_register(text);
        for (size_t i = 0; i < t->expressions.size(); i++) {
            visit(t->expressions[i].get());
            b_.emit(B::ToString);
            b_.emit(B::Add, {text});
            b_.store_register(text);
            if (!t->cooked[i + 1].empty()) {
                constant_string(t->cooked[i + 1]);
                b_.emit(B::Add, {text});
                b_.store_register(text);
            }
        }
        b_.load_register(text);
    }

    void array_literal(const ArrayLiteral* a) {
        RegisterScope rs(*this);
        uint32_t array = temp();
        b_.emit(B::CreateArrayLiteral);
        b_.store_register(array);
        for (const auto& e : a->elements) {
            if (!e) {
                b_.emit(B::LdaTheHole);
                b_.emit(B::StaInArrayLiteral, {array});
            } else if (e->kind == Node::Kind::Spread) {
                visit(static_cast<const Spread*>(e.get())->argument.get());
                b_.emit(B::SpreadIntoArray, {array});
            } else {
                visit(e.get());
                b_.emit(B::StaInArrayLiteral, {array});
            }
        }
        b_.load_register(array);
    }

    void object_literal(const ObjectLiteral* o) {
        RegisterScope rs(*this);
        uint32_t object = temp();
        b_.emit(B::CreateObjectLiteral);
        b_.store_register(object);
        for (const auto& p : o->properties) {
            RegisterScope inner(*this);
            switch (p.type) {
            case ObjectProperty::Type::Spread: {
                uint32_t args = temps(2);
                mov(object, args);
                visit(p.value.get());
                b_.store_register(args + 1);
                runtime(Runtime::CopyDataProperties, args, 2);
                break;
            }
            case ObjectProperty::Type::Shorthand:
                if (p.value->kind == Node::Kind::Assign) throw_syntax_error("Invalid shorthand property initializer");
                visit(p.value.get());
                b_.emit(B::DefineNamedOwnProperty, {object, b_.add_string(p.key.name)});
                break;
            case ObjectProperty::Type::Value:
                if (!p.key.computed && p.key.name == u"__proto__") {
                    uint32_t args = temps(2);
                    mov(object, args);
                    visit(p.value.get());
                    b_.store_register(args + 1);
                    runtime(Runtime::SetPrototypeFromLiteral, args, 2);
                    break;
                }
                if (p.key.computed) {
                    uint32_t key = temp();
                    property_key(p.key, key);
                    visit_named(p.value.get(), nullptr, key, false);
                    b_.emit(B::DefineKeyedOwnProperty, {object, key});
                } else {
                    visit_named(p.value.get(), &p.key.name, 0, false);
                    b_.emit(B::DefineNamedOwnProperty, {object, b_.add_string(p.key.name)});
                }
                break;
            case ObjectProperty::Type::Method:
            case ObjectProperty::Type::Getter:
            case ObjectProperty::Type::Setter: {
                uint32_t args = temps(4);
                mov(object, args);
                smi(p.type == ObjectProperty::Type::Method ? 0 : p.type == ObjectProperty::Type::Getter ? 1 : 2);
                b_.store_register(args + 1);
                property_key(p.key, args + 2);
                b_.emit(B::CreateClosure, {function_constant(static_cast<const FunctionNode*>(p.value.get()))});
                b_.store_register(args + 3);
                runtime(Runtime::DefineMethod, args, 4);
                break;
            }
            }
        }
        b_.load_register(object);
    }

    // ---- Classes (15.7.14) ----

    void klass(const ClassNode* c, const std::u16string& name) {
        RegisterScope rs(*this);
        ScopeEntry e;
        ScopeInfo* cs = info_.scopes->scope_of(c);
        enter(cs, e);
        // Each private name's symbol, made now.
        for (const auto& v : cs->variables) {
            if (v->kind != Variable::Kind::PrivateName) continue;
            uint32_t description = temp();
            constant_string(v->name);
            b_.store_register(description);
            runtime(Runtime::CreatePrivateName, description, 1);
            store_variable(v->name, Store::Init);
        }
        // The constructor's shared info and the class, the superclass,
        // and the name.
        uint32_t args = temps(4), constructor = temp();
        if (c->constructor) {
            SharedFunctionInfo* shared = info_.shared_for(c->constructor.get());
            shared->name = name;
            smi(function_constant(c->constructor.get()));
        } else {
            smi(-1);
        }
        b_.store_register(args);
        smi(b_.add_constant({BytecodeArray::Constant::Kind::Node, Value(), nullptr, c, 0}));
        b_.store_register(args + 1);
        if (c->superclass) visit(c->superclass.get());
        else b_.emit(B::LdaTheHole);
        b_.store_register(args + 2);
        constant_string(name == u"*default*" ? u"default" : name);
        b_.store_register(args + 3);
        position(c);
        runtime(Runtime::DefineClass, args, 4);
        b_.store_register(constructor);
        for (const ClassElement& el : c->elements) {
            RegisterScope inner(*this);
            uint32_t a = temps(4);
            mov(constructor, a);
            int flags = el.is_static ? 1 : 0;
            if (el.key.is_private) flags |= 8;
            auto* fn = static_cast<const FunctionNode*>(el.value.get());
            if (el.type == ClassElement::Type::StaticBlock) {
                smi(flags | 16);
                b_.store_register(a + 1);
                b_.emit(B::LdaUndefined);
                b_.store_register(a + 2);
                b_.emit(B::CreateClosure, {function_constant(fn)});
                b_.store_register(a + 3);
                runtime(Runtime::AddClassField, a, 4);
                continue;
            }
            property_key(el.key, a + 2);
            if (el.type == ClassElement::Type::Field) {
                smi(flags);
                b_.store_register(a + 1);
                if (fn->expression_body) b_.emit(B::CreateClosure, {function_constant(fn)});
                else b_.emit(B::LdaUndefined);
                b_.store_register(a + 3);
                runtime(Runtime::AddClassField, a, 4);
                continue;
            }
            flags |= el.type == ClassElement::Type::Getter ? 2 : el.type == ClassElement::Type::Setter ? 4 : 0;
            smi(flags);
            b_.store_register(a + 1);
            b_.emit(B::CreateClosure, {function_constant(fn)});
            b_.store_register(a + 3);
            runtime(Runtime::DefineClassElement, a, 4);
        }
        if (!c->name.empty()) {
            b_.load_register(constructor);
            store_variable(c->name, Store::Init);
        }
        runtime(Runtime::FinishClass, constructor, 1);
        b_.load_register(constructor);
        leave(e);
    }

    // ---- Operators ----

    void unary(const Unary* u) {
        const auto& op = u->op;
        if (op == u"typeof") {
            if (u->argument->kind == Node::Kind::Identifier) load_variable(static_cast<const Identifier*>(u->argument.get())->name, true);
            else visit(u->argument.get());
            b_.emit(B::TypeOf);
            return;
        }
        if (op == u"delete") return delete_expression(u->argument.get());
        if (op == u"-" && u->argument->kind == Node::Kind::Number) {
            double v = -static_cast<const NumberLiteral*>(u->argument.get())->value;
            if (v == std::trunc(v) && v >= -1e9 && v <= 1e9 && !(v == 0 && std::signbit(v))) return smi(static_cast<int64_t>(v));
            b_.emit(B::LdaConstant, {b_.add_value(Value(v))});
            return;
        }
        visit(u->argument.get());
        if (op == u"!") b_.emit(B::ToBooleanLogicalNot);
        else if (op == u"void") b_.emit(B::LdaUndefined);
        else if (op == u"-") b_.emit(B::Negate);
        else if (op == u"+") b_.emit(B::ToNumber);
        else if (op == u"~") b_.emit(B::BitwiseNot);
    }

    void delete_expression(const Node* arg) {
        RegisterScope rs(*this);
        Label shortcut, end;
        Label* saved = chain_;
        if (arg->kind == Node::Kind::OptionalChain) {
            chain_ = &shortcut;
            arg = static_cast<const OptionalChain*>(arg)->expression.get();
        }
        if (arg->kind != Node::Kind::Member) {
            visit(arg);
            b_.emit(B::LdaTrue);
        } else {
            auto* m = static_cast<const Member*>(arg);
            if (m->object->kind == Node::Kind::Super) {
                runtime(Runtime::DeleteNonProperty, 0, 0);
            } else {
                uint32_t object = temp();
                visit(m->object.get());
                if (m->optional && chain_) b_.jump(B::JumpIfUndefinedOrNull, *chain_);
                b_.store_register(object);
                if (m->property.computed) visit(m->property.computed.get());
                else constant_string(m->property.name);
                b_.emit(B::DeletePropertyStrict, {object});
            }
        }
        chain_ = saved;
        b_.jump(B::Jump, end);
        b_.bind(shortcut);
        b_.emit(B::LdaTrue);
        b_.bind(end);
    }

    static Bytecode binary_bytecode(const std::u16string& op, bool smi_form) {
        static const std::pair<const char16_t*, std::pair<B, B>> ops[] = {
            {u"+", {B::Add, B::AddSmi}},         {u"-", {B::Sub, B::SubSmi}},
            {u"*", {B::Mul, B::MulSmi}},         {u"/", {B::Div, B::DivSmi}},
            {u"%", {B::Mod, B::ModSmi}},         {u"**", {B::Exp, B::Exp}},
            {u"|", {B::BitwiseOr, B::BitwiseOrSmi}}, {u"^", {B::BitwiseXor, B::BitwiseXorSmi}},
            {u"&", {B::BitwiseAnd, B::BitwiseAndSmi}}, {u"<<", {B::ShiftLeft, B::ShiftLeftSmi}},
            {u">>", {B::ShiftRight, B::ShiftRightSmi}}, {u">>>", {B::ShiftRightLogical, B::ShiftRightLogicalSmi}},
            {u"==", {B::TestEqual, B::TestEqual}}, {u"===", {B::TestEqualStrict, B::TestEqualStrict}},
            {u"<", {B::TestLessThan, B::TestLessThan}}, {u">", {B::TestGreaterThan, B::TestGreaterThan}},
            {u"<=", {B::TestLessThanOrEqual, B::TestLessThanOrEqual}},
            {u">=", {B::TestGreaterThanOrEqual, B::TestGreaterThanOrEqual}},
            {u"instanceof", {B::TestInstanceOf, B::TestInstanceOf}}, {u"in", {B::TestIn, B::TestIn}},
        };
        for (const auto& [name, codes] : ops)
            if (op == name) return smi_form ? codes.second : codes.first;
        throw_syntax_error("Unknown operator");
    }

    static bool has_smi_form(const std::u16string& op) {
        return op == u"+" || op == u"-" || op == u"*" || op == u"/" || op == u"%" || op == u"|" || op == u"^" ||
               op == u"&" || op == u"<<" || op == u">>" || op == u">>>";
    }

    void binary(const Binary* bn) {
        const auto& op = bn->op;
        RegisterScope rs(*this);
        auto right_smi = small_integer(bn->right.get());
        if (right_smi && has_smi_form(op)) {
            visit(bn->left.get());
            position(bn);
            b_.emit(binary_bytecode(op, true), {*right_smi});
            return;
        }
        uint32_t left = register_operand(bn->left.get(), bn->right.get());
        if (left == 0) {
            left = temp();
            visit(bn->left.get());
            b_.store_register(left);
        }
        visit(bn->right.get());
        position(bn);
        if (op == u"!=" || op == u"!==") {
            b_.emit(op == u"!=" ? B::TestEqual : B::TestEqualStrict, {left});
            b_.emit(B::LogicalNot);
            return;
        }
        b_.emit(binary_bytecode(op, false), {left});
    }

    // A left operand that's a variable already in a register, used where
    // it is, as V8 does: when it needs no check and the right side can't
    // change it. 0 if it isn't one.
    uint32_t register_operand(const Node* left, const Node* right) {
        if (left->kind != Node::Kind::Identifier || !simple(right)) return 0;
        const Variable* v = resolve(scope_, static_cast<const Identifier*>(left)->name).variable;
        if (!v || v->location != Variable::Location::Register) return 0;
        if ((v->lexical() && !known_initialised(v)) || v->kind == Variable::Kind::This) return 0;
        return v->index;
    }
    // An expression that assigns nothing: literals, names, members and
    // operators on them.
    static bool simple(const Node* n) {
        switch (n->kind) {
        case Node::Kind::Number: case Node::Kind::String: case Node::Kind::Boolean: case Node::Kind::Null:
        case Node::Kind::Identifier: case Node::Kind::This: return true;
        case Node::Kind::Member: {
            auto* m = static_cast<const Member*>(n);
            return m->object->kind != Node::Kind::Super && simple(m->object.get()) &&
                   (!m->property.computed || simple(m->property.computed.get()));
        }
        case Node::Kind::Binary: {
            auto* b = static_cast<const Binary*>(n);
            return simple(b->left.get()) && simple(b->right.get());
        }
        case Node::Kind::Unary: {
            auto* u = static_cast<const Unary*>(n);
            return u->op != u"delete" && simple(u->argument.get());
        }
        default: return false;
        }
    }

    // An operator on the accumulator with a register's value: register
    // op acc.
    void apply_compound(const std::u16string& op, uint32_t left) { b_.emit(binary_bytecode(op, false), {left}); }

    void assign(const Assign* a) {
        const auto& op = a->op;
        const Node* target = a->target.get();
        RegisterScope rs(*this);
        if (op == u"=" && (target->kind == Node::Kind::ObjectPattern || target->kind == Node::Kind::ArrayPattern)) {
            uint32_t value = temp();
            visit(a->value.get());
            b_.store_register(value);
            destructure(target, value, Store::Assign);
            b_.load_register(value);
            return;
        }
        bool logical = op == u"&&=" || op == u"||=" || op == u"?\?=";
        if (target->kind == Node::Kind::Identifier) {
            const auto& name = static_cast<const Identifier*>(target)->name;
            if (op == u"=") {
                visit_named(a->value.get(), &name, 0, false);
                store_variable(name, Store::Assign);
                return;
            }
            load_variable(name);
            if (logical) {
                Label end;
                logical_jump(op, end);
                visit_named(a->value.get(), &name, 0, false);
                store_variable(name, Store::Assign);
                b_.bind(end);
                return;
            }
            uint32_t old = temp();
            b_.store_register(old);
            visit(a->value.get());
            apply_compound(op.substr(0, op.size() - 1), old);
            store_variable(name, Store::Assign);
            return;
        }
        if (target->kind != Node::Kind::Member) throw_syntax_error("Invalid left-hand side in assignment");
        MemberReference r = member_reference(static_cast<const Member*>(target));
        if (op == u"=") {
            visit(a->value.get());
            position(a);
            store_member(r);
            return;
        }
        load_member(r);
        if (logical) {
            Label end;
            logical_jump(op, end);
            visit(a->value.get());
            store_member(r);
            b_.bind(end);
            return;
        }
        uint32_t old = temp();
        b_.store_register(old);
        visit(a->value.get());
        apply_compound(op.substr(0, op.size() - 1), old);
        store_member(r);
    }

    // Jumps past a logical assignment when it keeps the current value.
    void logical_jump(const std::u16string& op, Label& end) {
        if (op == u"&&=") b_.jump(B::JumpIfToBooleanFalse, end);
        else if (op == u"||=") b_.jump(B::JumpIfToBooleanTrue, end);
        else b_.jump(B::JumpIfNotUndefinedOrNull, end);
    }

    void update(const Update* u) {
        RegisterScope rs(*this);
        uint32_t old = temp();
        auto finish = [&](const std::function<void()>& store) {
            b_.emit(B::ToNumeric);
            if (!u->prefix) b_.store_register(old);
            b_.emit(u->increment ? B::Inc : B::Dec);
            store();
            if (!u->prefix) b_.load_register(old);
        };
        const Node* target = u->argument.get();
        if (target->kind == Node::Kind::Identifier) {
            const auto& name = static_cast<const Identifier*>(target)->name;
            load_variable(name);
            finish([&] { store_variable(name, Store::Assign); });
            return;
        }
        if (target->kind != Node::Kind::Member) throw_syntax_error("Invalid left-hand side expression in postfix operation");
        MemberReference r = member_reference(static_cast<const Member*>(target));
        load_member(r);
        finish([&] { store_member(r); });
    }

    // ---- Calls ----

    // The arguments: in registers after first, or with a spread, in an
    // array (whose register is returned).
    bool has_spread(const NodeList& args) {
        for (const auto& a : args)
            if (a->kind == Node::Kind::Spread) return true;
        return false;
    }
    uint32_t arguments_array(const NodeList& args) {
        uint32_t array = temp();
        b_.emit(B::CreateArrayLiteral);
        b_.store_register(array);
        for (const auto& a : args) {
            if (a->kind == Node::Kind::Spread) {
                visit(static_cast<const Spread*>(a.get())->argument.get());
                b_.emit(B::SpreadIntoArray, {array});
            } else {
                visit(a.get());
                b_.emit(B::StaInArrayLiteral, {array});
            }
        }
        return array;
    }
    void arguments_into(const NodeList& args, uint32_t first) {
        for (size_t i = 0; i < args.size(); i++) {
            visit(args[i].get());
            b_.store_register(first + static_cast<uint32_t>(i));
        }
    }

    void call(const Call* c) {
        const Node* callee = c->callee.get();
        if (callee->kind == Node::Kind::Super) return super_call(c);
        RegisterScope rs(*this);
        uint32_t function = temp();
        uint32_t count = static_cast<uint32_t>(c->arguments.size());
        bool spread = has_spread(c->arguments);
        uint32_t receiver = temps(spread ? 1 : count + 1);
        bool has_receiver = false;
        const Node* inner = callee;
        Label shortcut, end;
        Label* saved = chain_;
        bool own_chain = false;
        if (inner->kind == Node::Kind::OptionalChain) {
            // (a?.b)() keeps a?.b's this.
            chain_ = &shortcut;
            own_chain = true;
            inner = static_cast<const OptionalChain*>(inner)->expression.get();
        }
        if (inner->kind == Node::Kind::Member) {
            MemberReference r = member_reference(static_cast<const Member*>(inner));
            position(inner);
            load_member(r);
            b_.store_register(function);
            mov(r.object, receiver);
            has_receiver = true;
        } else {
            visit(inner);
            b_.store_register(function);
        }
        if (own_chain) {
            chain_ = saved;
            Label have;
            b_.jump(B::Jump, have);
            b_.bind(shortcut);
            b_.emit(B::LdaUndefined);
            b_.store_register(function);
            b_.bind(have);
        }
        if (c->optional && chain_) {
            b_.load_register(function);
            b_.jump(B::JumpIfUndefinedOrNull, *chain_);
        }
        if (!has_receiver) {
            b_.emit(B::LdaUndefined);
            b_.store_register(receiver);
        }
        if (spread) {
            uint32_t array = arguments_array(c->arguments);
            position(c);
            b_.set_callee_name(describe(callee));
            b_.emit(B::CallWithSpread, {function, receiver, array});
        } else {
            arguments_into(c->arguments, receiver + 1);
            position(c);
            b_.set_callee_name(describe(callee));
            if (has_receiver) b_.emit(B::CallProperty, {function, receiver, count + 1});
            else b_.emit(B::CallUndefinedReceiver, {function, receiver + 1, count});
        }
        (void)end;
    }

    void tagged_template(const TaggedTemplate* t) {
        RegisterScope rs(*this);
        uint32_t function = temp();
        uint32_t count = static_cast<uint32_t>(t->quasi->expressions.size()) + 1;
        uint32_t receiver = temps(count + 1);
        bool has_receiver = false;
        if (t->tag->kind == Node::Kind::Member) {
            MemberReference r = member_reference(static_cast<const Member*>(t->tag.get()));
            load_member(r);
            b_.store_register(function);
            mov(r.object, receiver);
            has_receiver = true;
        } else {
            visit(t->tag.get());
            b_.store_register(function);
        }
        b_.emit(B::GetTemplateObject, {b_.add_constant({BytecodeArray::Constant::Kind::Node, Value(), nullptr, t->quasi.get(), 0})});
        b_.store_register(receiver + 1);
        for (size_t i = 0; i < t->quasi->expressions.size(); i++) {
            visit(t->quasi->expressions[i].get());
            b_.store_register(receiver + 2 + static_cast<uint32_t>(i));
        }
        position(t);
        b_.set_callee_name(describe(t->tag.get()));
        if (has_receiver) b_.emit(B::CallProperty, {function, receiver, count + 1});
        else b_.emit(B::CallUndefinedReceiver, {function, receiver + 1, count});
    }

    void construct(const New* nw) {
        RegisterScope rs(*this);
        uint32_t function = temp();
        visit(nw->callee.get());
        b_.store_register(function);
        if (has_spread(nw->arguments)) {
            uint32_t array = arguments_array(nw->arguments);
            b_.load_register(function);
            position(nw);
            b_.set_callee_name(describe(nw->callee.get()));
            b_.emit(B::ConstructWithSpread, {function, array});
            return;
        }
        uint32_t count = static_cast<uint32_t>(nw->arguments.size());
        uint32_t first = temps(count);
        arguments_into(nw->arguments, first);
        b_.load_register(function);
        position(nw);
        b_.set_callee_name(describe(nw->callee.get()));
        b_.emit(B::Construct, {function, first, count});
    }

    // SuperCall (13.3.7.1).
    void super_call(const Call* c) {
        RegisterScope rs(*this);
        uint32_t constructor = temp(), result = temp();
        load_variable(u".function");
        b_.emit(B::GetSuperConstructor);
        b_.store_register(constructor);
        position(c);
        if (has_spread(c->arguments)) {
            uint32_t array = arguments_array(c->arguments);
            load_variable(u".new_target");
            b_.emit(B::ConstructWithSpread, {constructor, array});
        } else {
            uint32_t count = static_cast<uint32_t>(c->arguments.size());
            uint32_t first = temps(count);
            arguments_into(c->arguments, first);
            load_variable(u".new_target");
            b_.emit(B::Construct, {constructor, first, count});
        }
        b_.store_register(result);
        const Variable* this_variable = resolve(scope_, u".this").variable;
        load_raw(this_variable);
        b_.emit(B::ThrowSuperAlreadyCalledIfNotHole);
        b_.load_register(result);
        if (this_variable->location == Variable::Location::Register) b_.store_register(this_variable->index);
        else store_slot(this_variable);
        uint32_t args = temps(2);
        mov(result, args);
        load_variable(u".function");
        b_.store_register(args + 1);
        runtime(Runtime::InitializeInstanceElements, args, 2);
        b_.load_register(result);
    }

    ProgramInfo& info_;
    const FunctionNode* fn_;
    BytecodeBuilder b_;
    ScopeInfo* scope_;
    ScopeInfo* closure_;
    uint32_t first_temp_ = 0, next_temp_ = 0, max_temp_ = 0;
    std::set<const Variable*> initialised_;
    std::vector<Control*> controls_;
    Label* chain_ = nullptr;  // where an optional chain short-circuits to
    uint32_t result_ = 0;     // a script's completion value
    bool module_ = false, async_ = false, generator_ = false, derived_ = false;
};

}  // namespace

const BytecodeArray& ensure_compiled(SharedFunctionInfo& shared) {
    if (!shared.bytecode) {
        shared.bytecode = Generator(*shared.program, shared).generate();
        if (g_print_bytecode) {
            std::u16string name = shared.node ? shared.name : u"(top level) " + shared.program->program->url;
            std::fputs(disassemble(*shared.bytecode, name).c_str(), stdout);
            std::fflush(stdout);
        }
    }
    return *shared.bytecode;
}

}  // namespace js
