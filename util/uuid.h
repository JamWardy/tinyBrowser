#pragma once

#include <string>

namespace util {

// A random (version 4) UUID, as the File API's blob URLs and the
// browser's and renderers' blob ids use.
std::string random_uuid();

}  // namespace util
