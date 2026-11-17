#pragma once

// What interpreter.cpp and modules.cpp share; not for the rest.

#include "js/builtins.h"
#include "js/interpreter.h"

namespace js {

// A function object for a function's shared info, closing over a
// context (InstantiateOrdinaryFunctionObject and its kin).
ScriptFunction* make_closure(SharedFunctionInfo* shared, Context* context, ModuleRecord* module);

// Runs a module's body: undefined once it's done, or with top-level
// await, a promise for when it will be. Throws ThrowCompletion.
Value evaluate_module_body(ModuleRecord* module);

}  // namespace js
