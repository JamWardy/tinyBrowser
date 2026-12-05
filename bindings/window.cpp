// The Window and the browser's objects on it: timers, location, history,
// navigator, crypto, console, atob and btoa, structuredClone, and fetch
// with Headers and Response; and URL and URLSearchParams.

#include <cmath>
#include <random>

#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "forms/submit.h"
#include "net/fetch.h"

namespace bindings {

namespace {

ScriptHost& script_host() { return *current_script_host(); }

std::u16string u16(const std::string& s) { return js::to_u16(s); }

std::optional<net::Url> resolve(const std::u16string& url) {
    return net::parse_url(to_dom(url), &script_host().document->url());
}

net::Url resolve_or_throw(const std::u16string& url, const char* where) {
    auto u = resolve(url);
    if (!u) throw_dom_exception(u"SyntaxError", u16(std::string("Failed to execute '") + where + "': '") + url + u"' is not a valid URL.");
    return *u;
}

std::u16string host_of(const net::Url& u) {
    if (!u.host) return u"";
    return u16(net::serialise_host(*u.host) + (u.port ? ":" + std::to_string(*u.port) : ""));
}

// The URL with one part replaced, by serialising and parsing again; the
// URL parser's state overrides aren't implemented.
std::optional<net::Url> with_part(const net::Url& u, const std::string& part, const std::u16string& value) {
    std::string v = js::to_utf8(value);
    std::string scheme = u.scheme, host = u.host ? net::serialise_host(*u.host) : "";
    std::string port = u.port ? std::to_string(*u.port) : "";
    std::string path = u.serialise_path();
    std::string query = u.query ? "?" + *u.query : "";
    std::string fragment = u.fragment ? "#" + *u.fragment : "";
    if (part == "protocol") scheme = v.substr(0, v.find(':'));
    else if (part == "host") {
        host = v;
        port = "";
    } else if (part == "hostname") host = v;
    else if (part == "port") port = v;
    else if (part == "pathname") path = v.starts_with("/") ? v : "/" + v;
    else if (part == "search") query = v.empty() ? "" : (v.starts_with("?") ? v : "?" + v);
    else if (part == "hash") fragment = v.empty() ? "" : (v.starts_with("#") ? v : "#" + v);
    std::string text = scheme + "://" + host + (port.empty() ? "" : ":" + port) + path + query + fragment;
    return net::parse_url(to_dom(u16(text)));
}

void navigate_to(const net::Url& url, bool replace) {
    const net::Url& current = script_host().document->url();
    // Only the fragment changes: no new document (HTML 7.4.2.3.3).
    if (url.fragment && current.serialise(true) == url.serialise(true)) {
        std::u16string old_url = u16(current.serialise());
        script_host().document->set_url(url);
        script_host().state = js::Value::null();
        script_host().hooks.add_history_entry(url, replace);
        Event* e = make_event(&kInfo_HashChangeEvent, u"hashchange", false, false);
        e->old_url = old_url;
        e->new_url = u16(url.serialise());
        e->trusted = true;
        dispatch(*e, script_host().window);
        return;
    }
    net::Request request;
    request.url = url;
    request.origin = net::serialise_origin(current);
    script_host().hooks.navigate(request, replace);
}

// Forgiving-base64 (Infra 4.6).
std::optional<std::string> base64_decode(const std::u16string& in) {
    std::string s;
    for (char16_t c : in)
        if (!(c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r')) s += c < 0x80 ? static_cast<char>(c) : '\x7f';
    if (s.size() % 4 == 0 && s.ends_with("==")) s.resize(s.size() - 2);
    else if (s.size() % 4 == 0 && s.ends_with("=")) s.resize(s.size() - 1);
    if (s.size() % 4 == 1) return std::nullopt;
    std::string out;
    int bits = 0, count = 0;
    for (char c : s) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else return std::nullopt;
        bits = (bits << 6) | v;
        count += 6;
        if (count >= 8) {
            count -= 8;
            out += static_cast<char>((bits >> count) & 0xFF);
        }
    }
    return out;
}

js::Value structured_clone(js::Value v, std::map<js::Object*, js::Object*>& seen) {
    if (!v.is_object()) {
        if (v.is_symbol()) throw_dom_exception(u"DataCloneError", u"Symbol() could not be cloned.");
        return v;
    }
    js::Object* o = v.as_object();
    if (auto it = seen.find(o); it != seen.end()) return js::Value(it->second);
    if (o->is_callable() || dynamic_cast<Wrapper*>(o))
        throw_dom_exception(u"DataCloneError", u"The object could not be cloned.");
    js::Object* copy;
    if (js::is_array(v)) {
        copy = js::make_array();
    } else if (o->kind() == js::ObjectKind::Date || o->kind() == js::ObjectKind::Boolean || o->kind() == js::ObjectKind::Number) {
        auto* c = js::heap().make<js::SlotObject>(o->get_prototype_of(), o->kind());
        c->primitive = o->primitive;
        seen[o] = c;
        return js::Value(c);
    } else {
        copy = js::make_object();
    }
    seen[o] = copy;
    for (const auto& key : o->own_property_keys()) {
        if (key.is_symbol()) continue;
        auto d = o->get_own_property(key);
        if (!d || !d->enumerable.value_or(false)) continue;
        js::create_data_property(copy, key, structured_clone(o->get(key), seen));
    }
    return js::Value(copy);
}

std::u16string lowered(std::u16string s) {
    for (char16_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

// The application/x-www-form-urlencoded parser (URL 5.1).
std::vector<std::pair<std::u16string, std::u16string>> urlencoded_parse(const std::u16string& input) {
    std::vector<std::pair<std::u16string, std::u16string>> out;
    std::string bytes = js::to_utf8(input);
    size_t start = 0;
    auto decode = [](std::string s) {
        std::string out;
        for (size_t i = 0; i < s.size(); i++) {
            char c = s[i];
            if (c == '+') out += ' ';
            else if (c == '%' && i + 2 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1])) && isxdigit(static_cast<unsigned char>(s[i + 2]))) {
                out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
                i += 2;
            } else out += c;
        }
        return js::to_u16(out);
    };
    while (start <= bytes.size()) {
        size_t end = bytes.find('&', start);
        if (end == std::string::npos) end = bytes.size();
        std::string seq = bytes.substr(start, end - start);
        if (!seq.empty()) {
            size_t eq = seq.find('=');
            out.push_back({decode(seq.substr(0, eq)), eq == std::string::npos ? u"" : decode(seq.substr(eq + 1))});
        }
        start = end + 1;
    }
    return out;
}

}  // namespace

// ---- Window ----

Window* Window_get_window(Window& self) { return &self; }
Window* Window_get_self(Window& self) { return &self; }
dom::Document* Window_get_document(Window& self) { return self.script_host->document; }
std::u16string Window_get_name(Window& self) { return self.name; }
void Window_set_name(Window& self, std::u16string value) { self.name = value; }
Location* Window_get_location(Window& self) { return &self.script_host->location; }
History* Window_get_history(Window& self) { return &self.script_host->history; }
Navigator* Window_get_navigator(Window& self) { return &self.script_host->navigator; }
Window* Window_get_top(Window& self) { return &self; }
Window* Window_get_parent(Window& self) { return &self; }
Crypto* Window_get_crypto(Window& self) { return &self.script_host->crypto; }

// The localStorage and sessionStorage getters (Web Storage 12.2.2 and
// 12.2.3): no storage for an opaque origin.
Storage* Window_get_localStorage(Window& self) {
    Storage& s = self.script_host->local_storage;
    if (!s.area) {
        std::string origin = net::serialise_origin(self.script_host->document->url());
        if (origin == "null")
            throw_dom_exception(u"SecurityError", u"Failed to read the 'localStorage' property from 'Window': Access is denied for this document.");
        s.area = &self.script_host->hooks.storage_area(true, origin);
        s.local = true;
        s.origin = origin;
        s.script_host = self.script_host;
    }
    return &s;
}
Storage* Window_get_sessionStorage(Window& self) {
    Storage& s = self.script_host->session_storage;
    if (!s.area) {
        std::string origin = net::serialise_origin(self.script_host->document->url());
        if (origin == "null")
            throw_dom_exception(u"SecurityError", u"Failed to read the 'sessionStorage' property from 'Window': Access is denied for this document.");
        s.area = &self.script_host->hooks.storage_area(false, origin);
        s.local = false;
        s.origin = origin;
        s.script_host = self.script_host;
    }
    return &s;
}

// ---- Storage (Web Storage 12.2.1) ----

uint32_t Storage_get_length(Storage& self) { return static_cast<uint32_t>(self.area->size()); }
std::optional<std::u16string> Storage_key(Storage& self, uint32_t index) { return self.area->key(index); }
std::optional<std::u16string> Storage_getItem(Storage& self, std::u16string key) { return self.area->get(key); }
void Storage_setItem(Storage& self, std::u16string key, std::u16string value) {
    if (self.area->get(key) == value) return;
    if (!self.area->set(key, value))
        throw_dom_exception(u"QuotaExceededError", u"Failed to execute 'setItem' on 'Storage': Setting the value of '" + key + u"' exceeded the quota.");
    self.script_host->hooks.storage_put(self.local, self.origin, key, value);
}
void Storage_removeItem(Storage& self, std::u16string key) {
    if (!self.area->get(key)) return;
    self.area->remove(key);
    self.script_host->hooks.storage_delete(self.local, self.origin, key);
}
void Storage_clear(Storage& self) {
    if (!self.area->size()) return;
    self.area->clear();
    self.script_host->hooks.storage_clear(self.local, self.origin);
}
std::vector<std::u16string> Storage_supported_names(Storage& self) { return self.area->keys(); }
void Storage_named_set(Storage& self, const std::u16string& name, std::u16string value) { Storage_setItem(self, name, value); }
void Storage_named_delete(Storage& self, const std::u16string& name) { Storage_removeItem(self, name); }
double Window_get_innerWidth(Window& self) { return self.script_host->hooks.viewport_width(); }
double Window_get_innerHeight(Window& self) { return self.script_host->hooks.viewport_height(); }
double Window_get_scrollX(Window&) { return 0; }
double Window_get_scrollY(Window& self) { return self.script_host->hooks.scroll_y(); }
double Window_get_pageXOffset(Window&) { return 0; }
double Window_get_pageYOffset(Window& self) { return self.script_host->hooks.scroll_y(); }
double Window_get_devicePixelRatio(Window&) { return 1; }
void Window_alert(Window& self, std::u16string message) { self.script_host->hooks.alert(message); }
bool Window_confirm(Window& self, std::u16string message) { return self.script_host->hooks.confirm(message); }
void Window_scrollTo(Window& self, js::Value x, js::Value y) {
    if (x.is_object()) {
        js::Value top = x.as_object()->get(u"top");
        if (!top.is_undefined()) self.script_host->hooks.scroll_to(js::to_number(top));
        return;
    }
    if (!y.is_undefined()) self.script_host->hooks.scroll_to(js::to_number(y));
}
void Window_focus(Window&) {}
int32_t Window_setTimeout(Window& self, js::Value handler, int32_t timeout, std::vector<js::Value> args) {
    return self.script_host->set_timer(handler, timeout, std::move(args), false);
}
void Window_clearTimeout(Window& self, int32_t id) { self.script_host->clear_timer(id); }
int32_t Window_setInterval(Window& self, js::Value handler, int32_t timeout, std::vector<js::Value> args) {
    return self.script_host->set_timer(handler, timeout, std::move(args), true);
}
void Window_clearInterval(Window& self, int32_t id) { self.script_host->clear_timer(id); }
void Window_queueMicrotask(Window& self, js::Value callback) { self.script_host->enqueue_job(callback); }
int32_t Window_requestAnimationFrame(Window& self, js::Value callback) {
    if (!js::is_callable(callback)) js::throw_type_error("Failed to execute 'requestAnimationFrame' on 'Window': The callback provided as parameter 1 is not a function.");
    static auto start = std::chrono::steady_clock::now();
    double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return self.script_host->set_timer(callback, 16, {js::Value(now + 16)}, false);
}
void Window_cancelAnimationFrame(Window& self, int32_t id) { self.script_host->clear_timer(id); }
std::u16string Window_btoa(Window&, std::u16string data) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string bytes;
    for (char16_t c : data) {
        if (c > 0xFF) throw_dom_exception(u"InvalidCharacterError", u"Failed to execute 'btoa' on 'Window': The string to be encoded contains characters outside of the Latin1 range.");
        bytes += static_cast<char>(c);
    }
    std::u16string out;
    for (size_t i = 0; i < bytes.size(); i += 3) {
        uint32_t n = static_cast<uint8_t>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) n |= static_cast<uint8_t>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) n |= static_cast<uint8_t>(bytes[i + 2]);
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? table[(n >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? table[n & 63] : '=';
    }
    return out;
}
std::u16string Window_atob(Window&, std::u16string data) {
    auto bytes = base64_decode(data);
    if (!bytes) throw_dom_exception(u"InvalidCharacterError", u"Failed to execute 'atob' on 'Window': The string to be decoded is not correctly encoded.");
    std::u16string out;
    for (unsigned char c : *bytes) out += static_cast<char16_t>(c);
    return out;
}
js::Value Window_structuredClone(Window&, js::Value value) {
    std::map<js::Object*, js::Object*> seen;
    return structured_clone(value, seen);
}

