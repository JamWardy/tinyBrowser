#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace net {

// Lowercase ASCII, percent-decoded.
struct Domain {
    std::string name;
};
struct Ipv4 {
    uint32_t address;
};
struct Ipv6 {
    std::array<uint16_t, 8> pieces;
};
// A host in a URL whose scheme isn't special, kept as written but
// percent-encoded.
struct OpaqueHost {
    std::string text;
};
// As in "foo://" or "file:///".
struct EmptyHost {};

using Host = std::variant<Domain, Ipv4, Ipv6, OpaqueHost, EmptyHost>;

// Segments for most URLs; one opaque string for ones such as "mailto:x".
using UrlPath = std::variant<std::vector<std::string>, std::string>;

// A parsed URL, as the URL spec's URL record. Every string is ASCII,
// already percent-encoded.
struct Url {
    std::string scheme;
    std::string username;
    std::string password;
    std::optional<Host> host;
    // Null when it's the scheme's default.
    std::optional<uint16_t> port;
    UrlPath path = std::vector<std::string>{};
    std::optional<std::string> query;
    std::optional<std::string> fragment;

    bool is_special() const;
    bool has_opaque_path() const { return std::holds_alternative<std::string>(path); }
    // The port to connect to: the URL's, or the scheme's default.
    std::optional<uint16_t> port_or_default() const;

    std::string serialise(bool exclude_fragment = false) const;
    std::string serialise_path() const;
};

// The URL spec's basic URL parser. Fails on file: URLs and non-ASCII
// domains, as DESIGN.md says.
std::optional<Url> parse_url(std::u32string_view input, const Url* base = nullptr);

std::string serialise_host(const Host& host);

}  // namespace net
