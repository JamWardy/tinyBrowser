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

struct Request {
    std::string method = "GET";
    Url url;
    // Besides Host, Accept, User-Agent and Connection, which are always
    // sent, and Content-Length, sent with a body.
    std::vector<Header> headers;
    std::optional<std::string> body;
};

// Sends the request, following redirects as DESIGN.md says. Throws
// NetworkError.
Response fetch(Request request);
Response fetch(const Url& url);

// An origin's serialisation, as the Origin header carries it:
// "http://localhost:8080".
std::string serialise_origin(const Url& url);

}  // namespace net
