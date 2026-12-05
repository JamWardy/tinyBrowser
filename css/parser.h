#pragma once

#include <string>
#include <variant>
#include <vector>

#include "css/token.h"

namespace css {

struct ComponentValue;

struct Function {
    std::u32string name;
    std::vector<ComponentValue> value;
    bool operator==(const Function&) const = default;
};

// A ()-, []- or {}-block, named by its opening token.
struct SimpleBlock {
    Token::Type open;
    std::vector<ComponentValue> value;
    bool operator==(const SimpleBlock&) const = default;
};

// A preserved token, a function, or a simple block.
struct ComponentValue {
    std::variant<Token, Function, SimpleBlock> v;

    const Token* token() const { return std::get_if<Token>(&v); }
    const Function* function() const { return std::get_if<Function>(&v); }
    const SimpleBlock* block() const { return std::get_if<SimpleBlock>(&v); }
    bool is(Token::Type t) const { return token() && token()->is(t); }
    bool is_whitespace() const { return is(Token::Type::Whitespace); }
    bool operator==(const ComponentValue&) const = default;
};

struct Declaration {
    std::u32string name;
    std::vector<ComponentValue> value;
    bool important = false;
};

// A rule: a qualified rule, which a style rule is, its prelude the
// selector unparsed; or an at-rule, with its name, prelude and block's
// contents. A style rule's nested rules are kept but not applied.
struct Rule {
    std::u32string at_keyword;  // lowercased; empty for a qualified rule
    std::vector<ComponentValue> prelude;
    bool has_block = false;
    std::vector<Declaration> declarations;
    std::vector<Rule> rules;
};

// The CSS Syntax spec's "parse a stylesheet".
std::vector<Rule> parse_stylesheet(std::u32string_view text);

// "Parse a block's contents", for a style attribute, keeping its
// declarations.
std::vector<Declaration> parse_declarations(std::u32string_view text);

// "Parse a list of component values", for a value given as text.
std::vector<ComponentValue> parse_component_values(std::u32string_view text);

}  // namespace css
