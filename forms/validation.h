#pragma once

// Constraint validation, as the HTML spec's section 4.10.21 defines it,
// with Chrome's messages.

#include <string>

#include "forms/elements.h"

namespace forms {

// The validity states a control can be suffering from; patternMismatch
// waits for regular expressions.
struct Validity {
    bool value_missing = false;
    bool type_mismatch = false;
    bool too_long = false;
    bool too_short = false;
    bool range_underflow = false;
    bool range_overflow = false;
    bool step_mismatch = false;
    bool bad_input = false;
    bool custom_error = false;
    bool valid() const {
        return !value_missing && !type_mismatch && !too_long && !too_short && !range_underflow &&
               !range_overflow && !step_mismatch && !bad_input && !custom_error;
    }
};

// A candidate for constraint validation: not barred, as hidden inputs,
// buttons that don't submit, and disabled and read-only controls are.
bool is_candidate(const Control& control);
Validity validity(const Control& control);
// Chrome's message for the control's first failing state.
std::u32string validation_message(const Control& control);

}  // namespace forms
