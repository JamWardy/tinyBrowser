#pragma once

// ECMAScript's lexical grammar (section 12): source text, as UTF-16, to
// tokens.

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace js {

struct Token {
    enum class Type {
        End,
        Identifier,   // and keywords, which the parser tells apart
        PrivateName,  // #name
        Punctuator,
        Number,
        String,
        Template,  // a template's piece: see `tail`
        RegExp,
    };
    Type type = Type::End;
    std::u16string value;  // an identifier's name, a punctuator, a string's value, a template piece's cooked text
    double number = 0;
    // A template piece: its raw text, whether its cooked text is
    // undefined (an invalid escape, allowed only in tagged templates),
    // and whether it ends the template.
    std::u16string raw;
    bool cooked_invalid = false;
    bool tail = false;
    std::u16string flags;          // a regular expression's
    bool escaped = false;          // an identifier written with \u escapes
    bool legacy_octal = false;     // a string with an octal escape, or a 0-prefixed number
    bool newline_before = false;   // for automatic semicolon insertion
    size_t start = 0, end = 0;
    int line = 1, column = 1;

    bool is(std::u16string_view punctuator) const { return type == Type::Punctuator && value == punctuator; }
    bool is_name(std::u16string_view name) const { return type == Type::Identifier && !escaped && value == name; }
};

// What a SyntaxError says, and where.
struct SyntaxError : std::runtime_error {
    SyntaxError(const std::string& message, int line, int column)
        : std::runtime_error(message), line(line), column(column) {}
    int line, column;
};

class Lexer {
public:
    explicit Lexer(std::u16string_view source) : s_(source) {}

    // The next token, a / always a punctuator.
    Token next();
    // The token at start again, read as a regular expression literal.
    Token regexp(const Token& slash);
    // After a template's substitution, from its closing }.
    Token template_continue(const Token& brace);

    // To look ahead and come back.
    struct State {
        size_t pos;
        int line;
        size_t line_start;
    };
    State save() const { return {pos_, line_, line_start_}; }
    void restore(State s) {
        pos_ = s.pos;
        line_ = s.line;
        line_start_ = s.line_start;
    }

    std::u16string_view source() const { return s_; }

    [[noreturn]] void error(const std::string& message) const;

private:
    char16_t peek(size_t ahead = 0) const { return pos_ + ahead < s_.size() ? s_[pos_ + ahead] : 0; }
    bool at_end() const { return pos_ >= s_.size(); }
    // Skips whitespace and comments, saying if a line terminator came.
    bool skip_space();
    void newline();
    Token make(Token::Type type, size_t start);
    Token identifier(size_t start, bool private_name);
    Token number(size_t start);
    Token string(size_t start, char16_t quote);
    Token template_piece(size_t start);
    char32_t unicode_escape();
    // An escape after the backslash, appended to out; false if it's
    // invalid (for templates).
    bool escape(std::u16string& out, bool in_template, bool& octal);

    std::u16string_view s_;
    size_t pos_ = 0;
    int line_ = 1;
    size_t line_start_ = 0;
};

bool is_line_terminator(char32_t c);
bool is_id_start(char32_t c);
bool is_id_part(char32_t c);
void append_code_point(std::u16string& out, char32_t c);

}  // namespace js
