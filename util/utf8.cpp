#include "util/utf8.h"

namespace util {

std::u32string utf8_decode(std::string_view bytes) {
    std::u32string out;
    out.reserve(bytes.size());
    char32_t code_point = 0;
    int needed = 0, seen = 0;
    unsigned char lower = 0x80, upper = 0xBF;

    for (size_t i = 0; i < bytes.size(); i++) {
        unsigned char byte = bytes[i];
        if (needed == 0) {
            if (byte <= 0x7F) {
                out += byte;
            } else if (byte >= 0xC2 && byte <= 0xDF) {
                needed = 1;
                code_point = byte & 0x1F;
            } else if (byte >= 0xE0 && byte <= 0xEF) {
                if (byte == 0xE0) lower = 0xA0;
                if (byte == 0xED) upper = 0x9F;  // no surrogates
                needed = 2;
                code_point = byte & 0xF;
            } else if (byte >= 0xF0 && byte <= 0xF4) {
                if (byte == 0xF0) lower = 0x90;
                if (byte == 0xF4) upper = 0x8F;  // nothing past U+10FFFF
                needed = 3;
                code_point = byte & 0x7;
            } else {
                out += U'�';
            }
            continue;
        }
        if (byte < lower || byte > upper) {
            // The sequence so far is one error; this byte starts afresh.
            code_point = 0;
            needed = seen = 0;
            lower = 0x80;
            upper = 0xBF;
            out += U'�';
            i--;
            continue;
        }
        lower = 0x80;
        upper = 0xBF;
        code_point = (code_point << 6) | (byte & 0x3F);
        if (++seen == needed) {
            out += code_point;
            code_point = 0;
            needed = seen = 0;
        }
    }
    if (needed != 0) out += U'�';
    return out;
}

void utf8_append(std::string& out, char32_t c) {
    if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) c = 0xFFFD;
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::string utf8_encode(std::u32string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char32_t c : text) utf8_append(out, c);
    return out;
}

std::string narrow(std::u32string_view ascii) {
    std::string out;
    out.reserve(ascii.size());
    for (char32_t c : ascii) out += c < 0x80 ? static_cast<char>(c) : '?';
    return out;
}

std::u32string widen(std::string_view ascii) {
    std::u32string out;
    out.reserve(ascii.size());
    for (unsigned char c : ascii) out += c;
    return out;
}

}  // namespace util