Response* make_response(const net::Response& r);

// fetch (Fetch 5.6): the Request its arguments make, as the Request
// constructor's steps do, then the fetch run as a task.
js::Value Window_fetch(Window& self, js::Value input, const dict::RequestInit& init) {
    js::PromiseCapability cap = js::new_promise_capability(js::Value(js::current_realm()->promise_constructor));
    try {
        auto fail = [](const std::string& message) { js::throw_type_error("Failed to execute 'fetch' on 'Window': " + message); };
        std::u16string url_text = js::to_u16string(input);
        auto url = resolve(url_text);
        if (!url) fail("Failed to parse URL from " + js::to_utf8(url_text));
        if (!url->username.empty() || !url->password.empty())
            fail("Request cannot be constructed from a URL that includes credentials: " + js::to_utf8(url_text));
        net::Request request;
        request.url = *url;
        request.origin = net::serialise_origin(self.script_host->document->url());
        request.destination = net::Destination::Fetch;
        request.unsafe_request = true;
        request.mode = net::Mode::Cors;
        // An enum member in the init dictionary, as Web IDL converts it.
        auto member = [&](const std::optional<std::u16string>& value, const char* name, const char* type,
                          std::initializer_list<const char16_t*> allowed) -> std::optional<std::u16string> {
            if (!value) return std::nullopt;
            for (const char16_t* a : allowed)
                if (*value == a) return value;
            fail(std::string("Failed to read the '") + name + "' property from 'RequestInit': The provided value '" +
                 js::to_utf8(*value) + "' is not a valid enum value of type " + type + ".");
            return std::nullopt;
        };
        if (auto mode = member(init.mode, "mode", "RequestMode", {u"navigate", u"same-origin", u"no-cors", u"cors"})) {
            if (*mode == u"navigate") fail("Cannot construct a Request with a RequestInit whose mode member is set as 'navigate'.");
            request.mode = *mode == u"same-origin" ? net::Mode::SameOrigin : *mode == u"no-cors" ? net::Mode::NoCors : net::Mode::Cors;
        }
        if (auto credentials = member(init.credentials, "credentials", "RequestCredentials", {u"omit", u"same-origin", u"include"}))
            request.credentials = *credentials == u"omit" ? net::Credentials::Omit
                                  : *credentials == u"include" ? net::Credentials::Include
                                                               : net::Credentials::SameOrigin;
        if (init.method) {
            std::string m = js::to_utf8(*init.method);
            if (!net::is_header_name(m)) fail("'" + m + "' is not a valid HTTP method.");
            if (net::is_forbidden_method(m)) fail("'" + m + "' HTTP method is unsupported.");
            // Normalising a method: these are uppercased.
            std::string upper = m;
            for (char& c : upper) c = c >= 'a' && c <= 'z' ? c - 0x20 : c;
            for (const char* standard : {"DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT"})
                if (upper == standard) m = upper;
            request.method = m;
        }
        Headers headers;
        headers.guard = Headers::Guard::Request;
        if (request.mode == net::Mode::NoCors) {
            if (!net::is_cors_safelisted_method(request.method)) fail("'" + request.method + "' is unsupported in no-cors mode.");
            headers.guard = Headers::Guard::RequestNoCors;
        }
        // Headers: a Headers object, pairs, or a record.
        if (!init.headers.is_nullish()) {
            if (auto* h = dynamic_cast<Headers*>(unwrap(init.headers, &kInfo_Headers))) {
                for (const auto& [k, v] : h->list) headers.append(k, v);
            } else if (init.headers.is_object() && !js::get_method(init.headers, js::symbols().iterator).is_undefined()) {
                for (js::Value pair : js::iterate_to_list(init.headers)) {
                    js::ValueList kv = js::iterate_to_list(pair);
                    if (kv.size() != 2) fail("Invalid header pair");
                    headers.append(js::to_u16string(kv[0]), js::to_u16string(kv[1]));
                }
            } else if (init.headers.is_object()) {
                js::Object* o = init.headers.as_object();
                for (const auto& key : o->own_property_keys())
                    if (!key.is_symbol()) headers.append(key.string, js::to_u16string(o->get(key)));
            }
        }
        if (!init.body.is_nullish()) {
            if (request.method == "GET" || request.method == "HEAD") fail("Request with GET/HEAD method cannot have body.");
            // Fetch's "extract a body": a blob gives its type, if it has
            // one.
            std::u16string type;
            if (auto* blob = dynamic_cast<Blob*>(unwrap(init.body, &kInfo_Blob))) {
                request.body = net::Body{net::BodyBlob{blob->uuid}};
                type = blob->type;
            } else if (auto* params = dynamic_cast<URLSearchParams*>(unwrap(init.body, &kInfo_URLSearchParams))) {
                request.body = net::Body{net::BodyBytes{js::to_utf8(params->serialise())}};
                type = u"application/x-www-form-urlencoded;charset=UTF-8";
            } else {
                request.body = net::Body{net::BodyBytes{js::to_utf8(js::to_u16string(init.body))}};
                type = u"text/plain;charset=UTF-8";
            }
            bool has_type = false;
            for (auto& [k, v] : headers.list) has_type = has_type || k == u"content-type";
            if (!has_type && !type.empty()) headers.append(u"Content-Type", type);
        }
        for (auto& [k, v] : headers.list) request.headers.push_back({js::to_utf8(k), js::to_utf8(v)});
        ScriptHost* p = self.script_host;
        // The capability's functions stay alive in the task's values.
        auto keep = js::make_array(js::ValueList{cap.resolve, cap.reject});
        auto holder = std::make_shared<js::Value>(js::Value(keep));
        int root = js::heap().add_roots([holder](js::Tracer& t) { t.mark(*holder); });
        p->queue_task([p, request, keep, root] {
            js::Value resolve = keep->elements[0], reject = keep->elements[1];
            js::heap().remove_roots(root);
            try {
                js::Value v = wrap(make_response(p->hooks.fetch(request)), &kInfo_Response);
                p->call_reporting(resolve, js::Value(), js::Args(&v, 1));
            } catch (const net::NetworkError& e) {
                if (dynamic_cast<const net::CorsError*>(&e))
                    std::printf("%s\n", e.what());
                else
                    std::printf("Failed to fetch %s: %s\n", request.url.serialise().c_str(), e.what());
                std::fflush(stdout);
                js::Value error(js::make_error(js::ErrorType::TypeError, u"Failed to fetch"));
                p->call_reporting(reject, js::Value(), js::Args(&error, 1));
            }
        });
    } catch (const js::ThrowCompletion& e) {
        js::call(cap.reject, js::Value(), js::Args(&e.value, 1));
    }
    return js::Value(cap.promise);
}

