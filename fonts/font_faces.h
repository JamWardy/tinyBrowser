#pragma once

// A document's web fonts: its @font-face rules' faces, loaded when text
// needs them, and the font matching that picks one for a style (CSS
// Fonts 4 sections 4 and 5), as Blink's CSSFontSelector and
// FontFaceSet do.

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "css/cascade.h"
#include "paint/display_list.h"

namespace fonts {

class FontFaces {
public:
    // Fetches the first of the URLs that answers, giving its bytes, or
    // nullopt if none does. Set by the renderer.
    using Fetch = std::function<void(std::vector<std::string> urls, std::function<void(std::optional<std::string>)>)>;
    Fetch fetch;
    // A face loaded, failed or reached a new period: text needs laying
    // out again.
    std::function<void()> changed;

    // The sheets' faces, in order; one the last sheets had too keeps its
    // load.
    void update(const std::vector<const css::StyleSheet*>& sheets);

    // The font for a style's families, size, weight and style: for each
    // family in turn, its @font-face faces if it has any, else an
    // installed family of that name.
    paint::FontId font_for(const css::ComputedStyle& style);

    // A loaded web font's bytes, for the browser.
    const std::string& data_of(int web_font) const;

private:
    enum class State { Unloaded, Loading, Loaded, Failed };
    // How long it's been loading: Blink's phases, past the spec's 100ms
    // and 3s.
    enum class Phase { Started, ShortLimit, LongLimit };
    // font-display's periods (section 4.9).
    enum class Period { Block, Swap, Failure };
    struct Face {
        css::FontFaceRule rule;
        std::vector<std::string> urls;  // the sources, resolved
        State state = State::Unloaded;
        Phase phase = Phase::Started;
        std::optional<int> web_font;
        std::string data;
    };

    std::optional<paint::FontId> family_font(const css::ComputedStyle& s, size_t index, bool hidden);
    Face* match(const std::u32string& family, int weight, bool italic);
    void load(const std::shared_ptr<Face>& face);
    Period period(const Face& face) const;
    void face_changed();

    std::vector<std::shared_ptr<Face>> faces_;
    std::map<std::tuple<std::vector<std::u32string>, double, int, bool, unsigned>, paint::FontId> cache_;
};

// The renderer's current document's, which layout finds fonts with.
void set_current(FontFaces* faces);
paint::FontId font_of(const css::ComputedStyle& style);

}  // namespace fonts
