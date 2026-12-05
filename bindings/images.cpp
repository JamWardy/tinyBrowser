// The HTML spec's "update the image data" (4.8.4.3.5), for img
// elements: fetching the image, decoding it, and the load and error
// events.

#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "util/utf8.h"

namespace bindings {

namespace {

bool equals_ignoring_case(const std::u32string& a, std::u32string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        char32_t c = a[i] >= 'A' && a[i] <= 'Z' ? a[i] + 0x20 : a[i];
        if (c != b[i]) return false;
    }
    return true;
}

}  // namespace

void ScriptHost::update_image_data(images::ImageElement& image) {
    using images::ImageElement;
    int generation = ++image.generation;
    image.pending = ImageElement::Pending::None;
    auto src = image.attribute(U"src");
    // No src: nothing to fetch, and nothing to tell.
    if (!src) {
        image.state = images::Unavailable{};
        image.current_url.clear();
        image.set_needs_reattach();
        hooks.rendering_needed();
        return;
    }
    auto url = src->empty() ? std::nullopt : net::parse_url(*src, &document->url());
    // An empty or bad URL selects no source: broken, with an error event.
    if (!url) {
        image.state = images::Broken{};
        image.current_url = from_dom(*src);
        image.set_needs_reattach();
        hooks.rendering_needed();
        queue_task([&image, generation] {
            if (image.generation == generation) fire(u"error", image);
        });
        return;
    }
    // The same URL, already shown, is taken from the list of available
    // images without fetching again; load still fires.
    if (std::holds_alternative<images::Available>(image.state) && image.current_url == js::to_u16(url->serialise())) {
        queue_task([&image, generation] {
            if (image.generation == generation) fire(u"load", image);
        });
        return;
    }
    if (image.is_lazy()) {
        image.pending = ImageElement::Pending::Lazy;
        image.set_needs_reattach();
        hooks.rendering_needed();
        return;
    }
    fetch_image(image, *url);
}

void ScriptHost::resume_lazy_load(images::ImageElement& image) {
    auto src = image.attribute(U"src");
    auto url = src ? net::parse_url(*src, &document->url()) : std::nullopt;
    if (image.pending != images::ImageElement::Pending::Lazy || !url) return;
    fetch_image(image, *url);
}

// The fetch is a potential-CORS request for an image, run as a task so
// a script changing src again in this one only fetches the last.
void ScriptHost::fetch_image(images::ImageElement& image, net::Url url) {
    int generation = image.generation;
    image.pending = images::ImageElement::Pending::Fetch;
    image.set_needs_reattach();
    queue_task([this, &image, generation, url] {
        if (image.generation != generation) return;
        net::Request request;
        request.url = url;
        request.origin = net::serialise_origin(document->url());
        request.destination = net::Destination::Image;
        // The crossorigin attribute's states (HTML 2.5.4): missing is No
        // CORS; use-credentials includes them; anything else is
        // Anonymous.
        auto crossorigin = image.attribute(U"crossorigin");
        request.mode = crossorigin ? net::Mode::Cors : net::Mode::NoCors;
        request.credentials = !crossorigin || equals_ignoring_case(*crossorigin, U"use-credentials")
                                  ? net::Credentials::Include
                                  : net::Credentials::SameOrigin;
        std::optional<platform::DecodedFrames> decoded;
        try {
            decoded = platform::decode_image(hooks.fetch(request).body);
        } catch (const net::NetworkError& e) {
            std::printf("Failed to load image %s: %s\n", url.serialise().c_str(), e.what());
            std::fflush(stdout);
        }
        if (image.generation != generation) return;
        image.pending = images::ImageElement::Pending::None;
        image.current_url = js::to_u16(url.serialise());
        if (decoded) image.state = images::Available{images::keep(std::move(*decoded))};
        else image.state = images::Broken{};
        image.frame = 0;
        image.animation_start.reset();
        image.set_needs_reattach();
        hooks.rendering_needed();
        fire(decoded ? u"load" : u"error", image);
        settle_decodes(image);
    });
}

// decode() (4.8.4.3.6): fulfilled once the image is available, rejected
// with an EncodingError if it's broken.
void ScriptHost::settle_decodes(images::ImageElement& image) {
    if (image.pending != images::ImageElement::Pending::None) return;
    auto [from, to] = decodes_.equal_range(&image);
    std::vector<js::ArrayObject*> waiting;
    for (auto it = from; it != to; ++it) waiting.push_back(it->second);
    decodes_.erase(from, to);
    bool available = std::holds_alternative<images::Available>(image.state);
    for (js::ArrayObject* functions : waiting) {
        if (available) {
            call_reporting(functions->elements[0], js::Value(), js::Args());
            continue;
        }
        js::Value error;
        try {
            throw_dom_exception(u"EncodingError", u"The source image cannot be decoded.");
        } catch (const js::ThrowCompletion& e) {
            error = e.value;
        }
        call_reporting(functions->elements[1], js::Value(), js::Args(&error, 1));
    }
}

