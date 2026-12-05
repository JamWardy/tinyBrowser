#pragma once

// The img element: its current image request, as the HTML spec's
// "update the image data" leaves it (as Blink's HTMLImageElement and
// ImageLoader keep it).

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "dom/node.h"
#include "paint/display_list.h"
#include "platform/platform.h"

namespace images {

class ImageElement;

// What runs "update the image data": the document's scripts, which own
// the event loop and the browser's fetch.
class Loader {
public:
    virtual ~Loader() = default;
    virtual void update_image_data(ImageElement& image) = 0;
};

// A decoded image: its frames, each with the id its pixels go to the
// browser under, and how many times they play (0 for forever).
struct Decoded {
    struct Frame {
        paint::ImageId id;
        platform::DecodedImage image;
        double duration;
    };
    std::vector<Frame> frames;
    int plays;
    // Its natural size is its first frame's.
    const platform::DecodedImage& image() const { return frames[0].image; }
};

// The current request's state (HTML 4.8.4.3). A whole reply is read at
// once, so there's no partially available state.
struct Unavailable {};
struct Available {
    std::shared_ptr<const Decoded> decoded;
};
struct Broken {};
using RequestState = std::variant<Unavailable, Available, Broken>;

class ImageElement : public dom::Element {
public:
    using Element::Element;

    RequestState state = Unavailable{};
    std::u16string current_url;
    // What's next for it: nothing, a fetch on its way (the spec's pending
    // request, or its current one while unavailable), or loading="lazy"
    // waiting to come near the viewport.
    enum class Pending { None, Fetch, Lazy } pending = Pending::None;
    // Each update counts up; replies to older ones are dropped.
    int generation = 0;
    // An animated image's frame shown, and when (in ms on the
    // renderer's clock) it started playing, once it has.
    size_t frame = 0;
    std::optional<double> animation_start;

    void attribute_changed(const std::u32string& name) override;
    // Runs "update the image data", if the document has scripts to.
    void update();

    bool is_lazy() const;
    const Decoded* decoded() const;
    // Blink's ImageIsPotentiallyAvailable: shown as an image (loaded, or
    // still on its way) rather than as its fallback.
    bool potentially_available() const;
    // HTML's "represents nothing", as Blink's fallback helper decides it.
    bool represents_nothing() const;
    // Whether its fallback is drawn as a replaced box of its own size,
    // as Blink's TreatImageAsReplaced says: it has a size, and no alt
    // (or the document's in quirks mode).
    bool fallback_as_replaced(bool has_size) const;
};

// A new decoded image's id, unique in this process, and its pixels by
// id while an element holds them.
paint::ImageId next_image_id();
const platform::DecodedImage* pixels(paint::ImageId id);
std::shared_ptr<const Decoded> keep(platform::DecodedFrames image);
// The frame an animation that started `elapsed` ms ago shows, and how
// long until the next; none once it's done.
std::pair<size_t, std::optional<double>> frame_at(const Decoded& decoded, double elapsed);

}  // namespace images
