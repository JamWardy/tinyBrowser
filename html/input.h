#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace html {

struct UnsupportedPage : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// A reply's body as the tokeniser's input: checked to be HTML in UTF-8,
// decoded, and with newlines normalised, as DESIGN.md says. Throws
// UnsupportedPage.
std::u32string input_stream(std::optional<std::string_view> content_type, std::string_view body);

}  // namespace html