// ---- Location ----

std::u16string Location_get_href(Location& self) { return u16(self.script_host->document->url().serialise()); }
void Location_set_href(Location&, std::u16string value) { navigate_to(resolve_or_throw(value, "set href"), false); }
std::u16string Location_get_origin(Location& self) { return u16(net::serialise_origin(self.script_host->document->url())); }
std::u16string Location_get_protocol(Location& self) { return u16(self.script_host->document->url().scheme + ":"); }
std::u16string Location_get_host(Location& self) { return host_of(self.script_host->document->url()); }
std::u16string Location_get_hostname(Location& self) {
    const net::Url& u = self.script_host->document->url();
    return u.host ? u16(net::serialise_host(*u.host)) : u"";
}
std::u16string Location_get_port(Location& self) {
    const net::Url& u = self.script_host->document->url();
    return u.port ? u16(std::to_string(*u.port)) : u"";
}
std::u16string Location_get_pathname(Location& self) { return u16(self.script_host->document->url().serialise_path()); }
std::u16string Location_get_search(Location& self) {
    const net::Url& u = self.script_host->document->url();
    return u.query && !u.query->empty() ? u16("?" + *u.query) : u"";
}
std::u16string Location_get_hash(Location& self) {
    const net::Url& u = self.script_host->document->url();
    return u.fragment && !u.fragment->empty() ? u16("#" + *u.fragment) : u"";
}
namespace {
void set_part(Location& self, const char* part, const std::u16string& value) {
    auto url = with_part(self.script_host->document->url(), part, value);
    if (!url) throw_dom_exception(u"SyntaxError", u"Invalid URL");
    navigate_to(*url, false);
}
}  // namespace
void Location_set_protocol(Location& self, std::u16string value) { set_part(self, "protocol", value); }
void Location_set_host(Location& self, std::u16string value) { set_part(self, "host", value); }
void Location_set_hostname(Location& self, std::u16string value) { set_part(self, "hostname", value); }
void Location_set_port(Location& self, std::u16string value) { set_part(self, "port", value); }
void Location_set_pathname(Location& self, std::u16string value) { set_part(self, "pathname", value); }
void Location_set_search(Location& self, std::u16string value) { set_part(self, "search", value); }
void Location_set_hash(Location& self, std::u16string value) { set_part(self, "hash", value); }
void Location_assign(Location&, std::u16string url) { navigate_to(resolve_or_throw(url, "assign"), false); }
void Location_replace(Location&, std::u16string url) { navigate_to(resolve_or_throw(url, "replace"), true); }
void Location_reload(Location& self) {
    net::Request request;
    request.url = self.script_host->document->url();
    request.origin = net::serialise_origin(request.url);
    self.script_host->hooks.navigate(request, true);
}

