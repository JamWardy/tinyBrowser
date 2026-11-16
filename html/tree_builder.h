#pragma once

#include <memory>
#include <string>

#include "dom/node.h"
#include "net/url.h"

namespace html {

// What the browser does while a page is parsed. With hooks, scripting is
// enabled: noscript's contents are text, and each script element is
// handed over as its end tag is reached, so it can run there.
class ParseHooks {
public:
    virtual ~ParseHooks() = default;
    // Before anything's parsed into it, so scripts have a document.
    virtual void document_created(dom::Document& document) = 0;
    // A script element's end tag: the parser waits while it runs.
    virtual void script_end_tag(dom::Element& script) = 0;
};

// Parses a page's preprocessed text into a new document, with the HTML
// spec's tokeniser and tree construction.
std::unique_ptr<dom::Document> parse(std::u32string input, net::Url url, ParseHooks* hooks = nullptr);

// The HTML fragment parsing algorithm (13.4): the nodes text parses into
// as the children of a context element, owned by the context's
// document.
std::vector<dom::Node*> parse_fragment(dom::Element& context, std::u32string input);

}  // namespace html
