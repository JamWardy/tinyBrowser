#pragma once

// The HTML spec's form submission algorithm (section 4.10.22), less its
// events, which come with scripts.

#include <optional>
#include <string>
#include <vector>

#include "forms/elements.h"
#include "net/http.h"

namespace forms {

struct Entry {
    std::u32string name, value;
};

// Constructing the entry list (4.10.22.4), for a submitter or none.
std::vector<Entry> entry_list(const FormElement& form, const dom::Element* submitter);

// The request submitting the form makes, or nullopt where it navigates
// nowhere: a bad action URL, or method=dialog.
std::optional<net::Request> submission_request(const FormElement& form, const dom::Element* submitter);
// The same, with an entry list already constructed.
std::optional<net::Request> submission_request(const FormElement& form, const dom::Element* submitter,
                                               std::vector<Entry> entries);

// Runs the reset algorithm of each of the form's controls.
void reset_form(const FormElement& form);

// The URL spec's application/x-www-form-urlencoded serialiser.
std::string urlencode(const std::vector<Entry>& entries);

}  // namespace forms
