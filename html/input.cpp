#include "html/input.h"

#include <array>

#include "util/utf8.h"

namespace html {

namespace {

bool is_ascii_whitespace(char c) {
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && is_ascii_whitespace(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_ascii_whitespace(s.back())) s.remove_suffix(1);
    return s;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return out;
}

// UTF-8's labels in the Encoding spec.
bool is_utf8_label(std::string_view label) {
    static const std::array<std::string_view, 6> labels = {
        "unicode-1-1-utf-8", "unicode11utf8", "unicode20utf8", "utf-8", "utf8", "x-unicode20utf8"};
    std::string l = lower(trim(label));
    for (auto known : labels)
        if (l == known) return true;
    return false;
}

struct ContentType {
    std::string essence;  // "text/html"
    std::optional<std::string> charset;
};

// type/subtype, then ;-separated name=value parameters, the value maybe
// in quotes. Simpler than the MIME Sniffing spec's parser: a quoted
// value's backslash escapes aren't undone.
ContentType parse_content_type(std::string_view s) {
    ContentType result;
    size_t semi = s.find(';');
    result.essence = lower(trim(s.substr(0, semi)));
    while (semi != std::string_view::npos) {
        s.remove_prefix(semi + 1);
        semi = s.find(';');
        std::string_view param = trim(s.substr(0, semi));
        size_t eq = param.find('=');
        if (eq == std::string_view::npos) continue;
        if (lower(trim(param.substr(0, eq))) != "charset" || result.charset) continue;
        std::string_view value = trim(param.substr(eq + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        result.charset = std::string(value);
    }
    return result;
}

}  // namespace

std::u32string input_stream(std::optional<std::string_view> content_type, std::string_view body) {
    std::optional<std::string> charset;
    if (content_type) {
        ContentType type = parse_content_type(*content_type);
        if (type.essence != "text/html")
            throw UnsupportedPage("not an HTML page: " + type.essence);
        charset = type.charset;
    }

    // A byte order mark outranks the charset, as in the Encoding spec.
    if (body.starts_with("\xEF\xBB\xBF"))
        body.remove_prefix(3);
    else if (body.starts_with("\xFE\xFF") || body.starts_with("\xFF\xFE"))
        throw UnsupportedPage("tinybrowser only reads UTF-8, not UTF-16");
    else if (charset && !is_utf8_label(*charset))
        throw UnsupportedPage("tinybrowser only reads UTF-8, not " + *charset);

    std::u32string decoded = util::utf8_decode(body);

    // Each CRLF, and each CR on its own, becomes LF.
    std::u32string out;
    out.reserve(decoded.size());
    for (size_t i = 0; i < decoded.size(); i++) {
        if (decoded[i] == '\r') {
            out += '\n';
            if (i + 1 < decoded.size() && decoded[i + 1] == '\n') i++;
        } else {
            out += decoded[i];
        }
    }
    return out;
}

}  // namespace html
