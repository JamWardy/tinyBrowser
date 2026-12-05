#include "images/image_element.h"

#include <cmath>
#include <map>

namespace images {

namespace {

std::map<paint::ImageId, std::weak_ptr<const Decoded>>& live() {
    static std::map<paint::ImageId, std::weak_ptr<const Decoded>> map;
    return map;
}

}  // namespace

paint::ImageId next_image_id() {
    static paint::ImageId next = 1;
    return next++;
}

std::shared_ptr<const Decoded> keep(platform::DecodedFrames image) {
    auto* d = new Decoded{{}, image.plays};
    for (auto& f : image.frames) d->frames.push_back({next_image_id(), std::move(f.image), f.duration});
    auto decoded = std::shared_ptr<const Decoded>(d, [](const Decoded* d) {
        for (const auto& f : d->frames) live().erase(f.id);
        delete d;
    });
    for (const auto& f : d->frames) live()[f.id] = decoded;
    return decoded;
}

const platform::DecodedImage* pixels(paint::ImageId id) {
    auto it = live().find(id);
    if (it == live().end()) return nullptr;
    auto decoded = it->second.lock();
    if (!decoded) return nullptr;
    for (const auto& f : decoded->frames)
        if (f.id == id) return &f.image;
    return nullptr;
}

std::pair<size_t, std::optional<double>> frame_at(const Decoded& decoded, double elapsed) {
    double total = 0;
    for (const auto& f : decoded.frames) total += f.duration;
    if (decoded.frames.size() < 2 || total <= 0) return {0, std::nullopt};
    // Done: its last frame stays.
    if (decoded.plays > 0 && elapsed >= total * decoded.plays) return {decoded.frames.size() - 1, std::nullopt};
    double t = std::fmod(elapsed, total);
    for (size_t i = 0; i < decoded.frames.size(); i++) {
        if (t < decoded.frames[i].duration) return {i, decoded.frames[i].duration - t};
        t -= decoded.frames[i].duration;
    }
    return {decoded.frames.size() - 1, std::nullopt};
}

// The attributes whose change is a "relevant mutation" (HTML 4.8.4.3.5);
// srcset and sizes are among them, but tinybrowser has no srcset.
void ImageElement::attribute_changed(const std::u32string& name) {
    if (name == U"src" || name == U"crossorigin" || name == U"referrerpolicy") {
        update();
    } else if (name == U"loading" && pending == Pending::Lazy) {
        // Set to eager, a waiting image loads at once.
        if (!is_lazy()) update();
    }
}

void ImageElement::update() {
    if (auto* loader = document().image_loader) loader->update_image_data(*this);
}

// The loading attribute's Lazy state, matched ignoring ASCII case.
bool ImageElement::is_lazy() const {
    auto loading = attribute(U"loading");
    if (!loading || loading->size() != 4) return false;
    std::u32string lower = *loading;
    for (char32_t& c : lower) c = c >= 'A' && c <= 'Z' ? c + 0x20 : c;
    return lower == U"lazy";
}

const Decoded* ImageElement::decoded() const {
    auto* a = std::get_if<Available>(&state);
    return a ? a->decoded.get() : nullptr;
}

bool ImageElement::potentially_available() const {
    return std::holds_alternative<Available>(state) || pending != Pending::None;
}

bool ImageElement::represents_nothing() const {
    auto alt = attribute(U"alt");
    bool src_set = has_attribute(U"src");
    if (src_set) return alt && alt->empty();
    return !alt || alt->empty();
}

bool ImageElement::fallback_as_replaced(bool has_size) const {
    return has_size && (document().mode() == dom::Document::Mode::Quirks || !has_attribute(U"alt"));
}

}  // namespace images
