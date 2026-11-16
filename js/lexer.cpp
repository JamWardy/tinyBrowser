#include "js/lexer.h"

#include <cmath>
#include <cstdlib>
#include <string>

namespace js {

namespace {

bool is_white_space(char32_t c) {
    return c == '\t' || c == 0x0B || c == 0x0C || c == ' ' || c == 0xA0 || c == 0xFEFF || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool is_digit(char16_t c) { return c >= '0' && c <= '9'; }
int hex_value(char16_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string narrow(std::u16string_view s) {
    std::string out;
    for (char16_t c : s) out += c < 0x80 ? static_cast<char>(c) : '?';
    return out;
}

}  // namespace

bool is_line_terminator(char32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }

// Any non-ASCII letter counts, as DESIGN.md says, not only Unicode's
// ID_Start.
bool is_id_start(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_' ||
           (c >= 0x80 && !is_white_space(c) && !is_line_terminator(c));
}

bool is_id_part(char32_t c) { return is_id_start(c) || is_digit(static_cast<char16_t>(c < 0x80 ? c : 0)) || c == 0x200C || c == 0x200D; }

void append_code_point(std::u16string& out, char32_t c) {
    if (c < 0x10000) {
        out += static_cast<char16_t>(c);
    } else {
        c -= 0x10000;
        out += static_cast<char16_t>(0xD800 + (c >> 10));
        out += static_cast<char16_t>(0xDC00 + (c & 0x3FF));
    }
}

void Lexer::error(const std::string& message) const {
    throw SyntaxError(message, line_, static_cast<int>(pos_ - line_start_) + 1);
}

void Lexer::newline() {
    line_++;
    line_start_ = pos_;
}

bool Lexer::skip_space() {
    bool newline_seen = false;
    while (!at_end()) {
        char16_t c = peek();
        if (c == '\r' && peek(1) == '\n') {
            pos_ += 2;
            newline();
            newline_seen = true;
        } else if (is_line_terminator(c)) {
            pos_++;
            newline();
            newline_seen = true;
        } else if (is_white_space(c)) {
            pos_++;
        } else if (c == '/' && peek(1) == '/') {
            while (!at_end() && !is_line_terminator(peek())) pos_++;
        } else if (c == '/' && peek(1) == '*') {
            pos_ += 2;
            for (;;) {
                if (at_end()) error("Invalid or unexpected token");
                if (peek() == '*' && peek(1) == '/') {
                    pos_ += 2;
                    break;
                }
                if (peek() == '\r' && peek(1) == '\n') pos_++;
                if (is_line_terminator(peek())) {
                    pos_++;
                    newline();
                    newline_seen = true;
                } else {
                    pos_++;
                }
            }
        } else {
            break;
        }
    }
    return newline_seen;
}

Token Lexer::make(Token::Type type, size_t start) {
    Token t;
    t.type = type;
    t.start = start;
    t.end = pos_;
    return t;
}

Token Lexer::next() {
    bool newline_seen = skip_space();
    size_t start = pos_;
    int line = line_;
    int column = static_cast<int>(pos_ - line_start_) + 1;
    Token t;
    if (at_end()) {
        t = make(Token::Type::End, start);
    } else {
        char16_t c = peek();
        if (is_id_start(c) || c == '\\') {
            t = identifier(start, false);
        } else if (c == '#') {
            pos_++;
            if (!is_id_start(peek()) && peek() != '\\') error("Invalid or unexpected token");
            t = identifier(start, true);
        } else if (is_digit(c) || (c == '.' && is_digit(peek(1)))) {
            t = number(start);
        } else if (c == '"' || c == '\'') {
            pos_++;
            t = string(start, c);
        } else if (c == '`') {
            pos_++;
            t = template_piece(start);
        } else {
            static const char16_t* const punctuators[] = {
                u">>>=", u"...", u"===", u"!==", u"**=", u"<<=", u">>=", u">>>", u"&&=", u"||=", u"?\?=",
                u"=>",   u"==",  u"!=",  u"<=",  u">=",  u"&&",  u"||",  u"?\?", u"?.",  u"++",  u"--",
                u"+=",   u"-=",  u"*=",  u"/=",  u"%=",  u"&=",  u"|=",  u"^=",  u"<<",  u">>",  u"**",
                u"{",    u"}",   u"(",   u")",   u"[",   u"]",   u";",   u",",   u"<",   u">",   u"+",
                u"-",    u"*",   u"/",   u"%",   u"&",   u"|",   u"^",   u"!",   u"~",   u"?",   u":",
                u"=",    u".",   u"@",
            };
            bool found = false;
            for (const char16_t* p : punctuators) {
                std::u16string_view candidate(p);
                if (s_.substr(pos_, candidate.size()) != candidate) continue;
                // ?. followed by a digit is ? then a number, as in a?.5:0.
                if (candidate == u"?." && is_digit(peek(2))) continue;
                pos_ += candidate.size();
                t = make(Token::Type::Punctuator, start);
                t.value = candidate;
                found = true;
                break;
            }
            if (!found) error("Invalid or unexpected token");
        }
    }
    t.newline_before = newline_seen;
    t.line = line;
    t.column = column;
    return t;
}

char32_t Lexer::unicode_escape() {
    // After \u: four hex digits, or {hex digits}.
    if (peek() == '{') {
        pos_++;
        char32_t v = 0;
        int digits = 0;
        while (hex_value(peek()) >= 0) {
            v = v * 16 + hex_value(peek());
            if (v > 0x10FFFF) error("Undefined Unicode code-point");
            pos_++;
            digits++;
        }
        if (!digits || peek() != '}') error("Invalid Unicode escape sequence");
        pos_++;
        return v;
    }
    char32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_value(peek());
        if (h < 0) error("Invalid Unicode escape sequence");
        v = v * 16 + h;
        pos_++;
    }
    return v;
}

Token Lexer::identifier(size_t start, bool private_name) {
    std::u16string name;
    bool escaped = false;
    bool first = true;
    while (!at_end()) {
        char16_t c = peek();
        char32_t cp;
        if (c == '\\') {
            if (peek(1) != 'u') error("Invalid or unexpected token");
            pos_ += 2;
            cp = unicode_escape();
            escaped = true;
            if (first ? !is_id_start(cp) : !is_id_part(cp)) error("Invalid Unicode escape sequence");
            append_code_point(name, cp);
        } else if (first ? is_id_start(c) : is_id_part(c)) {
            name += c;
            pos_++;
        } else {
            break;
        }
        first = false;
    }
    Token t = make(private_name ? Token::Type::PrivateName : Token::Type::Identifier, start);
    t.value = std::move(name);
    t.escaped = escaped;
    return t;
}

Token Lexer::number(size_t start) {
    auto digits = [&](auto valid) {
        std::string out;
        bool last_separator = true;
        while (!at_end()) {
            char16_t c = peek();
            if (c == '_') {
                if (last_separator || !valid(peek(1))) error("Numeric separators are not allowed here");
                pos_++;
                last_separator = true;
                continue;
            }
            if (!valid(c)) break;
            out += static_cast<char>(c);
            pos_++;
            last_separator = false;
        }
        return out;
    };
    Token t;
    double value = 0;
    char16_t c = peek();
    char16_t base_char = peek(1) | 0x20;
    if (c == '0' && (base_char == 'x' || base_char == 'o' || base_char == 'b')) {
        pos_ += 2;
        int base = base_char == 'x' ? 16 : base_char == 'o' ? 8 : 2;
        std::string d = digits([base](char16_t ch) { int v = hex_value(ch); return v >= 0 && v < base; });
        if (d.empty()) error("Invalid or unexpected token");
        for (char ch : d) value = value * base + hex_value(ch);
    } else if (c == '0' && is_digit(peek(1))) {
        error("Octal literals are not allowed in strict mode.");
    } else {
        std::string text = digits(is_digit);
        if (peek() == '.') {
            pos_++;
            text += '.';
            text += digits(is_digit);
        }
        if ((peek() | 0x20) == 'e') {
            text += 'e';
            pos_++;
            if (peek() == '+' || peek() == '-') text += static_cast<char>(peek()), pos_++;
            std::string e = digits(is_digit);
            if (e.empty()) error("Invalid or unexpected token");
            text += e;
        }
        value = std::strtod(text.c_str(), nullptr);
    }
    if (peek() == 'n') error("BigInt literals are not supported");
    if (is_id_start(peek()) || is_digit(peek())) error("Invalid or unexpected token");
    t = make(Token::Type::Number, start);
    t.number = value;
    return t;
}

bool Lexer::escape(std::u16string& out, bool in_template, bool& octal) {
    char16_t c = peek();
    if (at_end()) error("Invalid or unexpected token");
    pos_++;
    switch (c) {
    case 'n': out += u'\n'; return true;
    case 't': out += u'\t'; return true;
    case 'r': out += u'\r'; return true;
    case 'b': out += u'\b'; return true;
    case 'f': out += u'\f'; return true;
    case 'v': out += u'\v'; return true;
    case '\r':
        if (peek() == '\n') pos_++;
        newline();
        return true;
    case '\n':
    case 0x2028:
    case 0x2029: newline(); return true;
    case 'x': {
        int a = hex_value(peek()), b = hex_value(peek(1));
        if (a < 0 || b < 0) {
            if (in_template) return false;
            error("Invalid hexadecimal escape sequence");
        }
        pos_ += 2;
        out += static_cast<char16_t>(a * 16 + b);
        return true;
    }
    case 'u': {
        if (in_template) {
            // Invalid escapes make a tagged template's cooked text undefined.
            size_t saved = pos_;
            try {
                append_code_point(out, unicode_escape());
            } catch (const SyntaxError&) {
                pos_ = saved;
                return false;
            }
            return true;
        }
        append_code_point(out, unicode_escape());
        return true;
    }
    default:
        if (c == '0' && !is_digit(peek())) {
            out += u'\0';
            return true;
        }
        if (is_digit(c)) {
            if (in_template) return false;
            octal = true;
            error("Octal escape sequences are not allowed in strict mode.");
        }
        out += c;
        return true;
    }
}

Token Lexer::string(size_t start, char16_t quote) {
    std::u16string value;
    bool octal = false;
    for (;;) {
        if (at_end() || peek() == '\n' || peek() == '\r') error("Invalid or unexpected token");
        char16_t c = peek();
        if (c == quote) {
            pos_++;
            break;
        }
        if (c == '\\') {
            pos_++;
            escape(value, false, octal);
            continue;
        }
        value += c;
        pos_++;
    }
    Token t = make(Token::Type::String, start);
    t.value = std::move(value);
    t.legacy_octal = octal;
    return t;
}

Token Lexer::template_piece(size_t start) {
    std::u16string cooked, raw;
    bool invalid = false;
    bool tail;
    for (;;) {
        if (at_end()) error("Unterminated template literal");
        char16_t c = peek();
        if (c == '`') {
            pos_++;
            tail = true;
            break;
        }
        if (c == '$' && peek(1) == '{') {
            pos_ += 2;
            tail = false;
            break;
        }
        if (c == '\\') {
            size_t escape_start = pos_;
            pos_++;
            bool octal = false;
            if (!escape(cooked, true, octal)) {
                invalid = true;
                // Skip the rest of the bad escape's characters.
                if (!at_end() && peek() != '`') pos_++;
            }
            for (size_t i = escape_start; i < pos_; i++) {
                // Raw text has CR and CRLF as LF.
                if (s_[i] == '\r') {
                    raw += u'\n';
                    if (i + 1 < pos_ && s_[i + 1] == '\n') i++;
                } else {
                    raw += s_[i];
                }
            }
            continue;
        }
        if (c == '\r') {
            pos_++;
            if (peek() == '\n') pos_++;
            newline();
            cooked += u'\n';
            raw += u'\n';
            continue;
        }
        if (is_line_terminator(c)) {
            pos_++;
            newline();
            cooked += c;
            raw += c;
            continue;
        }
        cooked += c;
        raw += c;
        pos_++;
    }
    Token t = make(Token::Type::Template, start);
    t.value = std::move(cooked);
    t.raw = std::move(raw);
    t.cooked_invalid = invalid;
    t.tail = tail;
    return t;
}

Token Lexer::template_continue(const Token& brace) {
    pos_ = brace.start + 1;
    Token t = template_piece(brace.start);
    t.line = brace.line;
    t.column = brace.column;
    return t;
}

Token Lexer::regexp(const Token& slash) {
    pos_ = slash.start + 1;
    std::u16string body;
    bool in_class = false;
    for (;;) {
        if (at_end() || is_line_terminator(peek())) error("Invalid regular expression: missing /");
        char16_t c = peek();
        if (c == '\\') {
            body += c;
            pos_++;
            if (at_end() || is_line_terminator(peek())) error("Invalid regular expression: missing /");
            body += peek();
            pos_++;
            continue;
        }
        if (c == '[') in_class = true;
        else if (c == ']') in_class = false;
        else if (c == '/' && !in_class) {
            pos_++;
            break;
        }
        body += c;
        pos_++;
    }
    std::u16string flags;
    while (!at_end() && is_id_part(peek())) {
        flags += peek();
        pos_++;
    }
    Token t = make(Token::Type::RegExp, slash.start);
    t.value = std::move(body);
    t.flags = std::move(flags);
    t.line = slash.line;
    t.column = slash.column;
    t.newline_before = slash.newline_before;
    (void)narrow;
    return t;
}

}  // namespace js
