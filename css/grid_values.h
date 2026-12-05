#pragma once

#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "css/parser.h"
#include "css/style.h"

namespace css {

// Turns a non-negative length or percentage, or a math function giving
// one, into its computed value, or nullopt if it isn't one.
using LengthResolver = std::function<std::optional<LengthPercentage>(const ComponentValue&)>;

// The grid properties' grammars, from CSS Grid Layout 1. Each returns
// nullopt for a value that doesn't match, which makes the declaration
// invalid.
std::optional<TrackList> parse_track_list(const std::vector<ComponentValue>& values, const LengthResolver& resolve);
std::optional<std::vector<TrackSize>> parse_track_sizes(const std::vector<ComponentValue>& values,
                                                        const LengthResolver& resolve);
std::optional<GridAreas> parse_grid_areas(const std::vector<ComponentValue>& values);
std::optional<GridLine> parse_grid_line(const std::vector<ComponentValue>& values);
// grid-auto-flow: whether by column, and whether dense.
std::optional<std::pair<bool, bool>> parse_auto_flow(const std::vector<ComponentValue>& values);

// Splits values at top-level "/" delimiters, as the grid shorthands do.
std::vector<std::vector<ComponentValue>> split_at_slashes(const std::vector<ComponentValue>& values);

}  // namespace css
