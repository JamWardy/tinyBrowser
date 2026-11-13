#pragma once

#include <memory>
#include <string>

#include "dom/node.h"
#include "net/url.h"

namespace html {

// Parses a page's preprocessed text into a new document, with the HTML
// spec's tokeniser and tree construction.
std::unique_ptr<dom::Document> parse(std::u32string input, net::Url url);

}  // namespace html
