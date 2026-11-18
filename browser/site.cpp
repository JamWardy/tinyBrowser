#include "browser/site.h"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace browser {

namespace {

constexpr std::string_view kRules[] = {
#include "net/public_suffixes.inc"
};

bool has_rule(const std::string& rule) { return std::binary_search(std::begin(kRules), std::end(kRules), rule); }

}  // namespace

std::string registrable_domain(const std::string& domain) {
    std::vector<std::string_view> labels;
    for (size_t start = 0;;) {
        size_t dot = domain.find('.', start);
        labels.push_back(std::string_view(domain).substr(start, dot - start));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    // The last n labels, joined.
    auto suffix = [&](size_t n) {
        std::string s;
        for (size_t i = labels.size() - n; i < labels.size(); i++) s += (s.empty() ? "" : ".") + std::string(labels[i]);
        return s;
    };
    // The public suffix's length in labels: an exception's rule less its
    // leftmost label, else the longest match, else "*", one label.
    size_t public_labels = 1;
    for (size_t n = 1; n <= labels.size(); n++) {
        if (has_rule("!" + suffix(n))) {
            public_labels = n - 1;
            break;
        }
        if (has_rule(suffix(n)) || (n >= 2 && has_rule("*." + suffix(n - 1)))) public_labels = n;
    }
    if (public_labels >= labels.size()) return "";
    return suffix(public_labels + 1);
}

std::string site_for(const net::Url& url) {
    std::string host = url.host ? serialise_host(*url.host) : "";
    if (url.host)
        if (auto* domain = std::get_if<net::Domain>(&*url.host))
            if (std::string registrable = registrable_domain(domain->name); !registrable.empty()) host = registrable;
    return url.scheme + "://" + host;
}

}  // namespace browser