// ---- History ----

uint32_t History_get_length(History& self) { return static_cast<uint32_t>(self.script_host->hooks.history_length()); }
std::u16string History_get_scrollRestoration(History&) { return u"auto"; }
void History_set_scrollRestoration(History&, std::u16string) {}
js::Value History_get_state(History& self) { return self.script_host->state; }
void History_go(History& self, int32_t delta) {
    if (delta == 0) Location_reload(self.script_host->location);
    else self.script_host->hooks.history_go(delta);
}
void History_back(History& self) { self.script_host->hooks.history_go(-1); }
void History_forward(History& self) { self.script_host->hooks.history_go(1); }
namespace {
// pushState and replaceState (HTML 7.4.4): a new URL, which must be the
// same origin's, without loading.
void change_state(History& self, js::Value data, const std::optional<std::u16string>& url, bool replace, const char* method) {
    std::map<js::Object*, js::Object*> seen;
    js::Value state = structured_clone(data, seen);
    net::Url new_url = self.script_host->document->url();
    if (url) {
        auto parsed = resolve(*url);
        if (!parsed) throw_dom_exception(u"SecurityError", u16(std::string("Failed to execute '") + method + "' on 'History': A history state object with URL '") + *url + u"' cannot be created.");
        if (net::serialise_origin(*parsed) != net::serialise_origin(new_url))
            throw_dom_exception(u"SecurityError", u16(std::string("Failed to execute '") + method + "' on 'History': A history state object with URL '") + *url + u"' cannot be created in a document with origin '" + u16(net::serialise_origin(new_url)) + u"'.");
        new_url = *parsed;
    }
    self.script_host->state = state;
    self.script_host->document->set_url(new_url);
    self.script_host->hooks.add_history_entry(new_url, replace);
}
}  // namespace
void History_pushState(History& self, js::Value data, std::u16string, std::optional<std::u16string> url) { change_state(self, data, url, false, "pushState"); }
void History_replaceState(History& self, js::Value data, std::u16string, std::optional<std::u16string> url) { change_state(self, data, url, true, "replaceState"); }

