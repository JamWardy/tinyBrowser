#pragma once

#include <vector>

#include "bindings/objects.h"
#include "forms/elements.h"

namespace bindings {

// A file input's new selected files, as the user chose them: its
// FileList, then input and change in a task (HTML 4.10.5.1.18).
void select_files(forms::InputElement& input, const std::vector<ChosenFile>& files);

}  // namespace bindings
