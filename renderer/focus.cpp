#include "renderer/focus.h"

#include <algorithm>
#include <climits>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "forms/elements.h"

namespace renderer {

namespace {

std::optional<long> tabindex(const dom::Element& e) {
    auto v = e.attribute(U"tabindex");
    if (!v) return std::nullopt;
    size_t i = 0;
    while (i < v->size() && ((*v)[i] == ' ' || (*v)[i] == '\t' || (*v)[i] == '\n')) i++;
    bool negative = i < v->size() && (*v)[i] == '-';
    if (negative || (i < v->size() && (*v)[i] == '+')) i++;
    if (i == v->size() || (*v)[i] < '0' || (*v)[i] > '9') return std::nullopt;
    long n = 0;
    while (i < v->size() && (*v)[i] >= '0' && (*v)[i] <= '9' && n < 1'000'000) n = n * 10 + ((*v)[i++] - '0');
    return negative ? -n : n;
}

void each_element(dom::Node& root, const std::function<void(dom::Element&)>& visit) {
    for (dom::Node* child : root.children()) {
        if (dom::Element* e = child->as_element()) visit(*e);
        each_element(*child, visit);
    }
}

// Shown: it and its flat-tree ancestors have a display.
bool rendered(const dom::Element& e, const css::StyleMap& styles) {
    for (const dom::Element* a = &e; a; a = flat_parent(*a)) {
        auto it = styles.find(a);
        if (it == styles.end() || it->second->display == css::Display::None) return false;
    }
    return true;
}

}  // namespace

dom::Element* flat_parent(const dom::Node& node) {
    dom::Node* parent = node.parent();
    if (!parent) return nullptr;
    if (parent->type() == dom::Node::Type::ShadowRoot) return static_cast<dom::ShadowRoot*>(parent)->host();
    return parent->as_element();
}

bool is_link(const dom::Element& e) { return (e.is_html(U"a") || e.is_html(U"area")) && e.has_attribute(U"href"); }

bool focusable(const dom::Element& e, const css::StyleMap& styles) {
    if (e.shadow_host() || e.document().is_inert(e)) return false;
    bool kind = is_link(e) || dynamic_cast<const forms::ButtonElement*>(&e) ||
                dynamic_cast<const forms::SelectElement*>(&e) ||
                dynamic_cast<const forms::TextAreaElement*>(&e) || tabindex(e).has_value();
    if (auto* input = dynamic_cast<const forms::InputElement*>(&e)) kind = input->type() != forms::InputType::Hidden;
    if (!kind || !rendered(e, styles)) return false;
    return !(forms::can_be_disabled(e) && forms::is_disabled(e));
}

// The sequential focus navigation order: positive tabindexes first, by
// value, then 0 or none in tree order; negative ones are skipped.
dom::Element* tab_target(dom::Document& doc, const css::StyleMap& styles, bool backward) {
    std::vector<std::pair<long, dom::Element*>> order;
    each_element(doc, [&](dom::Element& e) {
        if (!focusable(e, styles)) return;
        long index = tabindex(e).value_or(0);
        if (index >= 0) order.push_back({index, &e});
    });
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        return (a.first == 0 ? LONG_MAX : a.first) < (b.first == 0 ? LONG_MAX : b.first);
    });
    if (order.empty()) return nullptr;
    long current = -1;
    for (size_t i = 0; i < order.size(); i++)
        if (order[i].second == doc.focused()) current = static_cast<long>(i);
    long n = static_cast<long>(order.size());
    long next = current < 0 ? (backward ? n - 1 : 0) : ((current + (backward ? -1 : 1)) % n + n) % n;
    return order[next].second;
}

dom::Element* autofocus_target(dom::Document& doc, const css::StyleMap& styles) {
    dom::Element* found = nullptr;
    each_element(doc, [&](dom::Element& e) {
        if (!found && e.has_attribute(U"autofocus") && focusable(e, styles)) found = &e;
    });
    return found;
}

}  // namespace renderer
