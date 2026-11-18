#pragma once

#include "net/http.h"

namespace browser {

// The browser process's main: opens the window on the request's page and
// runs until the user quits.
void run(net::Request request, bool print_bytecode);

}  // namespace browser
