#include "net/fetch.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <optional>

#include "util/utf8.h"

namespace net {

namespace {

using Clock = std::chrono::steady_clock;

char lower(char c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lower(c);
    return out;
}

bool iequals(std::string_view a, std::string_view b) { return a.size() == b.size() && lowered(a) == lowered(b); }

bool is_http_whitespace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool is_tab_or_space(char c) { return c == ' ' || c == '\t'; }

bool is_token_char(char c) {
    static const std::string_view extra = "!#$%&'*+-.^_`|~";
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || extra.find(c) != extra.npos;
}

bool is_token(std::string_view s) { return !s.empty() && std::all_of(s.begin(), s.end(), is_token_char); }

bool is_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string_view trim(std::string_view s, bool (*ws)(char)) {
    while (!s.empty() && ws(s.front())) s.remove_prefix(1);
    while (!s.empty() && ws(s.back())) s.remove_suffix(1);
    return s;
}

// Fetch's "get": the values of each header with the name, joined.
std::optional<std::string> get(const std::vector<Header>& headers, std::string_view name) {
    std::optional<std::string> out;
    for (const Header& h : headers)
        if (iequals(h.name, name)) out = out ? *out + ", " + h.value : h.value;
    return out;
}

// Fetch's "extract header list values" for a comma-separated list of
// tokens, such as Access-Control-Allow-Methods: nullopt if there's no
// such header, and failed set if one doesn't parse.
std::optional<std::vector<std::string>> token_list(const std::vector<Header>& headers, std::string_view name,
                                                   bool& failed) {
    std::optional<std::vector<std::string>> out;
    for (const Header& h : headers) {
        if (!iequals(h.name, name)) continue;
        if (!out) out.emplace();
        std::string_view rest = h.value;
        for (;;) {
            size_t comma = rest.find(',');
            std::string_view item = trim(rest.substr(0, comma), is_tab_or_space);
            // A list may have empty items; RFC 9110 says to ignore them.
            if (!item.empty()) {
                if (!is_token(item)) failed = true;
                out->push_back(std::string(item));
            }
            if (comma == std::string_view::npos) break;
            rest.remove_prefix(comma + 1);
        }
    }
    return out;
}

bool contains(const std::vector<std::string>& list, std::string_view item) {
    return std::find(list.begin(), list.end(), item) != list.end();
}

bool contains_ignoring_case(const std::vector<std::string>& list, std::string_view item) {
    return std::any_of(list.begin(), list.end(), [&](const std::string& s) { return iequals(s, item); });
}

bool is_cors_unsafe_request_header_byte(unsigned char c) {
    return (c < 0x20 && c != 0x09) || std::string_view("\"():<>?@[\\]{}\x7f").find(c) != std::string_view::npos;
}

// Parsing a MIME type, as far as its essence: "type/subtype",
// lowercased, or nullopt if it isn't one.
std::optional<std::string> mime_essence(std::string_view value) {
    value = trim(value, is_http_whitespace);
    size_t slash = value.find('/');
    if (slash == value.npos) return std::nullopt;
    std::string_view type = value.substr(0, slash);
    std::string_view subtype = value.substr(slash + 1);
    subtype = trim(subtype.substr(0, subtype.find(';')), is_http_whitespace);
    if (!is_token(type) || !is_token(subtype)) return std::nullopt;
    return lowered(type) + "/" + lowered(subtype);
}

// Fetch's "parse a single range header value", for a range with a
// start: "bytes=10-" or "bytes=10-20".
bool is_range_with_start(std::string_view value) {
    auto skip = [&] {
        while (!value.empty() && is_tab_or_space(value.front())) value.remove_prefix(1);
    };
    auto digits = [&] {
        size_t n = 0;
        while (n < value.size() && value[n] >= '0' && value[n] <= '9') n++;
        std::string_view d = value.substr(0, n);
        value.remove_prefix(n);
        return d;
    };
    if (!iequals(value.substr(0, 5), "bytes")) return false;
    value.remove_prefix(5);
    skip();
    if (value.empty() || value.front() != '=') return false;
    value.remove_prefix(1);
    skip();
    std::string_view start = digits();
    skip();
    if (value.empty() || value.front() != '-') return false;
    value.remove_prefix(1);
    skip();
    std::string_view end = digits();
    skip();
    if (!value.empty() || start.empty()) return false;
    if (end.empty()) return true;
    // start <= end, compared as numbers of any length.
    while (start.size() > 1 && start.front() == '0') start.remove_prefix(1);
    while (end.size() > 1 && end.front() == '0') end.remove_prefix(1);
    return start.size() != end.size() ? start.size() < end.size() : start <= end;
}

bool is_cors_safelisted_request_header(std::string_view name, std::string_view value) {
    if (value.size() > 128) return false;
    std::string n = lowered(name);
    auto any_unsafe = [&] { return std::any_of(value.begin(), value.end(), is_cors_unsafe_request_header_byte); };
    if (n == "accept") return !any_unsafe();
    if (n == "accept-language" || n == "content-language")
        return std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   std::string_view(" *,-.;=").find(c) != std::string_view::npos;
        });
    if (n == "content-type") {
        if (any_unsafe()) return false;
        auto essence = mime_essence(value);
        return essence && (*essence == "application/x-www-form-urlencoded" || *essence == "multipart/form-data" ||
                           *essence == "text/plain");
    }
    if (n == "range") return is_range_with_start(value);
    return false;
}

