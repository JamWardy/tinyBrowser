#pragma once

// The browser's network thread: Fetch runs there, one request at a time,
// so the window never waits on a socket.

#include <functional>

#include "build/ipc/page.h"
#include "net/fetch.h"

namespace browser {

// Fetches the request on the network thread, with the browser's blobs,
// then calls done with the result on the main queue.
void fetch(net::Request request, const net::BlobStore& blobs, std::function<void(ipc::FetchResult)> done);

}  // namespace browser
