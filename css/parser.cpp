// CSS Syntax Level 3, section 5: parsing, with the spec's names.

#include "css/parser.h"

#include <optional>

namespace css {

namespace {

using T = Token::Type;

T mirror(T open) {
    switch (open) {
    case T::LeftCurly: return T::RightCurly;
    case T::LeftSquare: return T::RightSquare;
    default: return T::RightParen;
    }
}

// A block's contents: its declarations, and the rules in it.
struct BlockContents {
    std::vector<Declaration> declarations;
    std::vector<Rule> rules;
};

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

    std::vector<Rule> stylesheet_contents() {
        std::vector<Rule> rules;
        for (;;) {
            const Token& t = next();
            if (t.is(T::Whitespace) || t.is(T::CDO) || t.is(T::CDC)) {
                discard();
            } else if (t.is(T::EndOfFile)) {
                return rules;
            } else if (t.is(T::AtKeyword)) {
                rules.push_back(consume_at_rule(false));
            } else if (auto rule = consume_qualified_rule(std::nullopt, false)) {
                rules.push_back(std::move(*rule));
            }
        }
    }

    BlockContents block_contents() {
        BlockContents contents;
        for (;;) {
            const Token& t = next();
            if (t.is(T::Whitespace) || t.is(T::Semicolon)) {
                discard();
            } else if (t.is(T::EndOfFile) || t.is(T::RightCurly)) {
                return contents;
            } else if (t.is(T::AtKeyword)) {
                contents.rules.push_back(consume_at_rule(true));
            } else {
                size_t mark = index_;
                if (auto declaration = consume_declaration(true)) {
                    contents.declarations.push_back(std::move(*declaration));
                } else {
                    index_ = mark;
                    if (auto rule = consume_qualified_rule(T::Semicolon, true)) contents.rules.push_back(std::move(*rule));
                }
            }
        }
    }

    std::vector<ComponentValue> list_of_component_values(std::optional<T> stop, bool nested) {
        std::vector<ComponentValue> values;
        for (;;) {
            const Token& t = next();
            if (t.is(T::EndOfFile) || (stop && t.is(*stop))) return values;
            if (t.is(T::RightCurly)) {
                if (nested) return values;
                values.push_back({consume()});
                continue;
            }
            values.push_back(consume_component_value());
        }
    }

private:
    const Token& next() const { return index_ < tokens_.size() ? tokens_[index_] : eof_; }
    Token consume() {
        Token t = next();
        if (index_ < tokens_.size()) index_++;
        return t;
    }
    void discard() {
        if (index_ < tokens_.size()) index_++;
    }
    void discard_whitespace() {
        while (next().is(T::Whitespace)) discard();
    }

    Rule consume_at_rule(bool nested) {
        Rule rule;
        rule.at_keyword = consume().value;
        for (char32_t& c : rule.at_keyword)
            if (c >= 'A' && c <= 'Z') c += 0x20;
        for (;;) {
            const Token& t = next();
            if (t.is(T::Semicolon) || t.is(T::EndOfFile)) {
                discard();
                return rule;
            }
            if (t.is(T::RightCurly)) {
                if (nested) return rule;
                rule.prelude.push_back({consume()});
                continue;
            }
            if (t.is(T::LeftCurly)) {
                BlockContents contents = consume_block();
                rule.has_block = true;
                rule.declarations = std::move(contents.declarations);
                rule.rules = std::move(contents.rules);
                return rule;
            }
            rule.prelude.push_back(consume_component_value());
        }
    }

    std::optional<Rule> consume_qualified_rule(std::optional<T> stop, bool nested) {
        Rule rule;
        for (;;) {
            const Token& t = next();
            if (t.is(T::EndOfFile) || (stop && t.is(*stop))) return std::nullopt;
            if (t.is(T::RightCurly)) {
                if (nested) return std::nullopt;
                rule.prelude.push_back({consume()});
                continue;
            }
            if (t.is(T::LeftCurly)) {
                if (looks_like_custom_property(rule.prelude)) {
                    if (nested) {
                        consume_bad_declaration_remnants(true);
                    } else {
                        consume_block();
                    }
                    return std::nullopt;
                }
                BlockContents contents = consume_block();
                rule.has_block = true;
                rule.declarations = std::move(contents.declarations);
                rule.rules = std::move(contents.rules);
                return rule;
            }
            rule.prelude.push_back(consume_component_value());
        }
    }