// The CORS-unsafe request-header names: lowercased and sorted.
std::vector<std::string> cors_unsafe_request_header_names(const std::vector<Header>& headers) {
    std::vector<std::string> unsafe, potentially_unsafe;
    size_t safelist_value_size = 0;
    for (const Header& h : headers) {
        if (!is_cors_safelisted_request_header(h.name, h.value)) {
            unsafe.push_back(lowered(h.name));
        } else {
            potentially_unsafe.push_back(lowered(h.name));
            safelist_value_size += h.value.size();
        }
    }
    if (safelist_value_size > 1024) unsafe.insert(unsafe.end(), potentially_unsafe.begin(), potentially_unsafe.end());
    std::sort(unsafe.begin(), unsafe.end());
    unsafe.erase(std::unique(unsafe.begin(), unsafe.end()), unsafe.end());
    return unsafe;
}

bool same_origin(const std::string& a, const std::string& b) { return a != "null" && a == b; }

bool has_credentials(const Url& url) { return !url.username.empty() || !url.password.empty(); }

// As Chrome's EncodeHint: printable ASCII as it is, else \uXXXX.
std::string hint(std::string_view value) {
    std::string out;
    for (unsigned char c : value) {
        if (c >= 0x20 && c < 0x7f) {
            out += static_cast<char>(c);
        } else {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04X", c);
            out += buf;
        }
    }
    return out;
}

// ---- The CORS-preflight cache (Fetch 4.9) ----

struct CacheEntry {
    std::string origin;  // byte-serialised
    std::string url;
    Clock::time_point expires;
    bool credentials;
    std::optional<std::string> method, header_name;
};

std::vector<CacheEntry>& preflight_cache() {
    static auto* cache = new std::vector<CacheEntry>;
    return *cache;
}

bool entry_matches(const CacheEntry& e, const std::string& origin, const std::string& url, Credentials credentials) {
    return e.origin == origin && e.url == url && Clock::now() < e.expires &&
           (e.credentials || credentials != Credentials::Include);
}

bool method_cached(const std::string& origin, const std::string& url, Credentials credentials, std::string_view method) {
    return std::any_of(preflight_cache().begin(), preflight_cache().end(), [&](const CacheEntry& e) {
        return entry_matches(e, origin, url, credentials) && e.method && (*e.method == method || *e.method == "*");
    });
}

bool header_cached(const std::string& origin, const std::string& url, Credentials credentials, std::string_view name) {
    return std::any_of(preflight_cache().begin(), preflight_cache().end(), [&](const CacheEntry& e) {
        return entry_matches(e, origin, url, credentials) && e.header_name &&
               (iequals(*e.header_name, name) || (*e.header_name == "*" && !iequals(name, "Authorization")));
    });
}

void clear_cache_entries(const std::string& origin, const std::string& url) {
    std::erase_if(preflight_cache(), [&](const CacheEntry& e) { return e.origin == origin && e.url == url; });
}

