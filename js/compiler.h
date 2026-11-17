#pragma once

// The bytecode generator: a script's or module's tree, with its scope
// analysis, into each function's bytecode, the first time it's called.

#include <map>
#include <memory>
#include <string>

#include "js/ast.h"
#include "js/bytecode.h"
#include "js/scopes.h"

namespace js {

struct ProgramInfo;

// What every closure of one function shares (V8's SharedFunctionInfo):
// its tree, its scope, and once compiled, its bytecode.
struct SharedFunctionInfo {
    const FunctionNode* node = nullptr;  // null for a script's or module's top level
    ProgramInfo* program = nullptr;
    ScopeInfo* scope = nullptr;
    // Its name: its own, or what NamedEvaluation gives an anonymous one.
    std::u16string name;
    std::unique_ptr<BytecodeArray> bytecode;
    uint32_t parameter_count() const { return node ? static_cast<uint32_t>(node->params.size()) : 0; }
};

// A script or module, analysed, with its functions' shared infos.
struct ProgramInfo : std::enable_shared_from_this<ProgramInfo> {
    std::shared_ptr<const Program> program;
    std::unique_ptr<ScopeTree> scopes;
    SharedFunctionInfo top;
    std::map<const FunctionNode*, std::unique_ptr<SharedFunctionInfo>> functions;
    SharedFunctionInfo* shared_for(const FunctionNode* node);
};

std::shared_ptr<ProgramInfo> prepare_program(std::shared_ptr<const Program> program);
// The function's bytecode, generated now if it hasn't been.
const BytecodeArray& ensure_compiled(SharedFunctionInfo& shared);

// --print-bytecode: each function's bytecode, as it's generated.
extern bool g_print_bytecode;

}  // namespace js
