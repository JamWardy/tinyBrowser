#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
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

// Fetch's response tainting: how much of a reply the page may see.
enum class ResponseType { Basic, Cors, Opaque };

struct Response {
    // Where it came from, after any redirects.
    Url url;
    bool redirected = false;
    int status = 0;
    std::string reason;
    std::vector<Header> headers;
    std::string body;
    ResponseType type = ResponseType::Basic;
    // A CORS reply's headers the page may see beyond the safelisted
    // ones, lowercased: Fetch's CORS-exposed header-name list.
    std::vector<std::string> exposed_headers;

    // The first header with this name, in any case.
    std::optional<std::string> header(std::string_view name) const;
};

// Fetch's request modes, credentials modes and destinations.
enum class Mode { Navigate, SameOrigin, NoCors, Cors };
enum class Credentials { Omit, SameOrigin, Include };
enum class Destination { Document, Style, Script, Fetch, Image, Font };

// A request body is a list of parts, as Chrome's ResourceRequestBody
// is: bytes, or a blob the browser holds, by its id.
struct BodyBytes {
    std::string data;
};
struct BodyBlob {
    std::string uuid;
};
using BodyElement = std::variant<BodyBytes, BodyBlob>;
using Body = std::vector<BodyElement>;

struct Request {
    std::string method = "GET";
    Url url;
    // Besides Host, User-Agent and Connection, which are always sent,
    // and Content-Length, sent with a body.
    std::vector<Header> headers;
    std::optional<Body> body;
    // The serialised origin of the page asking for it; none for what
    // the user asks for, such as the URL tinybrowser starts on.
    std::optional<std::string> origin;
    Destination destination = Destination::Document;
    Mode mode = Mode::Navigate;
    Credentials credentials = Credentials::SameOrigin;
    // Fetch's unsafe-request flag, set by fetch(): such a CORS request
    // with an unsafe method or header is preflighted.
    bool unsafe_request = false;
};

// A body of bytes only, in one piece.
std::string body_bytes(const Body& body);

// Sends one request and reads its reply, following no redirects:
// Fetch's HTTP-network fetch; its body must be bytes only. Throws
// NetworkError.
Response http_network_fetch(const Request& request);

// An origin's serialisation, as the Origin header carries it:
// "http://localhost:8080", or "null" for an opaque origin.
std::string serialise_origin(const Url& url);

}  // namespace net