// ---- Navigator, Crypto, console ----

std::u16string Navigator_get_userAgent(Navigator&) { return u"Mozilla/5.0 (Macintosh) tinybrowser/0.1"; }
std::u16string Navigator_get_language(Navigator&) { return u"en-GB"; }
std::vector<std::u16string> Navigator_get_languages(Navigator&) { return {u"en-GB"}; }
bool Navigator_get_onLine(Navigator&) { return true; }
bool Navigator_get_cookieEnabled(Navigator&) { return false; }
std::u16string Navigator_get_platform(Navigator&) { return u"MacIntel"; }

std::u16string Crypto_randomUUID(Crypto&) { return js::to_u16(random_uuid()); }

void console_log(std::vector<js::Value> a) { script_host().console_print("log", a); }
void console_info(std::vector<js::Value> a) { script_host().console_print("info", a); }
void console_warn(std::vector<js::Value> a) { script_host().console_print("warn", a); }
void console_error(std::vector<js::Value> a) { script_host().console_print("error", a); }
void console_debug(std::vector<js::Value> a) { script_host().console_print("debug", a); }
void console_trace(std::vector<js::Value> a) { script_host().console_print("log", a); }
void console_dir(js::Value a) { script_host().console_print("log", {a}); }
void console_assert(bool condition, std::vector<js::Value> a) {
    if (condition) return;
    a.insert(a.begin(), js::Value(js::make_string("Assertion failed:")));
    script_host().console_print("error", a);
}

// ---- Headers and Response ----

