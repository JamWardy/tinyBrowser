#pragma once

// The bubble under a control that failed validation, with its message.

#include <string>

#include "forms/elements.h"
#include "layout/box.h"
#include "paint/display_list.h"

namespace renderer {

struct ValidationBubble {
    forms::Control* control;
    std::u32string message;

    // Under the control's box: a warning sign and the message, in a
    // white box.
    void paint(const layout::BlockBox& box, paint::DisplayList& list) const;
};

}  // namespace renderer
