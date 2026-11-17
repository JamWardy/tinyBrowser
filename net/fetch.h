#pragma once

// WHATWG Fetch's main fetch: what a request may do across origins,
// CORS and its preflights, and redirects, in front of the HTTP client.

#include <string>
#include <string_view>
#include <vector>

#include "net/http.h"

namespace net {

// A request blocked by CORS, with Chrome's console message.
struct CorsError : NetworkError {
    using NetworkError::NetworkError;
};

// Fetches the request as its mode says, following redirects. Throws
// NetworkError, or CorsError.
Response fetch(Request request);

// ---- Fetch's definitions, which fetch() and Headers need too ----

bool is_header_name(std::string_view name);
// A header value once normalised: no NUL, CR or LF, and no leading or
// trailing tabs and spaces.
bool is_header_value(std::string_view value);
// Strips leading and trailing HTTP whitespace.
std::string normalise_header_value(std::string_view value);
bool is_cors_safelisted_method(std::string_view method);
bool is_forbidden_method(std::string_view method);
bool is_forbidden_request_header(std::string_view name, std::string_view value);
bool is_no_cors_safelisted_request_header_name(std::string_view name);
bool is_no_cors_safelisted_request_header(std::string_view name, std::string_view value);
bool is_forbidden_response_header_name(std::string_view name);
// Whether a page may see a CORS reply's header, given its
// Access-Control-Expose-Headers names.
bool is_cors_safelisted_response_header_name(std::string_view name, const std::vector<std::string>& exposed);

}  // namespace net