bool Headers::validate(const std::string& name, const std::string& value, const char* method) const {
    std::string where = std::string("Failed to execute '") + method + "' on 'Headers': ";
    if (!net::is_header_name(name)) js::throw_type_error(where + "Invalid name");
    if (!net::is_header_value(value)) js::throw_type_error(where + "Invalid value");
    if (guard == Guard::Immutable) js::throw_type_error(where + "Headers are immutable");
    if (guard == Guard::Request && net::is_forbidden_request_header(name, value)) return false;
    if (guard == Guard::Response && net::is_forbidden_response_header_name(name)) return false;
    return true;
}

// Fetch's "append" (5.2), its value normalised first.
void Headers::append(const std::u16string& name, const std::u16string& value, const char* method) {
    std::string n = js::to_utf8(name), v = net::normalise_header_value(js::to_utf8(value));
    if (!validate(n, v, method)) return;
    std::u16string key = lowered(name);
    if (guard == Guard::RequestNoCors) {
        std::string combined = v;
        for (const auto& [k, existing] : list)
            if (k == key) combined = js::to_utf8(existing) + ", " + v;
        if (!net::is_no_cors_safelisted_request_header(n, combined)) return;
    }
    list.push_back({key, js::to_u16(v)});
}

// A reply as the page may see it: Fetch's basic, CORS or opaque
// filtered response, its headers immutable.
Response* make_response(const net::Response& r) {
    auto* response = new Response;
    response->headers = new Headers;
    response->headers->guard = Headers::Guard::Immutable;
    if (r.type == net::ResponseType::Opaque) {
        response->type = u"opaque";
        return response;
    }
    response->type = r.type == net::ResponseType::Cors ? u"cors" : u"basic";
    response->status = r.status;
    response->status_text = js::to_u16(r.reason);
    response->url = js::to_u16(r.url.serialise(true));
    response->redirected = r.redirected;
    response->body = r.body;
    for (const auto& h : r.headers) {
        bool visible = r.type == net::ResponseType::Cors ? net::is_cors_safelisted_response_header_name(h.name, r.exposed_headers)
                                                         : !net::is_forbidden_response_header_name(h.name);
        if (visible) response->headers->list.push_back({lowered(js::to_u16(h.name)), js::to_u16(h.value)});
    }
    return response;
}

Headers* Headers_construct(js::Value init) {
    auto* h = new Headers;
    if (init.is_nullish()) return h;
    if (auto* other = dynamic_cast<Headers*>(unwrap(init, &kInfo_Headers))) {
        for (const auto& [k, v] : other->list) h->append(k, v, "construct");
    } else if (init.is_object() && !js::get_method(init, js::symbols().iterator).is_undefined()) {
        for (js::Value pair : js::iterate_to_list(init)) {
            js::ValueList kv = js::iterate_to_list(pair);
            if (kv.size() != 2) js::throw_type_error("Failed to construct 'Headers': Invalid value");
            h->append(js::to_u16string(kv[0]), js::to_u16string(kv[1]));
        }
    } else if (init.is_object()) {
        js::Object* o = init.as_object();
        for (const auto& key : o->own_property_keys())
            if (!key.is_symbol()) h->append(key.string, js::to_u16string(o->get(key)));
    }
    return h;
}
void Headers_append(Headers& self, std::u16string name, std::u16string value) { self.append(name, value); }
void Headers_delete(Headers& self, std::u16string name) {
    // Fetch's "delete": validated with an empty value.
    if (!self.validate(js::to_utf8(name), "", "delete")) return;
    // Range, the privileged no-CORS header, may be deleted too.
    if (self.guard == Headers::Guard::RequestNoCors && !net::is_no_cors_safelisted_request_header_name(js::to_utf8(name)) &&
        lowered(name) != u"range")
        return;
    std::u16string n = lowered(name);
    std::erase_if(self.list, [&](const auto& p) { return p.first == n; });
}
std::optional<std::u16string> Headers_get(Headers& self, std::u16string name) {
    std::u16string n = lowered(name);
    std::optional<std::u16string> out;
    for (const auto& [k, v] : self.list)
        if (k == n) out = out ? *out + u", " + v : v;
    return out;
}
bool Headers_has(Headers& self, std::u16string name) { return Headers_get(self, name).has_value(); }
// Fetch's "set": the first header with the name takes the value, and
// the rest go.
void Headers_set(Headers& self, std::u16string name, std::u16string value) {
    std::string n = js::to_utf8(name), v = net::normalise_header_value(js::to_utf8(value));
    if (!self.validate(n, v, "set")) return;
    if (self.guard == Headers::Guard::RequestNoCors && !net::is_no_cors_safelisted_request_header(n, v)) return;
    std::u16string key = lowered(name);
    auto first = std::find_if(self.list.begin(), self.list.end(), [&](const auto& p) { return p.first == key; });
    if (first == self.list.end()) {
        self.list.push_back({key, js::to_u16(v)});
        return;
    }
    first->second = js::to_u16(v);
    size_t at = static_cast<size_t>(first - self.list.begin());
    for (size_t i = self.list.size(); i-- > at + 1;)
        if (self.list[i].first == key) self.list.erase(self.list.begin() + static_cast<long>(i));
}
std::optional<std::pair<js::Value, js::Value>> Headers_pair_at(Headers& self, size_t index) {
    // Sorted and combined, as Fetch's "sort and combine" says.
    std::vector<std::u16string> names;
    for (const auto& [k, v] : self.list)
        if (std::find(names.begin(), names.end(), k) == names.end()) names.push_back(k);
    std::sort(names.begin(), names.end());
    if (index >= names.size()) return std::nullopt;
    return std::make_pair(js::Value(js::make_string(names[index])), js::Value(js::make_string(*Headers_get(self, names[index]))));
}