void cache_preflight(const std::string& origin, const std::string& url, Credentials credentials, long max_age,
                     const std::vector<std::string>& methods, const std::vector<std::string>& header_names) {
    auto expires = Clock::now() + std::chrono::seconds(max_age);
    bool include = credentials == Credentials::Include;
    std::erase_if(preflight_cache(), [](const CacheEntry& e) { return Clock::now() >= e.expires; });
    auto same_name = [](const std::optional<std::string>& a, const std::optional<std::string>& b) {
        return a ? b && iequals(*a, *b) : !b;
    };
    auto store = [&](std::optional<std::string> method, std::optional<std::string> header_name) {
        for (CacheEntry& e : preflight_cache()) {
            if (entry_matches(e, origin, url, credentials) && e.method == method &&
                same_name(e.header_name, header_name)) {
                e.expires = expires;
                return;
            }
        }
        preflight_cache().push_back({origin, url, expires, include, method, header_name});
    };
    for (const std::string& m : methods) store(m, std::nullopt);
    for (const std::string& h : header_names) store(std::nullopt, h);
}

// ---- Checks ----

// The CORS check (Fetch 4.10), with Chrome's wording for each failure,
// in Chrome's order: nullopt if it passes.
std::optional<std::string> cors_check(const Request& request, const std::string& origin, const Response& response) {
    auto allow_origin = get(response.headers, "Access-Control-Allow-Origin");
    bool include = request.credentials == Credentials::Include;
    std::string fix = request.destination == Destination::Fetch ? " Have the server send the header with a valid value." : "";
    if (allow_origin == "*") {
        if (!include) return std::nullopt;
        return "The value of the 'Access-Control-Allow-Origin' header in the response must not be the wildcard '*' "
               "when the request's credentials mode is 'include'.";
    }
    if (!allow_origin) return "No 'Access-Control-Allow-Origin' header is present on the requested resource.";
    if (*allow_origin != origin) {
        if (allow_origin->find_first_of(" ,") != std::string::npos)
            return "The 'Access-Control-Allow-Origin' header contains multiple values '" + hint(*allow_origin) +
                   "', but only one is allowed." + fix;
        if (*allow_origin != "null" && !parse_url(util::widen(*allow_origin)))
            return "The 'Access-Control-Allow-Origin' header contains the invalid value '" + hint(*allow_origin) + "'." +
                   fix;
        return "The 'Access-Control-Allow-Origin' header has a value '" + hint(*allow_origin) +
               "' that is not equal to the supplied origin." + fix;
    }
    if (!include) return std::nullopt;
    auto allow_credentials = get(response.headers, "Access-Control-Allow-Credentials");
    if (allow_credentials == "true") return std::nullopt;
    return "The value of the 'Access-Control-Allow-Credentials' header in the response is '" +
           hint(allow_credentials.value_or("")) + "' which must be 'true' when the request's credentials mode is 'include'.";
}

const char* kPreflightFailed = "Response to preflight request doesn't pass access control check: ";

