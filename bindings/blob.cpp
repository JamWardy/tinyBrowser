// The File API: Blob and File, whose bytes the browser keeps, and blob
// URLs.

#include <chrono>
#include <cmath>

#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "util/utf8.h"

namespace bindings {

namespace {

ScriptHost& host() { return *current_script_host(); }

// A type as the Blob constructor and slice() keep it: lowercased, or
// empty if it has anything but printable ASCII (File API 3.1).
std::u16string normalise_type(const std::u16string& type) {
    std::u16string out;
    for (char16_t c : type) {
        if (c < 0x20 || c > 0x7E) return u"";
        out += c >= 'A' && c <= 'Z' ? static_cast<char16_t>(c + 0x20) : c;
    }
    return out;
}

// File API's "process blob parts": a Blob part is a range of it, a
// string its UTF-8, with its line endings made native if asked (LF, on
// macOS).
std::vector<BlobItem> process_parts(const std::vector<js::Value>& parts, bool native, uint64_t& size) {
    std::vector<BlobItem> items;
    size = 0;
    for (js::Value part : parts) {
        if (auto* blob = dynamic_cast<Blob*>(unwrap(part, &kInfo_Blob))) {
            items.push_back(BlobRange{blob->uuid, 0, blob->size});
            size += blob->size;
            continue;
        }
        std::u16string s = js::to_u16string(part);
        if (native) {
            std::u16string lf;
            for (size_t i = 0; i < s.size(); i++) {
                if (s[i] == u'\r') {
                    lf += u'\n';
                    if (i + 1 < s.size() && s[i + 1] == u'\n') i++;
                } else {
                    lf += s[i];
                }
            }
            s = std::move(lf);
        }
        std::string bytes = js::to_utf8(s);
        size += bytes.size();
        items.push_back(std::move(bytes));
    }
    return items;
}

// Web IDL's [Clamp] long long: NaN is 0, and the rest rounded to the
// nearest integer, ties to even, within range.
std::optional<double> clamp_long_long(js::Value v) {
    if (v.is_undefined()) return std::nullopt;
    double d = js::to_number(v);
    if (std::isnan(d)) return 0.0;
    d = std::clamp(d, -9007199254740991.0, 9007199254740991.0);
    return std::nearbyint(d);
}

double now_ms() {
    using namespace std::chrono;
    return static_cast<double>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

js::Value resolved_later(std::function<js::Value()> make) {
    js::PromiseCapability cap = js::new_promise_capability(js::Value(js::current_realm()->promise_constructor));
    ScriptHost* p = &host();
    auto keep = js::make_array(js::ValueList{cap.resolve, cap.reject});
    auto holder = std::make_shared<js::Value>(js::Value(keep));
    int root = js::heap().add_roots([holder](js::Tracer& t) { t.mark(*holder); });
    // The bytes are read from the browser, then the promise settles in a
    // task, as the File API reads in parallel and queues the result.
    p->queue_task([p, keep, root, make] {
        js::Value resolve = keep->elements[0], reject = keep->elements[1];
        js::heap().remove_roots(root);
        try {
            js::Value v = make();
            p->call_reporting(resolve, js::Value(), js::Args(&v, 1));
        } catch (const js::ThrowCompletion& e) {
            p->call_reporting(reject, js::Value(), js::Args(&e.value, 1));
        }
    });
    return js::Value(cap.promise);
}

}  // namespace

Blob::~Blob() {
    if (hooks) hooks->release_blob(uuid);
}

Blob* make_blob(std::vector<BlobItem> items, uint64_t size, std::u16string type, Blob* blob) {
    if (!blob) blob = new Blob;
    blob->uuid = random_uuid();
    blob->size = size;
    blob->type = std::move(type);
    blob->hooks = &host().hooks;
    blob->hooks->register_blob(blob->uuid, js::to_utf8(blob->type), items);
    return blob;
}

Blob* Blob_construct(std::optional<std::vector<js::Value>> parts, const dict::BlobPropertyBag& options) {
    uint64_t size = 0;
    auto items = process_parts(parts.value_or(std::vector<js::Value>{}), options.endings == u"native", size);
    return make_blob(std::move(items), size, normalise_type(options.type));
}

double Blob_get_size(Blob& self) { return static_cast<double>(self.size); }
std::u16string Blob_get_type(Blob& self) { return self.type; }

// File API's "slice blob": negative offsets count from the end, and the
// new blob's type is only what's given.
Blob* Blob_slice(Blob& self, js::Value start, js::Value end, std::optional<std::u16string> content_type) {
    double size = static_cast<double>(self.size);
    auto relative = [&](std::optional<double> v, double fallback) {
        if (!v) return fallback;
        return *v < 0 ? std::max(size + *v, 0.0) : std::min(*v, size);
    };
    double from = relative(clamp_long_long(start), 0), to = relative(clamp_long_long(end), size);
    auto span = static_cast<uint64_t>(std::max(to - from, 0.0));
    return make_blob({BlobRange{self.uuid, static_cast<uint64_t>(from), span}}, span,
                     content_type ? normalise_type(*content_type) : u"");
}

js::Value Blob_text(Blob& self) {
    std::string uuid = self.uuid;
    return resolved_later([uuid] { return js::Value(js::make_string(utf8_decode(host().hooks.read_blob(uuid)))); });
}

File* File_construct(std::vector<js::Value> bits, std::u16string name, const dict::FilePropertyBag& options) {
    uint64_t size = 0;
    auto items = process_parts(bits, options.endings == u"native", size);
    auto* file = new File;
    file->name = std::move(name);
    file->last_modified = options.lastModified ? std::trunc(*options.lastModified) : now_ms();
    make_blob(std::move(items), size, normalise_type(options.type), file);
    return file;
}

std::u16string File_get_name(File& self) { return self.name; }
double File_get_lastModified(File& self) { return self.last_modified; }

// ---- Blob URLs ----

// File API's "generate a new blob URL": blob:, the origin, and a UUID.
// An opaque origin is written "null", as Chrome writes it.
std::u16string URL_static_createObjectURL(Blob* blob) {
    ScriptHost& p = host();
    std::string url = "blob:" + net::serialise_origin(p.document->url()) + "/" + random_uuid();
    p.hooks.register_blob_url(*net::parse_url(util::widen(url)), blob->uuid);
    return js::to_u16(url);
}

void URL_static_revokeObjectURL(std::u16string url) {
    auto parsed = net::parse_url(to_dom(url));
    if (!parsed || parsed->scheme != "blob") return;
    host().hooks.revoke_blob_url(*parsed);
}

// Fetch's blob(): the body as a blob, its type the reply's MIME type.
js::Value Response_blob(Response& self) {
    if (self.body_used) {
        js::PromiseCapability cap = js::new_promise_capability(js::Value(js::current_realm()->promise_constructor));
        js::Value e(js::make_error(js::ErrorType::TypeError, u"Failed to execute 'blob' on 'Response': body stream already read"));
        js::call(cap.reject, js::Value(), js::Args(&e, 1));
        return js::Value(cap.promise);
    }
    self.body_used = true;
    std::string body = self.body;
    std::u16string type;
    for (const auto& [name, value] : self.headers->list)
        if (name == u"content-type") type = value;
    return resolved_later([body, type] {
        auto size = static_cast<uint64_t>(body.size());
        return wrap(make_blob({body}, size, normalise_type(type)), &kInfo_Blob);
    });
}

}  // namespace bindings