std::u16string Response_get_type(Response& self) { return self.type; }
std::u16string Response_get_url(Response& self) { return self.url; }
bool Response_get_redirected(Response& self) { return self.redirected; }
int32_t Response_get_status(Response& self) { return self.status; }
bool Response_get_ok(Response& self) { return self.status >= 200 && self.status <= 299; }
std::u16string Response_get_statusText(Response& self) { return self.status_text; }
Headers* Response_get_headers(Response& self) {
    if (!self.headers_wrapper) self.headers_wrapper = wrap(self.headers, &kInfo_Headers).as_object();
    return self.headers;
}
bool Response_get_bodyUsed(Response& self) { return self.body_used; }
namespace {
js::Value consume_body(Response& self, bool json) {
    js::PromiseCapability cap = js::new_promise_capability(js::Value(js::current_realm()->promise_constructor));
    if (self.body_used) {
        js::Value e(js::make_error(js::ErrorType::TypeError, u"Failed to execute 'text' on 'Response': body stream already read"));
        js::call(cap.reject, js::Value(), js::Args(&e, 1));
        return js::Value(cap.promise);
    }
    self.body_used = true;
    std::u16string text = js::to_u16(self.body);
    try {
        js::Value v(js::make_string(text));
        if (json) {
            js::Value parse = js::current_realm()->global_object->get(u"JSON").as_object()->get(u"parse");
            v = js::call(parse, js::Value(), js::Args(&v, 1));
        }
        js::call(cap.resolve, js::Value(), js::Args(&v, 1));
    } catch (const js::ThrowCompletion& e) {
        js::call(cap.reject, js::Value(), js::Args(&e.value, 1));
    }
    return js::Value(cap.promise);
}
}  // namespace
js::Value Response_text(Response& self) { return consume_body(self, false); }
js::Value Response_json(Response& self) { return consume_body(self, true); }
Response* Response_clone(Response& self) {
    auto* r = new Response;
    r->type = self.type;
    r->status = self.status;
    r->status_text = self.status_text;
    r->url = self.url;
    r->redirected = self.redirected;
    r->body = self.body;
    r->headers = new Headers;
    r->headers->list = self.headers->list;
    r->headers->guard = self.headers->guard;
    return r;
}

// ---- URL (URL 6.1) and URLSearchParams (6.2) ----

URL* URL_construct(std::u16string url, std::optional<std::u16string> base) {
    std::optional<net::Url> parsed_base;
    if (base) {
        parsed_base = net::parse_url(to_dom(*base));
        if (!parsed_base) js::throw_type_error("Failed to construct 'URL': Invalid base URL");
    }
    auto parsed = net::parse_url(to_dom(url), parsed_base ? &*parsed_base : nullptr);
    if (!parsed) js::throw_type_error("Failed to construct 'URL': Invalid URL");
    auto* u = new URL;
    u->url = *parsed;
    u->query = new URLSearchParams;
    u->query->url = u;
    u->query->parse(js::to_u16(parsed->query.value_or("")));
    return u;
}
URL* URL_static_parse(std::u16string url, std::optional<std::u16string> base) {
    try {
        return URL_construct(url, base);
    } catch (const js::ThrowCompletion&) {
        return nullptr;
    }
}
bool URL_static_canParse(std::u16string url, std::optional<std::u16string> base) {
    std::optional<net::Url> parsed_base;
    if (base) {
        parsed_base = net::parse_url(to_dom(*base));
        if (!parsed_base) return false;
    }
    return net::parse_url(to_dom(url), parsed_base ? &*parsed_base : nullptr).has_value();
}
namespace {
void reparse(URL& self, std::optional<net::Url> u) {
    if (!u) return;
    self.url = *u;
    self.query->parse(js::to_u16(u->query.value_or("")));
}
}  // namespace
std::u16string URL_get_href(URL& self) { return u16(self.url.serialise()); }
void URL_set_href(URL& self, std::u16string value) {
    auto u = net::parse_url(to_dom(value));
    if (!u) js::throw_type_error("Failed to set the 'href' property on 'URL': Invalid URL");
    reparse(self, u);
}
std::u16string URL_get_origin(URL& self) { return u16(net::serialise_origin(self.url)); }
std::u16string URL_get_protocol(URL& self) { return u16(self.url.scheme + ":"); }
void URL_set_protocol(URL& self, std::u16string v) { reparse(self, with_part(self.url, "protocol", v)); }
std::u16string URL_get_username(URL& self) { return u16(self.url.username); }
void URL_set_username(URL& self, std::u16string v) { self.url.username = js::to_utf8(v); }
std::u16string URL_get_password(URL& self) { return u16(self.url.password); }
void URL_set_password(URL& self, std::u16string v) { self.url.password = js::to_utf8(v); }
std::u16string URL_get_host(URL& self) { return host_of(self.url); }
void URL_set_host(URL& self, std::u16string v) { reparse(self, with_part(self.url, "host", v)); }
std::u16string URL_get_hostname(URL& self) { return self.url.host ? u16(net::serialise_host(*self.url.host)) : u""; }
void URL_set_hostname(URL& self, std::u16string v) { reparse(self, with_part(self.url, "hostname", v)); }
std::u16string URL_get_port(URL& self) { return self.url.port ? u16(std::to_string(*self.url.port)) : u""; }
void URL_set_port(URL& self, std::u16string v) { reparse(self, with_part(self.url, "port", v)); }
std::u16string URL_get_pathname(URL& self) { return u16(self.url.serialise_path()); }
void URL_set_pathname(URL& self, std::u16string v) { reparse(self, with_part(self.url, "pathname", v)); }
std::u16string URL_get_search(URL& self) {
    return self.url.query && !self.url.query->empty() ? u16("?" + *self.url.query) : u"";
}
void URL_set_search(URL& self, std::u16string v) { reparse(self, with_part(self.url, "search", v)); }
URLSearchParams* URL_get_searchParams(URL& self) {
    if (!self.query_wrapper) self.query_wrapper = wrap(self.query, &kInfo_URLSearchParams).as_object();
    return self.query;
}
std::u16string URL_get_hash(URL& self) {
    return self.url.fragment && !self.url.fragment->empty() ? u16("#" + *self.url.fragment) : u"";
}
void URL_set_hash(URL& self, std::u16string v) { reparse(self, with_part(self.url, "hash", v)); }
std::u16string URL_toJSON(URL& self) { return URL_get_href(self); }