// The CORS-preflight fetch (Fetch 4.8): nullopt if the server allows
// the request, which is then cached.
std::optional<std::string> preflight(const Request& request, const Url& url, const std::string& origin) {
    std::vector<std::string> unsafe = cors_unsafe_request_header_names(request.headers);
    Request p;
    p.method = "OPTIONS";
    p.url = url;
    p.headers.push_back({"Accept", "*/*"});
    p.headers.push_back({"Access-Control-Request-Method", request.method});
    if (!unsafe.empty()) {
        std::string value;
        for (const std::string& name : unsafe) value += (value.empty() ? "" : ",") + name;
        p.headers.push_back({"Access-Control-Request-Headers", value});
    }
    p.headers.push_back({"Origin", origin});
    Response response = http_network_fetch(p);

    if (auto failure = cors_check(request, origin, response)) return kPreflightFailed + *failure;
    if (response.status < 200 || response.status > 299) {
        if (response.status >= 300 && response.status <= 399)
            return std::string(kPreflightFailed) + "Redirect is not allowed for a preflight request.";
        return std::string(kPreflightFailed) + "It does not have HTTP ok status.";
    }
    bool failed = false;
    auto methods = token_list(response.headers, "Access-Control-Allow-Methods", failed);
    if (failed) return "Cannot parse Access-Control-Allow-Methods response header field in preflight response.";
    auto header_names = token_list(response.headers, "Access-Control-Allow-Headers", failed);
    if (failed) return "Cannot parse Access-Control-Allow-Headers response header field in preflight response.";
    std::vector<std::string> allowed_methods = methods.value_or(std::vector<std::string>{});
    std::vector<std::string> allowed_headers = header_names.value_or(std::vector<std::string>{});
    bool include = request.credentials == Credentials::Include;

    if (!contains(allowed_methods, request.method) && !is_cors_safelisted_method(request.method) &&
        (include || !contains(allowed_methods, "*")))
        return "Method " + hint(request.method) + " is not allowed by Access-Control-Allow-Methods in preflight response.";
    for (const Header& h : request.headers)
        if (iequals(h.name, "Authorization") && !contains_ignoring_case(allowed_headers, h.name))
            return "Request header field " + hint(lowered(h.name)) +
                   " is not allowed by Access-Control-Allow-Headers in preflight response.";
    for (const std::string& name : unsafe)
        if (!contains_ignoring_case(allowed_headers, name) && (include || !contains(allowed_headers, "*")))
            return "Request header field " + hint(name) +
                   " is not allowed by Access-Control-Allow-Headers in preflight response.";

    // Access-Control-Max-Age: 5 seconds if it's missing or doesn't
    // parse, and at most Chrome's 2 hours.
    long max_age = 5;
    std::optional<std::string> age;
    int ages = 0;
    for (const Header& h : response.headers)
        if (iequals(h.name, "Access-Control-Max-Age")) {
            age = std::string(trim(h.value, is_tab_or_space));
            ages++;
        }
    if (ages == 1 && is_digits(*age)) max_age = age->size() > 6 ? 7200 : std::min(std::stol(*age), 7200L);
    cache_preflight(origin, url.serialise(), request.credentials, max_age, allowed_methods, allowed_headers);
    return std::nullopt;
}

// What `Accept` says when the request doesn't, by destination.
const char* default_accept(Destination destination) {
    switch (destination) {
    case Destination::Document: return "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
    case Destination::Style: return "text/css,*/*;q=0.1";
    case Destination::Image: return "image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5";
    default: return "*/*";
    }
}

std::string resource_kind(Destination destination) {
    switch (destination) {
    case Destination::Script: return "script";
    case Destination::Style: return "CSS stylesheet";
    case Destination::Image: return "image";
    case Destination::Font: return "font";
    default: return "fetch";
    }
}

[[noreturn]] void blocked(const Request& request, const Url& first, const Url& last, const std::string& origin,
                          const std::string& reason) {
    std::string message = "Access to " + resource_kind(request.destination) + " at '" + last.serialise() + "' ";
    if (first.serialise() != last.serialise()) message += "(redirected from '" + first.serialise() + "') ";
    throw CorsError(message + "from origin '" + origin + "' has been blocked by CORS policy: " + reason);
}

// Fetch's scheme fetch for blob: (4.3): GET only, the blob's bytes with
// their length and type. tinybrowser sends no Range, so there's no
// partial reply.
Response blob_scheme_fetch(const Request& request, const Url& url, const BlobStore& blobs) {
    if (request.method != "GET") throw NetworkError("a blob: URL can only be fetched with GET");
    auto blob = blobs.resolve_url(url, request.mode == Mode::Navigate ? std::nullopt : request.origin);
    if (!blob) throw NetworkError("no blob at " + url.serialise());
    Response response;
    response.status = 200;
    response.reason = "OK";
    response.headers = {{"Content-Length", std::to_string(blob->bytes->size())}, {"Content-Type", blob->type}};
    response.body = *blob->bytes;
    return response;
}

// The body with each blob's bytes in its place.
Body resolve_blobs(const Body& body, const BlobStore& blobs) {
    Body out;
    for (const BodyElement& e : body) {
        if (auto* b = std::get_if<BodyBlob>(&e)) {
            auto blob = blobs.blob(b->uuid);
            if (!blob) throw NetworkError("the request's body names a blob that's gone");
            out.push_back(BodyBytes{*blob->bytes});
        } else {
            out.push_back(e);
        }
    }
    return out;
}

bool is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

}  // namespace

// ---- Main fetch (Fetch 4.1), with HTTP fetch and HTTP-redirect fetch ----

