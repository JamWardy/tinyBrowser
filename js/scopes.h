#pragma once

// Scope analysis: every scope in a script or module, what each declares,
// and where each variable lives: a register, a context slot, or found
// by name (globals and module bindings), as V8's scope analysis decides.

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "js/ast.h"

namespace js {

struct ScopeInfo;

struct Variable {
    std::u16string name;
    enum class Kind {
        Var, Let, Const, Parameter, Function, CatchParameter,
        This, NewTarget, Closure,  // a non-arrow function's own
        FunctionName,              // a named function expression's name: the function itself
        Arguments, ClassBinding, PrivateName,
    } kind;
    enum class Location { Register, Context, Global, Module } location = Location::Register;
    uint32_t index = 0;     // its register or context slot
    bool captured = false;  // an inner function uses it
    ScopeInfo* scope = nullptr;

    // Starts as the hole, and reads check for it.
    bool lexical() const {
        return kind == Kind::Let || kind == Kind::Const || kind == Kind::ClassBinding;
    }
    bool immutable() const {
        return kind == Kind::Const || kind == Kind::ClassBinding || kind == Kind::FunctionName ||
               kind == Kind::PrivateName;
    }
};

struct ScopeInfo {
    enum class Kind { Script, Module, Function, FunctionBody, Block, Catch, Class, Switch, Loop } kind;
    ScopeInfo* outer = nullptr;
    // A Function, Script or Module scope: where a closure's frame begins.
    ScopeInfo* closure = nullptr;
    const FunctionNode* function = nullptr;  // a Function scope's
    std::vector<std::unique_ptr<Variable>> variables;
    uint32_t context_slots = 0;
    // The registers a closure scope's frame needs, past its parameters.
    uint32_t register_count = 0;

    bool is_closure() const { return kind == Kind::Function || kind == Kind::Script || kind == Kind::Module; }
    bool is_arrow() const { return function && function->is_arrow; }
    bool needs_context() const { return context_slots > 0; }
    Variable* find(const std::u16string& name) const;
    Variable* declare(const std::u16string& name, Variable::Kind kind);
};

struct ScopeTree {
    ScopeInfo* top = nullptr;
    // The scope each node that makes one makes: a FunctionNode, Program,
    // Block, For, ForInOf, Switch, Try (its catch), or ClassNode.
    std::map<const void*, ScopeInfo*> scopes;
    // A non-simple function's body scope, by its FunctionNode.
    std::map<const void*, ScopeInfo*> body_scopes;
    std::vector<std::unique_ptr<ScopeInfo>> all;

    ScopeInfo* scope_of(const void* node) const;
};

std::unique_ptr<ScopeTree> analyse_scopes(const Program& program);

// What a name means from a scope: its variable, and whether reaching it
// leaves the current closure. A null variable is a global.
struct Resolution {
    Variable* variable = nullptr;
    bool crosses_closure = false;
};
Resolution resolve(const ScopeInfo* from, const std::u16string& name);

// The names a pattern binds.
void bound_names(const Node* pattern, std::vector<std::u16string>& out);

}  // namespace js
