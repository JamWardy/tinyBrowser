#include "net/http.h"

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "util/utf8.h"

namespace net {

namespace {

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

// Optional whitespace, in RFC 9110's terms: spaces and tabs.
std::string_view trim_ows(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

std::vector<std::string_view> split_commas(std::string_view s) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    for (;;) {
        size_t comma = s.find(',', start);
        parts.push_back(trim_ows(s.substr(start, comma - start)));
        if (comma == std::string_view::npos) return parts;
        start = comma + 1;
    }
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_hex_digit(char c) {
    return is_digit(c) || (ascii_lower(c) >= 'a' && ascii_lower(c) <= 'f');
}

bool is_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!is_digit(c)) return false;
    return true;
}

// One connection to a server, read through a buffer.
class Connection {
public:
    explicit Connection(const Url& url);
    ~Connection() { close(fd_); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void send_all(std::string_view data);
    // A line without its CRLF or LF, or nullopt if the connection closes
    // first.
    std::optional<std::string> read_line();
    std::string read_exact(size_t n);
    std::string read_to_close();

private:
    // Reads more into buffer_; false once the server has closed.
    bool fill();

    int fd_ = -1;
    std::string buffer_;
    size_t pos_ = 0;
};

Connection::Connection(const Url& url) {
    std::string host = serialise_host(*url.host);
    if (host.starts_with('[')) host = host.substr(1, host.size() - 2);
    std::string port = std::to_string(*url.port_or_default());

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (!std::holds_alternative<Domain>(*url.host)) hints.ai_flags = AI_NUMERICHOST;
    addrinfo* addresses;
    if (int err = getaddrinfo(host.c_str(), port.c_str(), &hints, &addresses))
        throw NetworkError("can't look up " + host + ": " + gai_strerror(err));

    int last_errno = 0;
    for (addrinfo* a = addresses; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) {
            last_errno = errno;
            continue;
        }
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
            fd_ = fd;
            break;
        }
        last_errno = errno;
        close(fd);
    }
    freeaddrinfo(addresses);
    if (fd_ < 0)
        throw NetworkError("can't connect to " + host + ":" + port + ": " +
                           std::strerror(last_errno));
}

void Connection::send_all(std::string_view data) {
    while (!data.empty()) {
        ssize_t n = send(fd_, data.data(), data.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw NetworkError(std::string("can't send the request: ") + std::strerror(errno));
        }
        data.remove_prefix(n);
    }
}