std::u16string URLSearchParams::serialise() const {
    std::vector<forms::Entry> entries;
    for (const auto& [n, v] : list) entries.push_back({to_dom(n), to_dom(v)});
    return js::to_u16(forms::urlencode(entries));
}
void URLSearchParams::parse(const std::u16string& query) { list = urlencoded_parse(query); }
void URLSearchParams::update() {
    if (!url) return;
    std::u16string q = serialise();
    if (q.empty()) url->url.query.reset();
    else url->url.query = js::to_utf8(q);
}

URLSearchParams* URLSearchParams_construct(js::Value init) {
    auto* p = new URLSearchParams;
    if (init.is_object() && !js::get_method(init, js::symbols().iterator).is_undefined()) {
        for (js::Value pair : js::iterate_to_list(init)) {
            js::ValueList kv = js::iterate_to_list(pair);
            if (kv.size() != 2) js::throw_type_error("Failed to construct 'URLSearchParams': The provided value cannot be converted to a sequence.");
            p->list.push_back({js::to_u16string(kv[0]), js::to_u16string(kv[1])});
        }
    } else if (init.is_object()) {
        js::Object* o = init.as_object();
        for (const auto& key : o->own_property_keys()) {
            if (key.is_symbol()) continue;
            auto d = o->get_own_property(key);
            if (d && d->enumerable.value_or(false)) p->list.push_back({key.string, js::to_u16string(o->get(key))});
        }
    } else if (!init.is_undefined()) {
        std::u16string s = js::to_u16string(init);
        if (s.starts_with(u"?")) s = s.substr(1);
        p->parse(s);
    }
    return p;
}
uint32_t URLSearchParams_get_size(URLSearchParams& self) { return static_cast<uint32_t>(self.list.size()); }
void URLSearchParams_append(URLSearchParams& self, std::u16string name, std::u16string value) {
    self.list.push_back({name, value});
    self.update();
}
void URLSearchParams_delete(URLSearchParams& self, std::u16string name, std::optional<std::u16string> value) {
    std::erase_if(self.list, [&](const auto& p) { return p.first == name && (!value || p.second == *value); });
    self.update();
}
std::optional<std::u16string> URLSearchParams_get(URLSearchParams& self, std::u16string name) {
    for (const auto& [n, v] : self.list)
        if (n == name) return v;
    return std::nullopt;
}
std::vector<std::u16string> URLSearchParams_getAll(URLSearchParams& self, std::u16string name) {
    std::vector<std::u16string> out;
    for (const auto& [n, v] : self.list)
        if (n == name) out.push_back(v);
    return out;
}
bool URLSearchParams_has(URLSearchParams& self, std::u16string name, std::optional<std::u16string> value) {
    for (const auto& [n, v] : self.list)
        if (n == name && (!value || v == *value)) return true;
    return false;
}
void URLSearchParams_set(URLSearchParams& self, std::u16string name, std::u16string value) {
    bool done = false;
    std::vector<std::pair<std::u16string, std::u16string>> out;
    for (const auto& p : self.list) {
        if (p.first != name) out.push_back(p);
        else if (!done) {
            out.push_back({name, value});
            done = true;
        }
    }
    if (!done) out.push_back({name, value});
    self.list = std::move(out);
    self.update();
}
void URLSearchParams_sort(URLSearchParams& self) {
    std::stable_sort(self.list.begin(), self.list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    self.update();
}
std::optional<std::pair<js::Value, js::Value>> URLSearchParams_pair_at(URLSearchParams& self, size_t index) {
    if (index >= self.list.size()) return std::nullopt;
    return std::make_pair(js::Value(js::make_string(self.list[index].first)), js::Value(js::make_string(self.list[index].second)));
}
std::u16string URLSearchParams_stringify(URLSearchParams& self) { return self.serialise(); }

}  // namespace bindings
