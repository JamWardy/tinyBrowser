#pragma once

// Media queries (Media Queries 5): @media's condition, parsed once and
// evaluated against the window as it is.

#include <memory>
#include <vector>

#include "css/parser.h"

namespace css {

// What media queries are asked about.
struct MediaValues {
    double width = 0, height = 0;  // the viewport's
    bool reduced_motion = false;   // macOS's Reduce motion
    bool operator==(const MediaValues&) const = default;
};

struct MediaQueryList;

// A media query list from an @media prelude: each query that doesn't
// parse is "not all" (section 3.2).
std::shared_ptr<const MediaQueryList> parse_media_query_list(const std::vector<ComponentValue>& prelude);
bool matches(const MediaQueryList& list, const MediaValues& values);

}  // namespace css
