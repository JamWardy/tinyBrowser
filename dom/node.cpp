#include "dom/node.h"

#include <algorithm>
#include <cassert>

namespace dom {

Node* Node::previous_sibling() const {
    if (!parent_) return nullptr;
    const auto& siblings = parent_->children_;
    auto it = std::find(siblings.begin(), siblings.end(), this);
    return it == siblings.begin() ? nullptr : *(it - 1);
}

void Node::insert_before(Node* child, Node* before) {
    assert(!child->parent_);
    auto at = before ? std::find(children_.begin(), children_.end(), before) : children_.end();
    children_.insert(at, child);
    child->parent_ = this;
}

void Node::remove_child(Node* child) {
    auto it = std::find(children_.begin(), children_.end(), child);
    assert(it != children_.end());
    children_.erase(it);
    child->parent_ = nullptr;
}

bool Node::is_inclusive_ancestor_of(const Node* node) const {
    for (; node; node = node->parent_)
        if (node == this) return true;
    return false;
}

Element* Node::as_element() {
    return type_ == Type::Element ? static_cast<Element*>(this) : nullptr;
}

const Element* Node::as_element() const {
    return type_ == Type::Element ? static_cast<const Element*>(this) : nullptr;
}

Element* Node::shadow_host() const {
    const Node* n = this;
    while (n->parent_) n = n->parent_;
    return n->type_ == Type::ShadowRoot ? static_cast<const ShadowRoot*>(n)->host() : nullptr;
}

ShadowRoot* Element::attach_shadow() {
    if (!shadow_root_) shadow_root_ = document().create<ShadowRoot>(this);
    return shadow_root_;
}

std::optional<std::u32string> Element::attribute(std::u32string_view name) const {
    for (const auto& a : attributes_)
        if (a.ns == Namespace::None && a.local_name == name) return a.value;
    return std::nullopt;
}

Element* Document::document_element() const {
    for (Node* child : children())
        if (Element* e = child->as_element()) return e;
    return nullptr;
}

namespace {

const Element* find_title(const Node* node) {
    if (const Element* e = node->as_element(); e && e->is_html(U"title")) return e;
    for (const Node* child : node->children())
        if (const Element* found = find_title(child)) return found;
    return nullptr;
}

bool is_ascii_whitespace(char32_t c) {
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

}  // namespace

std::u32string Document::title() const {
    const Element* title = find_title(this);
    if (!title) return {};
    std::u32string text;
    for (const Node* child : title->children())
        if (child->type() == Type::Text) text += static_cast<const Text*>(child)->data;

    std::u32string out;
    for (char32_t c : text) {
        if (!is_ascii_whitespace(c))
            out += c;
        else if (!out.empty() && out.back() != ' ')
            out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

}  // namespace dom
