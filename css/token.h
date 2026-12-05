#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace css {

// A CSS Syntax token. Which fields mean anything depends on the type,
// as in the spec, where each token type has its own few values.
struct Token {
    enum class Type {
        Ident,
        Function,
        AtKeyword,
        Hash,
        String,
        BadString,
        Url,
        BadUrl,
        Delim,
        Number,
        Percentage,
        Dimension,
        Whitespace,
        CDO,
        CDC,
        Colon,
        Semicolon,
        Comma,
        LeftSquare,
        RightSquare,
        LeftParen,
        RightParen,
        LeftCurly,
        RightCurly,
        EndOfFile,
    };

    Type type = Type::EndOfFile;
    // The name, string or URL; a delim's one code point; a dimension's
    // number goes in `number` and its unit here.
    std::u32string value;
    double number = 0;
    bool integer = false;  // a number written without . or e
    bool id = false;       // a hash that would be an ident, so usable as an #id

    bool is(Type t) const { return type == t; }
    bool is_delim(char32_t c) const { return type == Type::Delim && value.size() == 1 && value[0] == c; }
    bool is_ident(std::u32string_view name) const;  // ignoring ASCII case
    bool operator==(const Token&) const = default;
};

// The CSS Syntax spec's tokeniser, over a whole style sheet's text,
// preprocessed first.
std::vector<Token> tokenise(std::u32string_view input);

}  // namespace css