void ScriptHost::wait_for_decode(images::ImageElement& image, js::ArrayObject* functions) {
    decodes_.emplace(&image, functions);
    if (image.pending == images::ImageElement::Pending::None)
        queue_task([this, &image] { settle_decodes(image); });
}

js::Value HTMLImageElement_decode(images::ImageElement& self) {
    ScriptHost& p = *current_script_host();
    js::PromiseCapability cap = js::new_promise_capability(js::Value(js::current_realm()->promise_constructor));
    p.wait_for_decode(self, js::make_array(js::ValueList{cap.resolve, cap.reject}));
    return js::Value(cap.promise);
}

// ---- HTMLImageElement's attributes ----

namespace {

// An enumerated attribute limited to known values, read ignoring case:
// its keyword, or the default if it's missing or none of them.
std::u16string limited(const dom::Element& e, const std::u32string& name, std::initializer_list<std::u32string_view> known,
                       const char16_t* fallback) {
    auto v = e.attribute(name);
    if (v)
        for (auto k : known)
            if (equals_ignoring_case(*v, k)) return from_dom(std::u32string(k));
    return fallback;
}

}  // namespace

// crossOrigin: null when missing; anonymous unless it's use-credentials.
std::optional<std::u16string> HTMLImageElement_get_crossOrigin(images::ImageElement& self) {
    auto v = self.attribute(U"crossorigin");
    if (!v) return std::nullopt;
    return equals_ignoring_case(*v, U"use-credentials") ? u"use-credentials" : u"anonymous";
}
void HTMLImageElement_set_crossOrigin(images::ImageElement& self, std::optional<std::u16string> value) {
    if (value) self.set_attribute(U"crossorigin", to_dom(*value));
    else self.remove_attribute(U"crossorigin");
}

// width and height: the rendered content box's, else the attribute's,
// else the natural size (4.8.4.3.7).
namespace {
uint32_t dimension(images::ImageElement& self, bool width) {
    if (auto box = current_script_host()->hooks.content_box(self))
        return static_cast<uint32_t>(width ? box->width : box->height);
    if (auto v = self.attribute(width ? U"width" : U"height"))
        if (auto n = forms::non_negative_integer(*v)) return static_cast<uint32_t>(*n);
    const images::Decoded* d = self.decoded();
    return d ? static_cast<uint32_t>(width ? d->image().width : d->image().height) : 0;
}
}  // namespace
uint32_t HTMLImageElement_get_width(images::ImageElement& self) { return dimension(self, true); }
uint32_t HTMLImageElement_get_height(images::ImageElement& self) { return dimension(self, false); }
void HTMLImageElement_set_width(images::ImageElement& self, uint32_t value) {
    self.set_attribute(U"width", to_dom(js::number_to_string(value)));
}
void HTMLImageElement_set_height(images::ImageElement& self, uint32_t value) {
    self.set_attribute(U"height", to_dom(js::number_to_string(value)));
}
uint32_t HTMLImageElement_get_naturalWidth(images::ImageElement& self) {
    const images::Decoded* d = self.decoded();
    return d ? static_cast<uint32_t>(d->image().width) : 0;
}
uint32_t HTMLImageElement_get_naturalHeight(images::ImageElement& self) {
    const images::Decoded* d = self.decoded();
    return d ? static_cast<uint32_t>(d->image().height) : 0;
}
// complete: true with no src or an empty one, or once its request is
// available or broken with nothing pending.
bool HTMLImageElement_get_complete(images::ImageElement& self) {
    auto src = self.attribute(U"src");
    if (!src || src->empty()) return true;
    return self.pending == images::ImageElement::Pending::None &&
           !std::holds_alternative<images::Unavailable>(self.state);
}
std::u16string HTMLImageElement_get_currentSrc(images::ImageElement& self) { return self.current_url; }
std::u16string HTMLImageElement_get_decoding(images::ImageElement& self) {
    return limited(self, U"decoding", {U"sync", U"async", U"auto"}, u"auto");
}
void HTMLImageElement_set_decoding(images::ImageElement& self, std::u16string value) {
    self.set_attribute(U"decoding", to_dom(value));
}
std::u16string HTMLImageElement_get_loading(images::ImageElement& self) {
    return limited(self, U"loading", {U"lazy", U"eager"}, u"eager");
}
void HTMLImageElement_set_loading(images::ImageElement& self, std::u16string value) {
    self.set_attribute(U"loading", to_dom(value));
}

}  // namespace bindings
