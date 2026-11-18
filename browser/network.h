#pragma once

// The browser's network thread: Fetch runs there, one request at a time,
// so the window never waits on a socket.

#include <functional>
#include <optional>
#include <string>

#include "net/http.h"

namespace browser {

struct FetchResult {
    std::optional<net::Response> response;
    std::string error;  // when there's no response
    bool cors = false;  // whether it was CORS that blocked it
};

// Fetches the request on the network thread, then calls done with the
// result on the main queue.
void fetch(net::Request request, std::function<void(FetchResult)> done);

}  // namespace browser
