#pragma once

#include <string>
#include <string_view>

namespace util {

// Code points are kept as char32_t; bytes on the wire as std::string.

// Invalid bytes become U+FFFD, one per maximal invalid sequence, as the
// Encoding spec's UTF-8 decoder does. A byte order mark is kept.
std::u32string utf8_decode(std::string_view bytes);

// Surrogates, which a scalar value string can't hold, become U+FFFD.
std::string utf8_encode(std::u32string_view text);
void utf8_append(std::string& out, char32_t c);

// For ASCII-only text, such as tag names, in messages and comparisons.
std::string narrow(std::u32string_view ascii);
std::u32string widen(std::string_view ascii);

}  // namespace util
