// CSS Syntax Level 3, section 4: tokenisation, with the spec's names.

#include <cmath>

#include "css/token.h"

namespace css {

namespace {

constexpr char32_t kEof = 0xFFFFFFFF;

bool is_digit(char32_t c) { return c >= '0' && c <= '9'; }
bool is_hex_digit(char32_t c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool is_letter(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_non_ascii_ident(char32_t c) {
    return c == 0xB7 || (c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6) || (c >= 0xF8 && c <= 0x37D) ||
           (c >= 0x37F && c <= 0x1FFF) || c == 0x200C || c == 0x200D || c == 0x203F || c == 0x2040 ||
           (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) || (c >= 0x3001 && c <= 0xD7FF) ||
           (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c != kEof);
}
bool is_ident_start(char32_t c) { return is_letter(c) || is_non_ascii_ident(c) || c == '_'; }
bool is_ident_char(char32_t c) { return is_ident_start(c) || is_digit(c) || c == '-'; }
bool is_non_printable(char32_t c) { return c <= 0x08 || c == 0x0B || (c >= 0x0E && c <= 0x1F) || c == 0x7F; }
bool is_whitespace(char32_t c) { return c == '\n' || c == '\t' || c == ' '; }
int hex_value(char32_t c) {
    if (is_digit(c)) return c - '0';
    return (c | 0x20) - 'a' + 10;
}

// Section 3.3: CR, CRLF and FF become LF; NUL and surrogates U+FFFD.
std::u32string preprocess(std::u32string_view in) {
    std::u32string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        char32_t c = in[i];
        if (c == '\r') {
            if (i + 1 < in.size() && in[i + 1] == '\n') i++;
            out += '\n';
        } else if (c == '\f') {
            out += '\n';
        } else if (c == 0 || (c >= 0xD800 && c <= 0xDFFF)) {
            out += 0xFFFD;
        } else {
            out += c;
        }
    }
    return out;
}

class Tokeniser {
public:
    explicit Tokeniser(std::u32string input) : in_(std::move(input)) {}

    std::vector<Token> run() {
        std::vector<Token> tokens;
        for (;;) {
            Token t = consume_token();
            if (t.is(Token::Type::EndOfFile)) return tokens;
            tokens.push_back(std::move(t));
        }
    }

private:
    char32_t peek(size_t ahead = 0) const { return pos_ + ahead < in_.size() ? in_[pos_ + ahead] : kEof; }
    char32_t consume() {
        char32_t c = peek();
        pos_++;
        return c;
    }
    void reconsume() { pos_--; }
    // The current input code point, the one last consumed.
    char32_t current() const { return in_[pos_ - 1]; }

    static Token make(Token::Type type, std::u32string value = {}) {
        Token t;
        t.type = type;
        t.value = std::move(value);
        return t;
    }

    static bool valid_escape(char32_t a, char32_t b) { return a == '\\' && b != '\n'; }

    static bool starts_ident(char32_t a, char32_t b, char32_t c) {
        if (a == '-') return is_ident_start(b) || b == '-' || valid_escape(b, c);
        if (is_ident_start(a)) return true;
        if (a == '\\') return valid_escape(a, b);
        return false;
    }

    static bool starts_number(char32_t a, char32_t b, char32_t c) {
        if (a == '+' || a == '-') return is_digit(b) || (b == '.' && is_digit(c));
        if (a == '.') return is_digit(b);
        return is_digit(a);
    }

    // With the stream, the three code points start at the current one.
    bool current_starts_ident() const { return starts_ident(current(), peek(), peek(1)); }
    bool current_starts_number() const { return starts_number(current(), peek(), peek(1)); }

    void consume_comments() {
        while (peek() == '/' && peek(1) == '*') {
            pos_ += 2;
            while (peek() != kEof && !(peek() == '*' && peek(1) == '/')) pos_++;
            if (peek() != kEof) pos_ += 2;
        }
    }

    Token consume_token() {
        consume_comments();
        char32_t c = consume();
        using T = Token::Type;
        if (is_whitespace(c)) {
            while (is_whitespace(peek())) pos_++;
            return make(T::Whitespace);
        }
        switch (c) {
        case '"':
        case '\'':
            return consume_string(c);
        case '#':
            if (is_ident_char(peek()) || valid_escape(peek(), peek(1))) {
                Token t = make(T::Hash);
                t.id = starts_ident(peek(), peek(1), peek(2));
                t.value = consume_ident_sequence();
                return t;
            }
            return make(T::Delim, std::u32string(1, c));
        case '(': return make(T::LeftParen);
        case ')': return make(T::RightParen);
        case '+':
        case '.':
            if (current_starts_number()) {
                reconsume();
                return consume_numeric();
            }
            return make(T::Delim, std::u32string(1, c));
        case ',': return make(T::Comma);
        case '-':
            if (current_starts_number()) {
                reconsume();
                return consume_numeric();
            }
            if (peek() == '-' && peek(1) == '>') {
                pos_ += 2;
                return make(T::CDC);
            }
            if (current_starts_ident()) {
                reconsume();
                return consume_ident_like();
            }
            return make(T::Delim, std::u32string(1, c));
        case ':': return make(T::Colon);
        case ';': return make(T::Semicolon);
        case '<':
            if (peek() == '!' && peek(1) == '-' && peek(2) == '-') {
                pos_ += 3;
                return make(T::CDO);
            }
            return make(T::Delim, std::u32string(1, c));
        case '@':
            if (starts_ident(peek(), peek(1), peek(2))) return make(T::AtKeyword, consume_ident_sequence());
            return make(T::Delim, std::u32string(1, c));
        case '[': return make(T::LeftSquare);
        case '\\':
            if (valid_escape(c, peek())) {
                reconsume();
                return consume_ident_like();
            }
            return make(T::Delim, std::u32string(1, c));
        case ']': return make(T::RightSquare);
        case '{': return make(T::LeftCurly);
        case '}': return make(T::RightCurly);
        default:
            break;
        }
        if (is_digit(c)) {
            reconsume();
            return consume_numeric();
        }
        // Unicode ranges are only tokenised for @font-face's descriptor,
        // which tinybrowser doesn't read, so U+ is an ordinary ident.
        if (is_ident_start(c)) {
            reconsume();
            return consume_ident_like();
        }
        if (c == kEof) return make(T::EndOfFile);
        return make(T::Delim, std::u32string(1, c));
    }

    Token consume_numeric() {
        auto [value, integer] = consume_number();
        Token t;
        t.number = value;
        t.integer = integer;
        if (starts_ident(peek(), peek(1), peek(2))) {
            t.type = Token::Type::Dimension;
            t.value = consume_ident_sequence();
        } else if (peek() == '%') {
            pos_++;
            t.type = Token::Type::Percentage;
        } else {
            t.type = Token::Type::Number;
        }
        return t;
    }

    Token consume_ident_like() {
        std::u32string name = consume_ident_sequence();
        Token probe = make(Token::Type::Ident, name);
        if (probe.is_ident(U"url") && peek() == '(') {
            pos_++;
            while (is_whitespace(peek()) && is_whitespace(peek(1))) pos_++;
            char32_t a = peek(), b = peek(1);
            if (a == '"' || a == '\'' || (is_whitespace(a) && (b == '"' || b == '\'')))
                return make(Token::Type::Function, name);
            return consume_url();
        }
        if (peek() == '(') {
            pos_++;
            return make(Token::Type::Function, name);
        }
        return probe;
    }

    Token consume_string(char32_t ending) {
        Token t = make(Token::Type::String);
        for (;;) {
            char32_t c = consume();
            if (c == ending || c == kEof) return t;
            if (c == '\n') {
                reconsume();
                return make(Token::Type::BadString);
            }
            if (c == '\\') {
                if (peek() == kEof) continue;
                if (peek() == '\n') {
                    pos_++;
                    continue;
                }
                t.value += consume_escaped();
                continue;
            }
            t.value += c;
        }
    }

    Token consume_url() {
        Token t = make(Token::Type::Url);
        while (is_whitespace(peek())) pos_++;
        for (;;) {
            char32_t c = consume();
            if (c == ')' || c == kEof) return t;
            if (is_whitespace(c)) {
                while (is_whitespace(peek())) pos_++;
                if (peek() == ')' || peek() == kEof) {
                    pos_++;
                    return t;
                }
                consume_bad_url_remnants();
                return make(Token::Type::BadUrl);
            }
            if (c == '"' || c == '\'' || c == '(' || is_non_printable(c)) {
                consume_bad_url_remnants();
                return make(Token::Type::BadUrl);
            }
            if (c == '\\') {
                if (valid_escape(c, peek())) {
                    t.value += consume_escaped();
                    continue;
                }
                consume_bad_url_remnants();
                return make(Token::Type::BadUrl);
            }
            t.value += c;
        }
    }

    void consume_bad_url_remnants() {
        for (;;) {
            char32_t c = consume();
            if (c == ')' || c == kEof) return;
            if (valid_escape(c, peek())) consume_escaped();
        }
    }

    // After a backslash known to start a valid escape.
    char32_t consume_escaped() {
        char32_t c = consume();
        if (is_hex_digit(c)) {
            uint32_t value = hex_value(c);
            for (int i = 0; i < 5 && is_hex_digit(peek()); i++) value = value * 16 + hex_value(consume());
            if (is_whitespace(peek())) pos_++;
            if (value == 0 || (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF) return 0xFFFD;
            return value;
        }
        if (c == kEof) return 0xFFFD;
        return c;
    }

    std::u32string consume_ident_sequence() {
        std::u32string result;
        for (;;) {
            char32_t c = consume();
            if (is_ident_char(c)) {
                result += c;
            } else if (valid_escape(c, peek())) {
                result += consume_escaped();
            } else {
                reconsume();
                return result;
            }
        }
    }

    std::pair<double, bool> consume_number() {
        bool integer = true;
        std::string text;
        if (peek() == '+' || peek() == '-') text += static_cast<char>(consume());
        while (is_digit(peek())) text += static_cast<char>(consume());
        if (peek() == '.' && is_digit(peek(1))) {
            text += static_cast<char>(consume());
            while (is_digit(peek())) text += static_cast<char>(consume());
            integer = false;
        }
        char32_t e = peek();
        if ((e == 'e' || e == 'E') &&
            (is_digit(peek(1)) || ((peek(1) == '+' || peek(1) == '-') && is_digit(peek(2))))) {
            text += 'e';
            pos_++;
            if (peek() == '+' || peek() == '-') text += static_cast<char>(consume());
            while (is_digit(peek())) text += static_cast<char>(consume());
            integer = false;
        }
        return {std::strtod(text.c_str(), nullptr), integer};
    }

    std::u32string in_;
    size_t pos_ = 0;
};

}  // namespace

bool Token::is_ident(std::u32string_view name) const {
    if (type != Type::Ident || value.size() != name.size()) return false;
    for (size_t i = 0; i < name.size(); i++) {
        char32_t a = value[i], b = name[i];
        if (a >= 'A' && a <= 'Z') a += 0x20;
        if (b >= 'A' && b <= 'Z') b += 0x20;
        if (a != b) return false;
    }
    return true;
}

std::vector<Token> tokenise(std::u32string_view input) { return Tokeniser(preprocess(input)).run(); }

}  // namespace css
