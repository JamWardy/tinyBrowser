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

namespace {

ChangeObserver* observer_for(const Node& node) {
    ChangeObserver* o = node.document().change_observer;
    return o && node.is_connected() ? o : nullptr;
}

}  // namespace

void Node::insert_before(Node* child, Node* before) {
    assert(!child->parent_);
    auto at = before ? std::find(children_.begin(), children_.end(), before) : children_.end();
    children_.insert(at, child);
    child->parent_ = this;
    if (ChangeObserver* o = observer_for(*this)) o->child_inserted(*this, *child);
    children_changed();
}

void Node::remove_child(Node* child) {
    auto it = std::find(children_.begin(), children_.end(), child);
    assert(it != children_.end());
    ChangeObserver* o = observer_for(*this);
    bool was_connected = is_connected();
    children_.erase(it);
    child->parent_ = nullptr;
    // What leaves the document leaves its top layer at once.
    if (was_connected) {
        std::vector<Element*> gone;
        for (Element* e : document().top_layer())
            if (!e->is_connected()) gone.push_back(e);
        for (Element* e : gone) {
            document().remove_from_top_layer(*e);
            e->left_top_layer_on_removal();
        }
    }
    if (o) o->child_removed(*this);
    children_changed();
}

bool Document::in_top_layer(const Element& element) const {
    return std::find(top_layer_.begin(), top_layer_.end(), &element) != top_layer_.end();
}

void Document::add_to_top_layer(Element& element) {
    remove_from_top_layer(element);
    top_layer_.push_back(&element);
    if (change_observer) change_observer->top_layer_changed(element);
}

void Document::remove_from_top_layer(Element& element) {
    auto it = std::find(top_layer_.begin(), top_layer_.end(), &element);
    if (it == top_layer_.end()) return;
    top_layer_.erase(it);
    if (change_observer) change_observer->top_layer_changed(element);
}

bool Document::is_inert(const Node& node) const {
    const Element* dialog = blocking_dialog();
    if (!dialog) return false;
    for (const Node* n = &node; n; n = n->flat_parent())
        if (n == dialog) return false;
    return true;
}

void Text::set_data(std::u32string d) {
    data = std::move(d);
    if (ChangeObserver* o = observer_for(*this)) o->text_changed(*this);
    if (parent()) parent()->children_changed();
}

Node* Node::flat_parent() const {
    if (type_ == Type::ShadowRoot) return static_cast<const ShadowRoot*>(this)->host();
    return parent_;
}

void Node::set_needs_style_recalc(StyleChange change) {
    if (change > style_change) style_change = change;
    for (Node* n = flat_parent(); n && !n->child_needs_style_recalc; n = n->flat_parent())
        n->child_needs_style_recalc = true;
}

void Node::set_needs_reattach() {
    needs_reattach = true;
    for (Node* n = flat_parent(); n && !n->child_needs_reattach; n = n->flat_parent()) n->child_needs_reattach = true;
}

void Node::adopt(Document* document) {
    document_ = document;
    for (Node* c : children_) c->adopt(document);
    if (Element* e = as_element(); e && e->shadow_root()) e->shadow_root()->adopt(document);
}

bool Node::is_connected() const {
    const Node* n = this;
    while (n->parent_) n = n->parent_;
    if (n->type_ == Type::ShadowRoot) return static_cast<const ShadowRoot*>(n)->host()->is_connected();
    return n->type_ == Type::Document;
}

EventTarget* Node::event_parent() {
    if (!parent_) return nullptr;
    if (parent_->type_ == Type::ShadowRoot) return static_cast<ShadowRoot*>(parent_)->host();
    return parent_;
}

void Element::set_attribute(const std::u32string& name, const std::u32string& value) {
    std::optional<std::u32string> old;
    for (auto& a : attributes_)
        if (a.ns == Namespace::None && a.local_name == name) {
            old = a.value;
            a.value = value;
            break;
        }
    if (!old) attributes_.push_back({Namespace::None, U"", name, value});
    if (ChangeObserver* o = observer_for(*this)) o->attribute_changed(*this, name, old);
    attribute_changed(name);
}

void Element::remove_attribute(const std::u32string& name) {
    auto old = attribute(name);
    if (!old) return;
    std::erase_if(attributes_, [&](const Attribute& a) { return a.ns == Namespace::None && a.local_name == name; });
    if (ChangeObserver* o = observer_for(*this)) o->attribute_changed(*this, name, old);
    attribute_changed(name);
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
