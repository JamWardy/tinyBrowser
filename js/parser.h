#pragma once

// ECMAScript's syntactic grammar (sections 13 to 16), by recursive
// descent, into the tree in ast.h. Throws SyntaxError.

#include <memory>
#include <string>

#include "js/ast.h"
#include "js/lexer.h"

namespace js {

std::unique_ptr<Program> parse_script(std::u16string source, std::u16string url);
std::unique_ptr<Program> parse_module(std::u16string source, std::u16string url);

}  // namespace js
