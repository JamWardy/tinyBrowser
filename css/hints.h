#pragma once

#include <vector>

#include "css/parser.h"
#include "dom/node.h"

namespace css {

// An element's presentational hints, from the old attributes DESIGN.md
// lists, as declarations the cascade puts at author level with zero
// specificity.
std::vector<Declaration> presentational_hints(const dom::Element& element);

}  // namespace css