bool Connection::fill() {
    char chunk[16384];
    for (;;) {
        ssize_t n = recv(fd_, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw NetworkError(std::string("can't read the reply: ") + std::strerror(errno));
        if (n == 0) return false;
        buffer_.append(chunk, n);
        return true;
    }
}

std::optional<std::string> Connection::read_line() {
    for (;;) {
        size_t lf = buffer_.find('\n', pos_);
        if (lf != std::string::npos) {
            std::string line = buffer_.substr(pos_, lf - pos_);
            pos_ = lf + 1;
            if (line.ends_with('\r')) line.pop_back();
            // RFC 9112 lets a recipient replace a bare CR with a space.
            for (char& c : line)
                if (c == '\r') c = ' ';
            return line;
        }
        if (!fill()) return std::nullopt;
    }
}

std::string Connection::read_exact(size_t n) {
    while (buffer_.size() - pos_ < n)
        if (!fill()) throw NetworkError("the connection closed before the body ended");
    std::string out = buffer_.substr(pos_, n);
    pos_ += n;
    return out;
}

std::string Connection::read_to_close() {
    while (fill()) {
    }
    std::string out = buffer_.substr(pos_);
    pos_ = buffer_.size();
    return out;
}

// Reads one reply's status line and headers into response.
void read_head(Connection& conn, Response& response) {
    auto line = conn.read_line();
    if (!line) throw NetworkError("the connection closed before a reply");

    // HTTP/1.1 200 OK, though the reason may be missing.
    const std::string& s = *line;
    if (s.size() < 12 || !s.starts_with("HTTP/") || !is_digit(s[5]) || s[6] != '.' ||
        !is_digit(s[7]) || s[8] != ' ' || !is_digits(s.substr(9, 3)) ||
        (s.size() > 12 && s[12] != ' '))
        throw NetworkError("not an HTTP reply: " + s);
    response.status = std::stoi(s.substr(9, 3));
    response.reason = s.size() > 13 ? s.substr(13) : "";
    response.headers.clear();

    for (;;) {
        line = conn.read_line();
        if (!line) throw NetworkError("the connection closed in the reply's headers");
        if (line->empty()) return;
        // Obsolete line folding: a line starting with whitespace continues
        // the header before it.
        if ((*line)[0] == ' ' || (*line)[0] == '\t') {
            if (response.headers.empty()) throw NetworkError("a reply starts with a folded line");
            std::string& value = response.headers.back().value;
            value += ' ';
            value += trim_ows(*line);
            continue;
        }
        size_t colon = line->find(':');
        if (colon == 0 || colon == std::string::npos)
            throw NetworkError("a bad header line in the reply: " + *line);
        response.headers.push_back(
            {line->substr(0, colon), std::string(trim_ows(std::string_view(*line).substr(colon + 1)))});
    }
}

std::string read_chunked(Connection& conn) {
    std::string body;
    for (;;) {
        auto line = conn.read_line();
        if (!line) throw NetworkError("the connection closed in a chunked body");
        // The size in hex; anything after it is a chunk extension.
        uint64_t size = 0;
        size_t i = 0;
        for (; i < line->size() && is_hex_digit((*line)[i]); i++) {
            char c = ascii_lower((*line)[i]);
            size = size * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
            if (size > (uint64_t{1} << 40)) throw NetworkError("a chunk too large to hold");
        }
        if (i == 0) throw NetworkError("a bad chunk size: " + *line);
        if (size == 0) break;
        body += conn.read_exact(size);
        line = conn.read_line();
        if (!line || !line->empty()) throw NetworkError("a chunk that doesn't end in CRLF");
    }
    // Trailer fields, up to an empty line, are dropped.
    for (;;) {
        auto line = conn.read_line();
        if (!line) throw NetworkError("the connection closed in a chunked body's trailers");
        if (line->empty()) return body;
    }
}

// Where the body ends, in RFC 9112 section 6.3's order.
void read_body(Connection& conn, Response& response) {
    if (response.status == 204 || response.status == 304) return;

    if (auto te = response.header("Transfer-Encoding")) {
        auto codings = split_commas(*te);
        if (ascii_iequals(codings.back(), "chunked"))
            response.body = read_chunked(conn);
        else
            response.body = conn.read_to_close();
        return;
    }

    if (auto cl = response.header("Content-Length")) {
        // A list is allowed if every value in it is the same.
        auto values = split_commas(*cl);
        for (auto v : values)
            if (!is_digits(v) || v != values[0] || v.size() > 15)
                throw NetworkError("a bad Content-Length: " + *cl);
        response.body = conn.read_exact(std::stoull(std::string(values[0])));
        return;
    }

    response.body = conn.read_to_close();
}

Response fetch_once(const Request& request) {
    const Url& url = request.url;
    Connection conn(url);

    std::string target = url.serialise_path();
    if (url.query) target += "?" + *url.query;
    std::string host = serialise_host(*url.host);
    if (url.port) host += ":" + std::to_string(*url.port);

    std::string head = request.method + " " + target + " HTTP/1.1\r\n" +
                       "Host: " + host + "\r\n" +
                       "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n" +
                       "User-Agent: tinybrowser/0.1\r\n" +
                       "Connection: close\r\n";
    for (const Header& h : request.headers) head += h.name + ": " + h.value + "\r\n";
    if (request.body) head += "Content-Length: " + std::to_string(request.body->size()) + "\r\n";
    conn.send_all(head + "\r\n" + request.body.value_or(""));

    Response response;
    response.url = url;
    for (;;) {
        read_head(conn, response);
        if (response.status == 101) throw NetworkError("the server switched protocols (101)");
        // Interim replies, such as 103 Early Hints, come before the real one.
        if (response.status >= 100 && response.status <= 199) continue;
        break;
    }
    read_body(conn, response);
    return response;
}

bool is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

}  // namespace

std::optional<std::string> Response::header(std::string_view name) const {
    for (const auto& h : headers)
        if (ascii_iequals(h.name, name)) return h.value;
    return std::nullopt;
}

std::string serialise_origin(const Url& url) {
    std::string out = url.scheme + "://" + (url.host ? serialise_host(*url.host) : "");
    if (url.port) out += ":" + std::to_string(*url.port);
    return out;
}

Response fetch(const Url& url) {
    Request request;
    request.url = url;
    return fetch(std::move(request));
}

Response fetch(Request request) {
    Url& url = request.url;
    for (int redirects = 0;; redirects++) {
        if (url.scheme == "https") throw NetworkError("https: needs TLS, which tinybrowser doesn't have");
        if (url.scheme != "http") throw NetworkError("tinybrowser only fetches http: URLs");

        Response response = fetch_once(request);
        auto location = response.header("Location");
        if (!is_redirect(response.status) || !location) return response;

        // Fetch's HTTP-redirect fetch, step 12: these become a GET with
        // no body and none of the headers that describe one.
        if (((response.status == 301 || response.status == 302) && request.method == "POST") ||
            (response.status == 303 && request.method != "GET" && request.method != "HEAD")) {
            request.method = "GET";
            request.body.reset();
            std::erase_if(request.headers, [](const Header& h) {
                for (const char* name : {"Content-Encoding", "Content-Language", "Content-Location", "Content-Type"})
                    if (ascii_iequals(h.name, name)) return true;
                return false;
            });
        }

        // Header bytes are taken one to a code point (isomorphic decoding).
        auto next = parse_url(util::widen(*location), &response.url);
        if (!next) throw NetworkError("a redirect to a bad URL: " + *location);
        if (!next->fragment) next->fragment = url.fragment;
        if (next->scheme != "http" && next->scheme != "https")
            throw NetworkError("a redirect to a URL that isn't HTTP: " + *location);
        if (redirects == 20) throw NetworkError("too many redirects");
        url = *next;
    }
}

}  // namespace net
