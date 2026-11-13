// The URL spec's basic URL parser (section 4.4) and host parser (3.5),
// with the spec's state names. Comments name steps only where the code
// alone doesn't make the spec's step clear.

#include "net/url.h"

#include "util/utf8.h"

namespace net {

namespace {

constexpr char32_t kEof = 0xFFFFFFFF;

bool is_ascii_alpha(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_ascii_digit(char32_t c) { return c >= '0' && c <= '9'; }
bool is_ascii_hex_digit(char32_t c) {
    return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
bool is_ascii_alphanumeric(char32_t c) { return is_ascii_alpha(c) || is_ascii_digit(c); }
char32_t ascii_lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }
int hex_value(char32_t c) {
    if (is_ascii_digit(c)) return c - '0';
    return ascii_lower(c) - 'a' + 10;
}

std::optional<uint16_t> default_port(std::string_view scheme) {
    if (scheme == "http" || scheme == "ws") return 80;
    if (scheme == "https" || scheme == "wss") return 443;
    if (scheme == "ftp") return 21;
    return std::nullopt;
}

bool is_special_scheme(std::string_view scheme) {
    return scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" ||
           scheme == "ftp" || scheme == "file";
}

// The percent-encode sets, each the one before it plus a few bytes.
using EncodeSet = bool (*)(unsigned char);
bool in_c0_control_set(unsigned char b) { return b < 0x20 || b > 0x7E; }
bool in_fragment_set(unsigned char b) {
    return in_c0_control_set(b) || b == ' ' || b == '"' || b == '<' || b == '>' || b == '`';
}
bool in_query_set(unsigned char b) {
    return in_c0_control_set(b) || b == ' ' || b == '"' || b == '#' || b == '<' || b == '>';
}
bool in_special_query_set(unsigned char b) { return in_query_set(b) || b == '\''; }
bool in_path_set(unsigned char b) {
    return in_query_set(b) || b == '?' || b == '^' || b == '`' || b == '{' || b == '}';
}
bool in_userinfo_set(unsigned char b) {
    return in_path_set(b) || b == '/' || b == ':' || b == ';' || b == '=' || b == '@' ||
           (b >= '[' && b <= ']') || b == '|';
}

void percent_encode(std::string& out, char32_t c, EncodeSet set) {
    static const char hex[] = "0123456789ABCDEF";
    std::string bytes;
    util::utf8_append(bytes, c);
    for (unsigned char b : bytes) {
        if (set(b)) {
            out += '%';
            out += hex[b >> 4];
            out += hex[b & 0xF];
        } else {
            out += static_cast<char>(b);
        }
    }
}

std::string percent_decode(std::string_view in) {
    std::string out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '%' && i + 2 < in.size() && is_ascii_hex_digit(in[i + 1]) &&
            is_ascii_hex_digit(in[i + 2])) {
            out += static_cast<char>(hex_value(in[i + 1]) * 16 + hex_value(in[i + 2]));
            i += 2;
        } else {
            out += in[i];
        }
    }
    return out;
}

bool is_forbidden_host_code_point(char32_t c) {
    switch (c) {
    case 0x00: case '\t': case '\n': case '\r': case ' ': case '#': case '/': case ':':
    case '<': case '>': case '?': case '@': case '[': case '\\': case ']': case '^': case '|':
        return true;
    default:
        return false;
    }
}

bool is_forbidden_domain_code_point(char32_t c) {
    return is_forbidden_host_code_point(c) || c <= 0x1F || c == '%' || c == 0x7F;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

bool is_single_dot(std::string_view s) { return s == "." || ascii_iequals(s, "%2e"); }
bool is_double_dot(std::string_view s) {
    return s == ".." || ascii_iequals(s, ".%2e") || ascii_iequals(s, "%2e.") ||
           ascii_iequals(s, "%2e%2e");
}

std::vector<std::u32string> split_on_dots(std::u32string_view s) {
    std::vector<std::u32string> parts(1);
    for (char32_t c : s) {
        if (c == '.')
            parts.emplace_back();
        else
            parts.back() += c;
    }
    return parts;
}

// Gives the number and whether it was written in hex or octal.
std::optional<std::pair<uint64_t, bool>> parse_ipv4_number(std::u32string_view input) {
    if (input.empty()) return std::nullopt;
    bool validation_error = false;
    int radix = 10;
    if (input.size() >= 2 && input[0] == '0' && (input[1] == 'x' || input[1] == 'X')) {
        validation_error = true;
        input.remove_prefix(2);
        radix = 16;
    } else if (input.size() >= 2 && input[0] == '0') {
        validation_error = true;
        input.remove_prefix(1);
        radix = 8;
    }
    if (input.empty()) return std::pair<uint64_t, bool>{0, true};
    uint64_t value = 0;
    for (char32_t c : input) {
        int digit;
        if (radix == 16 && is_ascii_hex_digit(c))
            digit = hex_value(c);
        else if (radix == 10 && is_ascii_digit(c))
            digit = c - '0';
        else if (radix == 8 && c >= '0' && c <= '7')
            digit = c - '0';
        else
            return std::nullopt;
        // Anything this big fails later anyway; stopping here avoids overflow.
        if (value <= (uint64_t{1} << 40)) value = value * radix + digit;
    }
    return std::pair<uint64_t, bool>{value, validation_error};
}

bool ends_in_a_number(std::u32string_view input) {
    auto parts = split_on_dots(input);
    if (parts.back().empty()) {
        if (parts.size() == 1) return false;
        parts.pop_back();
    }
    const std::u32string& last = parts.back();
    if (!last.empty()) {
        bool all_digits = true;
        for (char32_t c : last) all_digits = all_digits && is_ascii_digit(c);
        if (all_digits) return true;
    }
    return parse_ipv4_number(last).has_value();
}

std::optional<Ipv4> parse_ipv4(std::u32string_view input) {
    auto parts = split_on_dots(input);
    if (parts.back().empty() && parts.size() > 1) parts.pop_back();
    if (parts.size() > 4) return std::nullopt;
    std::vector<uint64_t> numbers;
    for (const auto& part : parts) {
        auto result = parse_ipv4_number(part);
        if (!result) return std::nullopt;
        numbers.push_back(result->first);
    }
    for (size_t i = 0; i + 1 < numbers.size(); i++)
        if (numbers[i] > 255) return std::nullopt;
    uint64_t limit = uint64_t{1} << (8 * (5 - numbers.size()));
    if (numbers.back() >= limit) return std::nullopt;
    uint64_t ipv4 = numbers.back();
    for (size_t i = 0; i + 1 < numbers.size(); i++) ipv4 += numbers[i] << (8 * (3 - i));
    return Ipv4{static_cast<uint32_t>(ipv4)};
}

std::optional<Ipv6> parse_ipv6(std::u32string_view input) {
    Ipv6 address{};
    int piece_index = 0;
    std::optional<int> compress;
    size_t p = 0;
    auto c = [&]() -> char32_t { return p < input.size() ? input[p] : kEof; };
    auto remaining_starts_with = [&](char32_t x) { return p + 1 < input.size() && input[p + 1] == x; };

    if (c() == ':') {
        if (!remaining_starts_with(':')) return std::nullopt;
        p += 2;
        compress = ++piece_index;
    }
    while (c() != kEof) {
        if (piece_index == 8) return std::nullopt;
        if (c() == ':') {
            if (compress) return std::nullopt;
            p++;
            compress = ++piece_index;
            continue;
        }
        unsigned value = 0;
        int length = 0;
        while (length < 4 && is_ascii_hex_digit(c())) {
            value = value * 0x10 + hex_value(c());
            p++;
            length++;
        }
        if (c() == '.') {
            // An IPv4 address in the last two pieces, as in ::ffff:1.2.3.4.
            if (length == 0) return std::nullopt;
            p -= length;
            if (piece_index > 6) return std::nullopt;
            int numbers_seen = 0;
            while (c() != kEof) {
                std::optional<unsigned> ipv4_piece;
                if (numbers_seen > 0) {
                    if (c() == '.' && numbers_seen < 4)
                        p++;
                    else
                        return std::nullopt;
                }
                if (!is_ascii_digit(c())) return std::nullopt;
                while (is_ascii_digit(c())) {
                    unsigned number = c() - '0';
                    if (!ipv4_piece)
                        ipv4_piece = number;
                    else if (*ipv4_piece == 0)
                        return std::nullopt;
                    else
                        ipv4_piece = *ipv4_piece * 10 + number;
                    if (*ipv4_piece > 255) return std::nullopt;
                    p++;
                }
                address.pieces[piece_index] = address.pieces[piece_index] * 0x100 + *ipv4_piece;
                numbers_seen++;
                if (numbers_seen == 2 || numbers_seen == 4) piece_index++;
            }
            if (numbers_seen != 4) return std::nullopt;
            break;
        } else if (c() == ':') {
            p++;
            if (c() == kEof) return std::nullopt;
        } else if (c() != kEof) {
            return std::nullopt;
        }
        address.pieces[piece_index] = value;
        piece_index++;
    }
    if (compress) {
        int swaps = piece_index - *compress;
        piece_index = 7;
        while (piece_index != 0 && swaps > 0) {
            std::swap(address.pieces[piece_index], address.pieces[*compress + swaps - 1]);
            piece_index--;
            swaps--;
        }
    } else if (piece_index != 8) {
        return std::nullopt;
    }
    return address;
}

std::optional<Host> parse_host(std::u32string_view input, bool is_opaque) {
    if (!input.empty() && input[0] == '[') {
        if (input.back() != ']') return std::nullopt;
        auto address = parse_ipv6(input.substr(1, input.size() - 2));
        if (!address) return std::nullopt;
        return *address;
    }
    if (is_opaque) {
        std::string text;
        for (char32_t c : input) {
            if (is_forbidden_host_code_point(c)) return std::nullopt;
            percent_encode(text, c, in_c0_control_set);
        }
        if (text.empty()) return EmptyHost{};
        return OpaqueHost{text};
    }
    std::u32string domain = util::utf8_decode(percent_decode(util::utf8_encode(input)));
    // The spec's domain parser runs Unicode's IDNA here (UTS 46); without
    // it, only ASCII domains parse.
    std::string ascii;
    for (char32_t c : domain) {
        if (c > 0x7F) return std::nullopt;
        ascii += static_cast<char>(ascii_lower(c));
    }
    if (ascii.empty()) return std::nullopt;
    for (char c : ascii)
        if (is_forbidden_domain_code_point(static_cast<unsigned char>(c))) return std::nullopt;
    if (ends_in_a_number(util::widen(ascii))) {
        auto address = parse_ipv4(util::widen(ascii));
        if (!address) return std::nullopt;
        return *address;
    }
    return Domain{ascii};
}

enum class State {
    SchemeStart,
    Scheme,
    NoScheme,
    SpecialRelativeOrAuthority,
    PathOrAuthority,
    Relative,
    RelativeSlash,
    SpecialAuthoritySlashes,
    SpecialAuthorityIgnoreSlashes,
    Authority,
    Host,
    Port,
    PathStart,
    Path,
    OpaquePath,
    Query,
    Fragment,
};

bool is_c0_control_or_space(char32_t c) { return c <= 0x20; }

void shorten_path(Url& url) {
    auto& segments = std::get<std::vector<std::string>>(url.path);
    if (!segments.empty()) segments.pop_back();
}

}  // namespace

bool Url::is_special() const { return is_special_scheme(scheme); }

std::optional<uint16_t> Url::port_or_default() const {
    return port ? port : default_port(scheme);
}

std::optional<Url> parse_url(std::u32string_view raw, const Url* base) {
    Url url;

    // Trim C0 controls and spaces, and drop every tab and newline.
    size_t start = 0, end = raw.size();
    while (start < end && is_c0_control_or_space(raw[start])) start++;
    while (end > start && is_c0_control_or_space(raw[end - 1])) end--;
    std::u32string input;
    for (char32_t c : raw.substr(start, end - start))
        if (c != '\t' && c != '\n' && c != '\r') input += c;

    State state = State::SchemeStart;
    std::u32string buffer;
    std::string path_buffer;  // the path state's buffer, already encoded
    bool at_sign_seen = false, inside_brackets = false, password_token_seen = false;

    const ptrdiff_t n = input.size();
    ptrdiff_t p = 0;
    auto remaining_starts_with = [&](std::u32string_view s) {
        return std::u32string_view(input).substr(p + 1).starts_with(s);
    };

    for (;;) {
        const char32_t c = p < n ? input[p] : kEof;
        switch (state) {
        case State::SchemeStart:
            if (is_ascii_alpha(c)) {
                buffer += ascii_lower(c);
                state = State::Scheme;
            } else {
                state = State::NoScheme;
                p--;
            }
            break;

        case State::Scheme:
            if (is_ascii_alphanumeric(c) || c == '+' || c == '-' || c == '.') {
                buffer += ascii_lower(c);
            } else if (c == ':') {
                url.scheme = util::narrow(buffer);
                buffer.clear();
                if (url.scheme == "file") return std::nullopt;
                if (url.is_special() && base && base->scheme == url.scheme) {
                    state = State::SpecialRelativeOrAuthority;
                } else if (url.is_special()) {
                    state = State::SpecialAuthoritySlashes;
                } else if (remaining_starts_with(U"/")) {
                    state = State::PathOrAuthority;
                    p++;
                } else {
                    url.path = std::string{};
                    state = State::OpaquePath;
                }
            } else {
                buffer.clear();
                state = State::NoScheme;
                p = -1;  // start over from the first code point
            }
            break;

        case State::NoScheme:
            if (!base || (base->has_opaque_path() && c != '#')) return std::nullopt;
            if (base->has_opaque_path() && c == '#') {
                url.scheme = base->scheme;
                url.path = base->path;
                url.query = base->query;
                url.fragment = "";
                state = State::Fragment;
            } else if (base->scheme != "file") {
                state = State::Relative;
                p--;
            } else {
                return std::nullopt;
            }
            break;

        case State::SpecialRelativeOrAuthority:
            if (c == '/' && remaining_starts_with(U"/")) {
                state = State::SpecialAuthorityIgnoreSlashes;
                p++;
            } else {
                state = State::Relative;
                p--;
            }
            break;

        case State::PathOrAuthority:
            if (c == '/') {
                state = State::Authority;
            } else {
                state = State::Path;
                p--;
            }
            break;

        case State::Relative:
            url.scheme = base->scheme;
            if (c == '/') {
                state = State::RelativeSlash;
            } else if (url.is_special() && c == '\\') {
                state = State::RelativeSlash;
            } else {
                url.username = base->username;
                url.password = base->password;
                url.host = base->host;
                url.port = base->port;
                url.path = base->path;
                url.query = base->query;
                if (c == '?') {
                    url.query = "";
                    state = State::Query;
                } else if (c == '#') {
                    url.fragment = "";
                    state = State::Fragment;
                } else if (c != kEof) {
                    url.query.reset();
                    shorten_path(url);
                    state = State::Path;
                    p--;
                }
            }
            break;

        case State::RelativeSlash:
            if (url.is_special() && (c == '/' || c == '\\')) {
                state = State::SpecialAuthorityIgnoreSlashes;
            } else if (c == '/') {
                state = State::Authority;
            } else {
                url.username = base->username;
                url.password = base->password;
                url.host = base->host;
                url.port = base->port;
                state = State::Path;
                p--;
            }
            break;

        case State::SpecialAuthoritySlashes:
            if (c == '/' && remaining_starts_with(U"/")) {
                state = State::SpecialAuthorityIgnoreSlashes;
                p++;
            } else {
                state = State::SpecialAuthorityIgnoreSlashes;
                p--;
            }
            break;

        case State::SpecialAuthorityIgnoreSlashes:
            if (c != '/' && c != '\\') {
                state = State::Authority;
                p--;
            }
            break;

        case State::Authority:
            if (c == '@') {
                if (at_sign_seen) buffer.insert(0, U"%40");
                at_sign_seen = true;
                for (char32_t code_point : buffer) {
                    if (code_point == ':' && !password_token_seen) {
                        password_token_seen = true;
                        continue;
                    }
                    percent_encode(password_token_seen ? url.password : url.username,
                                   code_point, in_userinfo_set);
                }
                buffer.clear();
            } else if (c == kEof || c == '/' || c == '?' || c == '#' ||
                       (url.is_special() && c == '\\')) {
                if (at_sign_seen && buffer.empty()) return std::nullopt;
                // Back to the start of the host, to read it again in the
                // host state.
                p -= buffer.size() + 1;
                buffer.clear();
                state = State::Host;
            } else {
                buffer += c;
            }
            break;

        case State::Host:
            if (c == ':' && !inside_brackets) {
                if (buffer.empty()) return std::nullopt;
                auto host = parse_host(buffer, !url.is_special());
                if (!host) return std::nullopt;
                url.host = *host;
                buffer.clear();
                state = State::Port;
            } else if (c == kEof || c == '/' || c == '?' || c == '#' ||
                       (url.is_special() && c == '\\')) {
                p--;
                if (url.is_special() && buffer.empty()) return std::nullopt;
                auto host = parse_host(buffer, !url.is_special());
                if (!host) return std::nullopt;
                url.host = *host;
                buffer.clear();
                state = State::PathStart;
            } else {
                if (c == '[') inside_brackets = true;
                if (c == ']') inside_brackets = false;
                buffer += c;
            }
            break;

        case State::Port:
            if (is_ascii_digit(c)) {
                buffer += c;
            } else if (c == kEof || c == '/' || c == '?' || c == '#' ||
                       (url.is_special() && c == '\\')) {
                if (!buffer.empty()) {
                    uint32_t port = 0;
                    for (char32_t digit : buffer) {
                        port = port * 10 + (digit - '0');
                        if (port > 65535) return std::nullopt;
                    }
                    if (port == default_port(url.scheme))
                        url.port.reset();
                    else
                        url.port = static_cast<uint16_t>(port);
                    buffer.clear();
                }
                state = State::PathStart;
                p--;
            } else {
                return std::nullopt;
            }
            break;

        case State::PathStart:
            if (url.is_special()) {
                state = State::Path;
                if (c != '/' && c != '\\') p--;
            } else if (c == '?') {
                url.query = "";
                state = State::Query;
            } else if (c == '#') {
                url.fragment = "";
                state = State::Fragment;
            } else if (c != kEof) {
                state = State::Path;
                if (c != '/') p--;
            }
            break;

        case State::Path: {
            bool slash = c == '/' || (url.is_special() && c == '\\');
            if (c == kEof || slash || c == '?' || c == '#') {
                auto& segments = std::get<std::vector<std::string>>(url.path);
                if (is_double_dot(path_buffer)) {
                    shorten_path(url);
                    if (!slash) segments.emplace_back();
                } else if (is_single_dot(path_buffer) && !slash) {
                    segments.emplace_back();
                } else if (!is_single_dot(path_buffer)) {
                    segments.push_back(path_buffer);
                }
                path_buffer.clear();
                if (c == '?') {
                    url.query = "";
                    state = State::Query;
                }
                if (c == '#') {
                    url.fragment = "";
                    state = State::Fragment;
                }
            } else {
                percent_encode(path_buffer, c, in_path_set);
            }
            break;
        }

        case State::OpaquePath: {
            auto& path = std::get<std::string>(url.path);
            if (c == '?') {
                url.query = "";
                state = State::Query;
            } else if (c == '#') {
                url.fragment = "";
                state = State::Fragment;
            } else if (c == ' ') {
                if (remaining_starts_with(U"?") || remaining_starts_with(U"#"))
                    path += "%20";
                else
                    path += ' ';
            } else if (c != kEof) {
                percent_encode(path, c, in_c0_control_set);
            }
            break;
        }

        case State::Query:
            if (c == '#' || c == kEof) {
                EncodeSet set = url.is_special() ? in_special_query_set : in_query_set;
                for (char32_t code_point : buffer) percent_encode(*url.query, code_point, set);
                buffer.clear();
                if (c == '#') {
                    url.fragment = "";
                    state = State::Fragment;
                }
            } else {
                buffer += c;
            }
            break;

        case State::Fragment:
            if (c != kEof) percent_encode(*url.fragment, c, in_fragment_set);
            break;
        }

        if (p >= n) break;
        p++;
    }
    return url;
}

std::string serialise_host(const Host& host) {
    if (auto* domain = std::get_if<Domain>(&host)) return domain->name;
    if (auto* opaque = std::get_if<OpaqueHost>(&host)) return opaque->text;
    if (std::holds_alternative<EmptyHost>(host)) return "";
    if (auto* ipv4 = std::get_if<Ipv4>(&host)) {
        uint32_t a = ipv4->address;
        return std::to_string(a >> 24) + "." + std::to_string((a >> 16) & 0xFF) + "." +
               std::to_string((a >> 8) & 0xFF) + "." + std::to_string(a & 0xFF);
    }
    const auto& pieces = std::get<Ipv6>(host).pieces;
    // The first longest run of two or more zero pieces becomes "::".
    int compress = -1, longest = 1;
    for (int i = 0; i < 8;) {
        if (pieces[i] != 0) {
            i++;
            continue;
        }
        int j = i;
        while (j < 8 && pieces[j] == 0) j++;
        if (j - i > longest) {
            compress = i;
            longest = j - i;
        }
        i = j;
    }
    static const char hex[] = "0123456789abcdef";
    std::string out = "[";
    bool ignore0 = false;
    for (int i = 0; i < 8; i++) {
        if (ignore0 && pieces[i] == 0) continue;
        ignore0 = false;
        if (compress == i) {
            out += i == 0 ? "::" : ":";
            ignore0 = true;
            continue;
        }
        std::string digits;
        for (unsigned v = pieces[i]; v || digits.empty(); v >>= 4) digits.insert(0, 1, hex[v & 0xF]);
        out += digits;
        if (i != 7) out += ':';
    }
    return out + "]";
}

std::string Url::serialise_path() const {
    if (auto* opaque = std::get_if<std::string>(&path)) return *opaque;
    std::string out;
    for (const auto& segment : std::get<std::vector<std::string>>(path)) out += "/" + segment;
    return out;
}

std::string Url::serialise(bool exclude_fragment) const {
    std::string out = scheme + ":";
    if (host) {
        out += "//";
        if (!username.empty() || !password.empty()) {
            out += username;
            if (!password.empty()) out += ":" + password;
            out += "@";
        }
        out += serialise_host(*host);
        if (port) out += ":" + std::to_string(*port);
    }
    const auto* segments = std::get_if<std::vector<std::string>>(&path);
    if (!host && segments && segments->size() > 1 && (*segments)[0].empty()) out += "/.";
    out += serialise_path();
    if (query) out += "?" + *query;
    if (!exclude_fragment && fragment) out += "#" + *fragment;
    return out;
}

}  // namespace net