Response fetch(Request request, const BlobStore& blobs) {
    if (request.body) request.body = resolve_blobs(*request.body, blobs);
    enum class Tainting { Basic, Cors, Opaque } tainting = Tainting::Basic;
    std::vector<Url> urls{request.url};
    // Fetch's redirect-taint: once a redirect has left the request's
    // origin for another, its Origin header says "null".
    bool tainted = false;
    for (;;) {
        const Url& current = urls.back();
        std::string origin = request.origin && !tainted ? *request.origin : "null";
        std::string current_origin = serialise_origin(current);
        bool same = request.origin && same_origin(*request.origin, current_origin);
        // Fetch's branch for a request that may need a preflight, whose
        // failure clears what the cache holds for it.
        bool preflight_branch = false;

        if (request.mode == Mode::Navigate || (same && tainting == Tainting::Basic)) {
            tainting = Tainting::Basic;
        } else if (request.mode == Mode::SameOrigin) {
            blocked(request, urls.front(), current, origin, "Cross origin requests are not allowed by request mode.");
        } else if (request.mode == Mode::NoCors) {
            tainting = Tainting::Opaque;
        } else {
            // Only HTTP(S) can be fetched across origins with CORS.
            if (current.scheme != "http" && current.scheme != "https")
                throw NetworkError("a cross-origin " + current.scheme + ": URL can't be fetched with CORS");
            tainting = Tainting::Cors;
            std::string url = current.serialise();
            std::vector<std::string> unsafe = cors_unsafe_request_header_names(request.headers);
            preflight_branch =
                request.unsafe_request && (!is_cors_safelisted_method(request.method) || !unsafe.empty());
            bool needs_preflight =
                preflight_branch &&
                ((!method_cached(origin, url, request.credentials, request.method) &&
                  !is_cors_safelisted_method(request.method)) ||
                 std::any_of(unsafe.begin(), unsafe.end(), [&](const std::string& name) {
                     return !header_cached(origin, url, request.credentials, name);
                 }));
            if (needs_preflight)
                if (auto failure = preflight(request, current, origin)) {
                    clear_cache_entries(origin, url);
                    blocked(request, urls.front(), current, origin, *failure);
                }
        }

        Request hop = request;
        hop.url = current;
        // Appending a request Origin header (Fetch 3.1): with a CORS
        // request, and with any other that isn't GET or HEAD.
        if (request.origin &&
            (tainting == Tainting::Cors || (request.method != "GET" && request.method != "HEAD")))
            hop.headers.push_back({"Origin", origin});
        if (!get(hop.headers, "Accept")) hop.headers.push_back({"Accept", default_accept(request.destination)});
        // Local schemes are handled here (Fetch's scheme fetch); the rest
        // go to the network.
        Response response = current.scheme == "blob" ? blob_scheme_fetch(hop, current, blobs) : http_network_fetch(hop);

        if (tainting == Tainting::Cors)
            if (auto failure = cors_check(request, origin, response)) {
                if (preflight_branch) clear_cache_entries(origin, current.serialise());
                blocked(request, urls.front(), current, origin, *failure);
            }

        auto location = response.header("Location");
        if (is_redirect(response.status) && location) {
            // Header bytes are taken one to a code point (isomorphic decoding).
            auto next = parse_url(util::widen(*location), &current);
            if (!next) throw NetworkError("a redirect to a bad URL: " + *location);
            if (!next->fragment) next->fragment = current.fragment;
            if (next->scheme != "http" && next->scheme != "https")
                throw NetworkError("a redirect to a URL that isn't HTTP: " + *location);
            if (urls.size() == 21) throw NetworkError("too many redirects");
            std::string next_origin = serialise_origin(*next);
            if (has_credentials(*next) &&
                ((request.mode == Mode::Cors && !(request.origin && same_origin(*request.origin, next_origin))) ||
                 tainting == Tainting::Cors))
                blocked(request, urls.front(), current, origin,
                        "Redirect location '" + hint(next->serialise()) +
                            "' contains a username and password, which is disallowed for cross-origin requests.");
            // These become a GET with no body and none of the headers
            // that describe one.
            if (((response.status == 301 || response.status == 302) && request.method == "POST") ||
                (response.status == 303 && request.method != "GET" && request.method != "HEAD")) {
                request.method = "GET";
                request.body.reset();
                std::erase_if(request.headers, [](const Header& h) {
                    for (const char* name : {"Content-Encoding", "Content-Language", "Content-Location", "Content-Type"})
                        if (iequals(h.name, name)) return true;
                    return false;
                });
            }
            if (next_origin != current_origin) {
                std::erase_if(request.headers, [](const Header& h) { return iequals(h.name, "Authorization"); });
                if (!(request.origin && same_origin(*request.origin, current_origin))) tainted = true;
            }
            urls.push_back(*next);
            continue;
        }

        response.url = current;
        response.redirected = urls.size() > 1;
        if (tainting == Tainting::Cors) {
            response.type = ResponseType::Cors;
            bool failed = false;
            auto names = token_list(response.headers, "Access-Control-Expose-Headers", failed);
            if (!failed && names) {
                if (request.credentials != Credentials::Include && contains(*names, "*")) {
                    for (const Header& h : response.headers)
                        if (!contains(response.exposed_headers, lowered(h.name)))
                            response.exposed_headers.push_back(lowered(h.name));
                } else {
                    for (const std::string& n : *names) response.exposed_headers.push_back(lowered(n));
                }
            }
        } else {
            response.type = tainting == Tainting::Opaque ? ResponseType::Opaque : ResponseType::Basic;
        }
        return response;
    }
}

