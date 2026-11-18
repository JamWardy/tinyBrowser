#pragma once

namespace renderer {

// The renderer process's main: sandboxes itself, then shows the pages the
// browser commits to it, over the socket on fd 3. Never returns.
[[noreturn]] void run(bool print_bytecode);

}  // namespace renderer