    static bool looks_like_custom_property(const std::vector<ComponentValue>& prelude) {
        std::vector<const ComponentValue*> first;
        for (const auto& v : prelude) {
            if (v.is_whitespace()) continue;
            first.push_back(&v);
            if (first.size() == 2) break;
        }
        return first.size() == 2 && first[0]->is(T::Ident) && first[0]->token()->value.starts_with(U"--") &&
               first[1]->is(T::Colon);
    }

    BlockContents consume_block() {
        discard();  // the {
        BlockContents contents = block_contents();
        discard();  // the }
        return contents;
    }

    std::optional<Declaration> consume_declaration(bool nested) {
        Declaration decl;
        if (!next().is(T::Ident)) {
            consume_bad_declaration_remnants(nested);
            return std::nullopt;
        }
        decl.name = consume().value;
        discard_whitespace();
        if (!next().is(T::Colon)) {
            consume_bad_declaration_remnants(nested);
            return std::nullopt;
        }
        discard();
        discard_whitespace();
        decl.value = list_of_component_values(T::Semicolon, nested);

        // A trailing "! important", whitespace allowed between.
        std::vector<size_t> significant;
        for (size_t i = 0; i < decl.value.size(); i++)
            if (!decl.value[i].is_whitespace()) significant.push_back(i);
        if (significant.size() >= 2) {
            const auto& bang = decl.value[significant[significant.size() - 2]];
            const auto& word = decl.value[significant.back()];
            if (bang.token() && bang.token()->is_delim('!') && word.token() && word.token()->is_ident(U"important")) {
                decl.value.resize(significant[significant.size() - 2]);
                decl.important = true;
            }
        }
        while (!decl.value.empty() && decl.value.back().is_whitespace()) decl.value.pop_back();

        if (!decl.name.starts_with(U"--")) {
            bool has_curly = false, has_other = false;
            for (const auto& v : decl.value) {
                if (v.block() && v.block()->open == T::LeftCurly)
                    has_curly = true;
                else if (!v.is_whitespace())
                    has_other = true;
            }
            if (has_curly && has_other) return std::nullopt;
        }
        return decl;
    }

    void consume_bad_declaration_remnants(bool nested) {
        for (;;) {
            const Token& t = next();
            if (t.is(T::EndOfFile) || t.is(T::Semicolon)) {
                discard();
                return;
            }
            if (t.is(T::RightCurly)) {
                if (nested) return;
                discard();
                continue;
            }
            consume_component_value();
        }
    }

    ComponentValue consume_component_value() {
        const Token& t = next();
        if (t.is(T::LeftCurly) || t.is(T::LeftSquare) || t.is(T::LeftParen)) return {consume_simple_block()};
        if (t.is(T::Function)) return {consume_function()};
        return {consume()};
    }

    SimpleBlock consume_simple_block() {
        SimpleBlock block{next().type, {}};
        T ending = mirror(block.open);
        discard();
        for (;;) {
            const Token& t = next();
            if (t.is(T::EndOfFile) || t.is(ending)) {
                discard();
                return block;
            }
            block.value.push_back(consume_component_value());
        }
    }

    Function consume_function() {
        Function function{consume().value, {}};
        for (;;) {
            const Token& t = next();
            if (t.is(T::EndOfFile) || t.is(T::RightParen)) {
                discard();
                return function;
            }
            function.value.push_back(consume_component_value());
        }
    }

    std::vector<Token> tokens_;
    size_t index_ = 0;
    Token eof_;
};

}  // namespace

std::vector<Rule> parse_stylesheet(std::u32string_view text) {
    return Parser(tokenise(text)).stylesheet_contents();
}

std::vector<Declaration> parse_declarations(std::u32string_view text) {
    return Parser(tokenise(text)).block_contents().declarations;
}

std::vector<ComponentValue> parse_component_values(std::u32string_view text) {
    return Parser(tokenise(text)).list_of_component_values(std::nullopt, false);
}

}  // namespace css
