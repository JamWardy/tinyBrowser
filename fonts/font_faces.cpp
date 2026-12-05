#include "fonts/font_faces.h"

#include <algorithm>

#include "net/url.h"
#include "platform/platform.h"
#include "util/utf8.h"

namespace fonts {

namespace {

FontFaces* g_current = nullptr;

bool same_family(const std::u32string& a, const std::u32string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        char32_t x = a[i] >= 'A' && a[i] <= 'Z' ? a[i] + 0x20 : a[i];
        char32_t y = b[i] >= 'A' && b[i] <= 'Z' ? b[i] + 0x20 : b[i];
        if (x != y) return false;
    }
    return true;
}

}  // namespace

void set_current(FontFaces* faces) { g_current = faces; }

paint::FontId font_of(const css::ComputedStyle& s) {
    if (g_current) return g_current->font_for(s);
    return platform::font_for(s.font_family, s.font_size, s.font_weight, s.italic, false, s.font_variant_numeric);
}

void FontFaces::update(const std::vector<const css::StyleSheet*>& sheets) {
    std::vector<std::shared_ptr<Face>> next;
    for (const css::StyleSheet* sheet : sheets) {
        auto base = net::parse_url(util::utf8_decode(sheet->base_url));
        for (const css::FontFaceRule& rule : sheet->font_faces) {
            std::vector<std::string> urls;
            for (const auto& source : rule.sources)
                if (auto url = net::parse_url(source, base ? &*base : nullptr)) urls.push_back(url->serialise());
            auto same = std::find_if(faces_.begin(), faces_.end(),
                                     [&](const auto& f) { return f->rule == rule && f->urls == urls; });
            if (same != faces_.end()) {
                next.push_back(*same);
            } else {
                auto face = std::make_shared<Face>();
                face->rule = rule;
                face->urls = std::move(urls);
                next.push_back(face);
            }
        }
    }
    if (next != faces_) cache_.clear();
    faces_ = std::move(next);
}

const std::string& FontFaces::data_of(int web_font) const {
    static const std::string none;
    for (const auto& f : faces_)
        if (f->web_font == web_font) return f->data;
    return none;
}

// Blink's periods for each font-display value, with the spec's
// recommended 100ms and 3s: auto is block.
FontFaces::Period FontFaces::period(const Face& face) const {
    using D = css::FontFaceRule::Display;
    switch (face.rule.display) {
    case D::Auto:
    case D::Block: return face.phase == Phase::LongLimit ? Period::Swap : Period::Block;
    case D::Swap: return Period::Swap;
    case D::Fallback:
        return face.phase == Phase::Started ? Period::Block : face.phase == Phase::ShortLimit ? Period::Swap
                                                                                            : Period::Failure;
    case D::Optional: return face.phase == Phase::Started ? Period::Block : Period::Failure;
    }
    return Period::Swap;
}

void FontFaces::face_changed() {
    cache_.clear();
    if (changed) changed();
}

void FontFaces::load(const std::shared_ptr<Face>& face) {
    face->state = State::Loading;
    std::weak_ptr<Face> weak = face;
    // Past each limit, a face still loading may change period; one in
    // its failure period has failed for good.
    auto at_limit = [this, weak](Phase phase) {
        return [this, weak, phase] {
            auto f = weak.lock();
            if (!f || f->state != State::Loading) return;
            f->phase = phase;
            if (period(*f) == Period::Failure) f->state = State::Failed;
            face_changed();
        };
    };
    platform::schedule(0.1, at_limit(Phase::ShortLimit));
    platform::schedule(3, at_limit(Phase::LongLimit));
    if (!fetch) return;
    fetch(face->urls, [this, weak](std::optional<std::string> data) {
        auto f = weak.lock();
        if (!f || f->state != State::Loading) return;
        std::optional<int> id = data ? platform::add_web_font(*data) : std::nullopt;
        if (id) {
            f->state = State::Loaded;
            f->web_font = id;
            f->data = std::move(*data);
        } else {
            f->state = State::Failed;
        }
        face_changed();
    });
}

