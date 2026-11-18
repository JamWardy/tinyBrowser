// tinybrowser URL: opens a window on the page. The same binary, run as
// tinybrowser --type=renderer, is a renderer process the browser starts.

#include <cstdio>
#include <string>
#include <vector>

#include "browser/browser.h"
#include "net/url.h"
#include "renderer/renderer.h"
#include "util/utf8.h"

int main(int argc, char** argv) {
    std::vector<const char*> addresses;
    bool print_bytecode = false, is_renderer = false;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--print-bytecode") print_bytecode = true;
        else if (arg == "--type=renderer") is_renderer = true;
        else addresses.push_back(argv[i]);
    }
    if (is_renderer) renderer::run(print_bytecode);
    const char* address = addresses.size() == 1 ? addresses[0] : nullptr;
    if (!address) {
        std::fprintf(stderr, "usage: tinybrowser [--print-bytecode] URL\n");
        return 2;
    }
    auto url = net::parse_url(util::utf8_decode(address));
    if (!url) {
        std::fprintf(stderr, "tinybrowser: not a URL: %s\n", address);
        return 1;
    }
    net::Request request;
    request.url = *url;
    browser::run(request, print_bytecode);
    return 0;
}
