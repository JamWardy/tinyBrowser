#pragma once

// Which elements can take focus, and where Tab and autofocus send it.

#include "css/cascade.h"
#include "dom/node.h"

namespace renderer {

// The flat tree's parent: a shadow root's is its host.
dom::Element* flat_parent(const dom::Node& node);

bool is_link(const dom::Element& e);

// The HTML spec's focusable areas, less what isn't shown or is disabled.
bool focusable(const dom::Element& e, const css::StyleMap& styles);

// Where Tab, or Shift-Tab when backward, moves focus from the focused
// element; null if nothing is focusable.
dom::Element* tab_target(dom::Document& doc, const css::StyleMap& styles, bool backward);

// The first focusable element with autofocus, if any.
dom::Element* autofocus_target(dom::Document& doc, const css::StyleMap& styles);

}  // namespace renderer