// Section 5.2's steps for a family's faces: by style, italic wanting
// italic, then oblique, then normal, and normal the other way round;
// then by weight, a face whose range holds it, else the nearest in the
// direction the spec gives.
FontFaces::Face* FontFaces::match(const std::u32string& family, int weight, bool italic) {
    using S = css::FontFaceRule::Style;
    std::vector<Face*> in_family;
    for (const auto& f : faces_)
        if (same_family(f->rule.family, family)) in_family.push_back(f.get());
    if (in_family.empty()) return nullptr;
    std::vector<S> order = italic ? std::vector<S>{S::Italic, S::Oblique, S::Normal}
                                  : std::vector<S>{S::Normal, S::Oblique, S::Italic};
    std::vector<Face*> styled;
    for (S style : order) {
        for (Face* f : in_family)
            if (f->rule.style == style) styled.push_back(f);
        if (!styled.empty()) break;
    }
    auto range = [](const Face* f) { return f->rule.weight.value_or(std::pair{400, 400}); };
    for (Face* f : styled)
        if (range(f).first <= weight && weight <= range(f).second) return f;
    // The nearest above (lowest start) or below (highest end), within
    // limits.
    auto above = [&](int limit) -> Face* {
        Face* best = nullptr;
        for (Face* f : styled)
            if (range(f).first > weight && range(f).first <= limit && (!best || range(f).first < range(best).first))
                best = f;
        return best;
    };
    auto below = [&]() -> Face* {
        Face* best = nullptr;
        for (Face* f : styled)
            if (range(f).second < weight && (!best || range(f).second > range(best).second)) best = f;
        return best;
    };
    Face* found = nullptr;
    if (weight >= 400 && weight <= 500) {
        found = above(500);
        if (!found) found = below();
        if (!found) found = above(1000);
    } else if (weight < 400) {
        found = below();
        if (!found) found = above(1000);
    } else {
        found = above(1000);
        if (!found) found = below();
    }
    return found;
}

// The font from the family at index on, or nullopt if none there is
// available.
std::optional<paint::FontId> FontFaces::family_font(const css::ComputedStyle& s, size_t index, bool hidden) {
    for (size_t i = index; i < s.font_family.size(); i++) {
        const css::FontFamily& family = s.font_family[i];
        Face* face = family.generic ? nullptr : match(family.name, s.font_weight, s.italic);
        if (!face) {
            if (family.generic || platform::family_installed(family.name))
                return platform::font_for({family}, s.font_size, s.font_weight, s.italic, hidden, s.font_variant_numeric);
            continue;
        }
        if (face->state == State::Unloaded)
            for (const auto& f : faces_)
                if (f.get() == face) load(f);
        if (face->state == State::Loaded) {
            // The weight axis is set within the face's weight range.
            int weight = s.font_weight;
            if (face->rule.weight) weight = std::clamp(weight, face->rule.weight->first, face->rule.weight->second);
            return platform::web_font_for(*face->web_font, s.font_size, weight, s.font_variant_numeric);
        }
        if (face->state == State::Failed) continue;
        // Loading: the rest of the families stand in, invisible in the
        // block period.
        Period p = period(*face);
        if (p == Period::Failure) {
            face->state = State::Failed;
            continue;
        }
        auto fallback = family_font(s, i + 1, hidden || p == Period::Block);
        return fallback ? *fallback
                        : platform::font_for({}, s.font_size, s.font_weight, s.italic, hidden || p == Period::Block,
                                             s.font_variant_numeric);
    }
    return std::nullopt;
}

paint::FontId FontFaces::font_for(const css::ComputedStyle& s) {
    std::vector<std::u32string> families;
    for (const auto& f : s.font_family) families.push_back((f.generic ? U"g:" : U"n:") + f.name);
    auto key = std::make_tuple(std::move(families), s.font_size, s.font_weight, s.italic, s.font_variant_numeric);
    if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    auto font = family_font(s, 0, false);
    paint::FontId id =
        font ? *font : platform::font_for({}, s.font_size, s.font_weight, s.italic, false, s.font_variant_numeric);
    cache_[key] = id;
    return id;
}

}  // namespace fonts
