#pragma once

#include "css/animations.h"

namespace bindings {

// An animation's or transition's event, as AnimationEvent or
// TransitionEvent, at its element.
void fire_animation_event(const css::AnimationEvent& event);

}  // namespace bindings
