#pragma once

// Computed values part way between two (CSS Values 4 section 3, CSS
// Transitions 1 section 4 and the properties' "Animation type"), by
// each property's value type.

#include "css/properties.h"

namespace css {

// The property's value at progress t from a's to b's, into out; false
// if its values can't be combined, so it's discrete: a's before t = 0.5,
// b's after.
bool interpolate(PropertyId id, const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out);
// Discrete, or in values that can't be combined: CSS Transitions 1's
// "not transitionable".
bool transitionable(PropertyId id, const ComputedStyle& a, const ComputedStyle& b);
// Whether it has an animation type other than discrete: what
// transition-property: all covers.
bool interpolable(PropertyId id);
bool property_equal(PropertyId id, const ComputedStyle& a, const ComputedStyle& b);
// The property's value from one style into another.
inline void copy_property(PropertyId id, ComputedStyle& to, const ComputedStyle& from) { apply_inherited(id, to, from); }

}  // namespace css
