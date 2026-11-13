#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "net/url.h"

namespace net {

// Fetch's "network error": no reply that can be used.
struct NetworkError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Header {
    std::string name;
    std::string value;
};

struct Response {
    // Where it came from, after any redirects.
    Url url;
    int status = 0;
    std::string reason;
    std::vector<Header> headers;
    std::string body;

    // The first header with this name, in any case.
    std::optional<std::string> header(std::string_view name) const;
};

// GETs url, following redirects as DESIGN.md says. Throws NetworkError.
Response fetch(const Url& url);

}  // namespace net
