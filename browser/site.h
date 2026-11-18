#pragma once

// Sites: what a renderer is locked to.

#include <string>

#include "net/url.h"

namespace browser {

// The registrable domain of a domain, by the Public Suffix List, or ""
// if it has none, such as "localhost" or "co.uk".
std::string registrable_domain(const std::string& domain);

// The URL's scheme and registrable domain, with no port:
// "http://example.co.uk". A host with no registrable domain is its own.
std::string site_for(const net::Url& url);

}  // namespace browser