// ---- Fetch's definitions ----

bool is_header_name(std::string_view name) { return is_token(name); }

bool is_header_value(std::string_view value) {
    if (!value.empty() && (is_tab_or_space(value.front()) || is_tab_or_space(value.back()))) return false;
    return value.find_first_of(std::string_view("\0\r\n", 3)) == std::string_view::npos;
}

std::string normalise_header_value(std::string_view value) { return std::string(trim(value, is_http_whitespace)); }

bool is_cors_safelisted_method(std::string_view method) {
    return method == "GET" || method == "HEAD" || method == "POST";
}

bool is_forbidden_method(std::string_view method) {
    return iequals(method, "CONNECT") || iequals(method, "TRACE") || iequals(method, "TRACK");
}

bool is_forbidden_request_header(std::string_view name, std::string_view value) {
    static const char* names[] = {"Accept-Charset", "Accept-Encoding", "Access-Control-Request-Headers",
                                  "Access-Control-Request-Method", "Connection", "Content-Length", "Cookie", "Cookie2",
                                  "Date", "DNT", "Expect", "Host", "Keep-Alive", "Origin", "Referer", "Set-Cookie", "TE",
                                  "Trailer", "Transfer-Encoding", "Upgrade", "Via"};
    for (const char* n : names)
        if (iequals(name, n)) return true;
    std::string n = lowered(name);
    if (n.starts_with("proxy-") || n.starts_with("sec-")) return true;
    if (n == "x-http-method" || n == "x-http-method-override" || n == "x-method-override") {
        std::string_view rest = value;
        for (;;) {
            size_t comma = rest.find(',');
            if (is_forbidden_method(trim(rest.substr(0, comma), is_http_whitespace))) return true;
            if (comma == std::string_view::npos) return false;
            rest.remove_prefix(comma + 1);
        }
    }
    return false;
}

bool is_no_cors_safelisted_request_header_name(std::string_view name) {
    std::string n = lowered(name);
    return n == "accept" || n == "accept-language" || n == "content-language" || n == "content-type";
}

bool is_no_cors_safelisted_request_header(std::string_view name, std::string_view value) {
    return is_no_cors_safelisted_request_header_name(name) && is_cors_safelisted_request_header(name, value);
}

bool is_forbidden_response_header_name(std::string_view name) {
    return iequals(name, "Set-Cookie") || iequals(name, "Set-Cookie2");
}

bool is_cors_safelisted_response_header_name(std::string_view name, const std::vector<std::string>& exposed) {
    for (const char* n : {"Cache-Control", "Content-Language", "Content-Length", "Content-Type", "Expires",
                          "Last-Modified", "Pragma"})
        if (iequals(name, n)) return true;
    return !is_forbidden_response_header_name(name) && contains_ignoring_case(exposed, name);
}

}  // namespace net
