// The DOM Standard's node operations, for the bindings: tree mutation
// (4.2.3), finding nodes, attributes, live collections, and HTML's
// serialising and fragment parsing for innerHTML.

#include <algorithm>
#include <map>

#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "css/selectors.h"
#include "html/tree_builder.h"

namespace bindings {

dom::Node* node_next_sibling(dom::Node& n);

namespace {

using dom::Node;
using Type = dom::Node::Type;

std::u32string lowered(std::u32string s) {
    for (char32_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

bool is_space(char32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

std::vector<std::u32string> split_space(const std::u32string& s) {
    std::vector<std::u32string> out;
    std::u32string token;
    for (char32_t c : s) {
        if (is_space(c)) {
            if (!token.empty()) out.push_back(token);
            token.clear();
        } else {
            token += c;
        }
    }
    if (!token.empty()) out.push_back(token);
    return out;
}

void each_descendant(Node& root, const std::function<void(Node&)>& visit) {
    for (Node* c : root.children()) {
        visit(*c);
        each_descendant(*c, visit);
    }
}

NodeList* node_list(std::function<std::vector<Node*>()> nodes) {
    auto* l = new NodeList;
    l->nodes = std::move(nodes);
    return l;
}

HTMLCollection* collection(std::function<std::vector<dom::Element*>()> elements) {
    auto* c = new HTMLCollection;
    c->elements = std::move(elements);
    return c;
}

std::vector<dom::Element*> descendant_elements(Node& root, const std::function<bool(dom::Element&)>& filter) {
    std::vector<dom::Element*> out;
    each_descendant(root, [&](Node& n) {
        if (dom::Element* e = n.as_element(); e && filter(*e)) out.push_back(e);
    });
    return out;
}

css::SelectorList parse_selectors(const std::u16string& text, const char* method, const char* on) {
    auto list = css::parse_selector_list(css::parse_component_values(to_dom(text)));
    if (!list || list->empty())
        throw_dom_exception(u"SyntaxError", js::to_u16(std::string("Failed to execute '") + method + "' on '" + on + "': '") +
                                                text + u"' is not a valid selector.");
    return *list;
}

bool matches_any(const css::SelectorList& list, const dom::Element& e) {
    for (const auto& s : list)
        if (css::matches(s, e, false)) return true;
    return false;
}

void inserted(Node& node) {
    if (node.is_connected() && current_script_host()) current_script_host()->node_inserted(node);
}

// ---- Mutation (DOM 4.2.3) ----

bool is_host_including_inclusive_ancestor(const Node* a, const Node* b) {
    for (const Node* n = b; n; n = n->parent() ? n->parent() : (n->type() == Type::ShadowRoot ? static_cast<const dom::ShadowRoot*>(n)->host() : nullptr))
        if (n == a) return true;
    return false;
}

// Ensure pre-insertion validity (4.2.3).
void check_pre_insert(Node& parent, Node& node, Node* child) {
    if (parent.type() != Type::Document && parent.type() != Type::DocumentFragment && parent.type() != Type::Element)
        throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'insertBefore' on 'Node': This node type does not support this method.");
    if (is_host_including_inclusive_ancestor(&node, &parent))
        throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'appendChild' on 'Node': The new child element contains the parent.");
    if (child && child->parent() != &parent)
        throw_dom_exception(u"NotFoundError", u"Failed to execute 'insertBefore' on 'Node': The node before which the new node is to be inserted is not a child of this node.");
    Type t = node.type();
    if (t == Type::Document || t == Type::ShadowRoot)
        throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'appendChild' on 'Node': Nodes of type '#document' may not be inserted inside nodes of type '#document'.");
    if (parent.type() == Type::Document) {
        if (t == Type::Text)
            throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'appendChild' on 'Node': Nodes of type '#text' may not be inserted inside nodes of type '#document'.");
        if (t == Type::Element && static_cast<dom::Document&>(parent).document_element())
            throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'appendChild' on 'Node': Only one element on document allowed.");
    } else if (t == Type::DocumentType) {
        throw_dom_exception(u"HierarchyRequestError", u"Failed to execute 'appendChild' on 'Node': Nodes of type 'DOCUMENT_TYPE' may not be inserted inside nodes of this type.");
    }
}

// Insert (4.2.3): a fragment's children, or the node, before child.
void insert(Node& parent, Node& node, Node* child) {
    std::vector<Node*> nodes;
    if (node.type() == Type::DocumentFragment) {
        nodes.assign(node.children().begin(), node.children().end());
        for (Node* n : nodes) node.remove_child(n);
    } else {
        if (node.parent()) node.parent()->remove_child(&node);
        nodes.push_back(&node);
    }
    for (Node* n : nodes) {
        if (&n->document() != &parent.document()) n->adopt(&parent.document());
        parent.insert_before(n, child);
    }
    for (Node* n : nodes) inserted(*n);
}

Node* pre_insert(Node& parent, Node& node, Node* child) {
    check_pre_insert(parent, node, child);
    Node* reference = child == &node ? node_next_sibling(node) : child;
    insert(parent, node, reference);
    return &node;
}

void remove(Node& node) {
    if (Node* p = node.parent()) p->remove_child(&node);
}

// Converting nodes and strings into one node (4.2.6).
Node* convert_nodes(Node& self, const std::vector<js::Value>& items) {
    std::vector<Node*> nodes;
    for (const js::Value& v : items) {
        if (auto* n = dynamic_cast<Node*>(unwrap(v, &kInfo_Node))) nodes.push_back(n);
        else nodes.push_back(self.document().create<dom::Text>(to_dom(js::to_u16string(v))));
    }
    if (nodes.size() == 1) return nodes[0];
    auto* fragment = self.document().create<dom::DocumentFragment>();
    for (Node* n : nodes) {
        if (n->parent()) n->parent()->remove_child(n);
        fragment->append_child(n);
    }
    return fragment;
}

std::u16string text_content_of(const Node& n) {
    if (n.type() == Type::Text) return from_dom(static_cast<const dom::Text&>(n).data);
    if (n.type() == Type::Comment) return from_dom(static_cast<const dom::Comment&>(n).data);
    std::u16string out;
    for (const Node* c : n.children())
        if (c->type() == Type::Text || c->type() == Type::Element || c->type() == Type::DocumentFragment) out += text_content_of(*c);
    return out;
}

void replace_all(Node& parent, Node* node) {
    std::vector<Node*> old(parent.children().begin(), parent.children().end());
    for (Node* c : old) parent.remove_child(c);
    if (node) insert(parent, *node, nullptr);
}

// ---- Serialising HTML fragments (13.3) ----

bool is_void(const std::u32string& n) {
    static const char32_t* const names[] = {U"area", U"base", U"basefont", U"bgsound", U"br", U"col", U"embed", U"frame",
                                            U"hr", U"img", U"input", U"keygen", U"link", U"meta", U"param", U"source",
                                            U"track", U"wbr"};
    for (const char32_t* v : names)
        if (n == v) return true;
    return false;
}

std::u32string escape(const std::u32string& s, bool attribute) {
    std::u32string out;
    for (char32_t c : s) {
        if (c == '&') out += U"&amp;";
        else if (c == 0xA0) out += U"&nbsp;";
        else if (attribute && c == '"') out += U"&quot;";
        else if (!attribute && c == '<') out += U"&lt;";
        else if (!attribute && c == '>') out += U"&gt;";
        else out += c;
    }
    return out;
}

void serialise_children(const Node& node, std::u32string& out);

void serialise(const Node& n, std::u32string& out) {
    switch (n.type()) {
    case Type::Element: {
        auto& e = static_cast<const dom::Element&>(n);
        out += U"<" + e.local_name();
        for (const auto& a : e.attributes()) out += U" " + a.local_name + U"=\"" + escape(a.value, true) + U"\"";
        out += U">";
        if (e.ns() == dom::Namespace::Html && is_void(e.local_name())) return;
        if (e.is_html(U"template") && e.template_contents()) serialise_children(*e.template_contents(), out);
        else serialise_children(e, out);
        out += U"</" + e.local_name() + U">";
        return;
    }
    case Type::Text: {
        const Node* p = n.parent();
        const dom::Element* pe = p ? p->as_element() : nullptr;
        static const char32_t* const raw[] = {U"style", U"script", U"xmp", U"iframe", U"noembed", U"noframes", U"plaintext", U"noscript"};
        bool is_raw = false;
        if (pe && pe->ns() == dom::Namespace::Html)
            for (const char32_t* r : raw)
                if (pe->local_name() == r) is_raw = true;
        out += is_raw ? static_cast<const dom::Text&>(n).data : escape(static_cast<const dom::Text&>(n).data, false);
        return;
    }
    case Type::Comment: out += U"<!--" + static_cast<const dom::Comment&>(n).data + U"-->"; return;
    case Type::DocumentType: out += U"<!DOCTYPE " + static_cast<const dom::DocumentType&>(n).name + U">"; return;
    case Type::ProcessingInstruction: {
        auto& pi = static_cast<const dom::ProcessingInstruction&>(n);
        out += U"<?" + pi.target + U" " + pi.data + U">";
        return;
    }
    default: serialise_children(n, out);
    }
}

void serialise_children(const Node& node, std::u32string& out) {
    for (const Node* c : node.children()) serialise(*c, out);
}

dom::Element* first_element_child(const Node& n) {
    for (Node* c : n.children())
        if (dom::Element* e = c->as_element()) return e;
    return nullptr;
}

std::u16string node_name(const Node& n) {
    switch (n.type()) {
    case Type::Element: {
        auto& e = static_cast<const dom::Element&>(n);
        std::u32string name = e.local_name();
        if (e.ns() == dom::Namespace::Html)
            for (char32_t& c : name)
                if (c >= 'a' && c <= 'z') c -= 0x20;
        return from_dom(name);
    }
    case Type::Text: return u"#text";
    case Type::Comment: return u"#comment";
    case Type::Document: return u"#document";
    case Type::DocumentFragment:
    case Type::ShadowRoot: return u"#document-fragment";
    case Type::DocumentType: return from_dom(static_cast<const dom::DocumentType&>(n).name);
    case Type::ProcessingInstruction: return from_dom(static_cast<const dom::ProcessingInstruction&>(n).target);
    }
    return u"";
}

Node* clone(Node& n, dom::Document& doc, bool deep) {
    Node* copy = nullptr;
    switch (n.type()) {
    case Type::Element: {
        auto& e = static_cast<dom::Element&>(n);
        dom::Element* c = forms::create_element(doc, e.ns(), e.local_name());
        for (const auto& a : e.attributes()) c->append_attribute(a);
        forms::element_created(*c);
        if (e.template_contents()) {
            c->set_template_contents(doc.create<dom::DocumentFragment>());
            for (Node* child : e.template_contents()->children()) c->template_contents()->append_child(clone(*child, doc, true));
        }
        copy = c;
        break;
    }
    case Type::Text: copy = doc.create<dom::Text>(static_cast<dom::Text&>(n).data); break;
    case Type::Comment: copy = doc.create<dom::Comment>(static_cast<dom::Comment&>(n).data); break;
    case Type::DocumentFragment:
    case Type::ShadowRoot: copy = doc.create<dom::DocumentFragment>(); break;
    case Type::DocumentType: {
        auto& d = static_cast<dom::DocumentType&>(n);
        copy = doc.create<dom::DocumentType>(d.name, d.public_id, d.system_id);
        break;
    }
    case Type::ProcessingInstruction: {
        auto& p = static_cast<dom::ProcessingInstruction&>(n);
        copy = doc.create<dom::ProcessingInstruction>(p.target, p.data);
        break;
    }
    case Type::Document: copy = new dom::Document(static_cast<dom::Document&>(n).url()); break;
    }
    if (deep)
        for (Node* c : n.children()) copy->append_child(clone(*c, copy->type() == Type::Document ? static_cast<dom::Document&>(*copy) : doc, true));
    return copy;
}

bool equal_nodes(const Node& a, const Node& b) {
    if (a.type() != b.type()) return false;
    if (a.type() == Type::Element) {
        auto& x = static_cast<const dom::Element&>(a);
        auto& y = static_cast<const dom::Element&>(b);
        if (x.ns() != y.ns() || x.local_name() != y.local_name() || x.attributes().size() != y.attributes().size()) return false;
        for (const auto& attr : x.attributes())
            if (y.attribute(attr.local_name) != attr.value) return false;
    } else if (a.type() == Type::Text || a.type() == Type::Comment) {
        if (text_content_of(a) != text_content_of(b)) return false;
    }
    if (a.children().size() != b.children().size()) return false;
    for (size_t i = 0; i < a.children().size(); i++)
        if (!equal_nodes(*a.children()[i], *b.children()[i])) return false;
    return true;
}

}  // namespace

Node* node_next_sibling(Node& n) {
    if (!n.parent()) return nullptr;
    const auto& s = n.parent()->children();
    auto it = std::find(s.begin(), s.end(), &n);
    return it + 1 == s.end() ? nullptr : *(it + 1);
}

// ---- Node ----

int32_t Node_get_nodeType(Node& self) {
    switch (self.type()) {
    case Type::Element: return 1;
    case Type::Text: return 3;
    case Type::ProcessingInstruction: return 7;
    case Type::Comment: return 8;
    case Type::Document: return 9;
    case Type::DocumentType: return 10;
    default: return 11;
    }
}
std::u16string Node_get_nodeName(Node& self) { return node_name(self); }
std::u16string Node_get_baseURI(Node& self) { return js::to_u16(self.document().url().serialise()); }
bool Node_get_isConnected(Node& self) { return self.is_connected(); }
dom::Document* Node_get_ownerDocument(Node& self) { return self.type() == Type::Document ? nullptr : &self.document(); }
Node* Node_getRootNode(Node& self) {
    Node* n = &self;
    while (n->parent()) n = n->parent();
    return n;
}
Node* Node_get_parentNode(Node& self) {
    Node* p = self.parent();
    return p && p->type() == Type::ShadowRoot ? nullptr : p;
}
dom::Element* Node_get_parentElement(Node& self) { return self.parent() ? self.parent()->as_element() : nullptr; }
bool Node_hasChildNodes(Node& self) { return !self.children().empty(); }
NodeList* Node_get_childNodes(Node& self) {
    return cached<NodeList>(&self, 0, [&] {
        Node* n = &self;
        return node_list([n] { return std::vector<Node*>(n->children().begin(), n->children().end()); });
    });
}
Node* Node_get_firstChild(Node& self) { return self.children().empty() ? nullptr : self.children().front(); }
Node* Node_get_lastChild(Node& self) { return self.last_child(); }
Node* Node_get_previousSibling(Node& self) { return self.previous_sibling(); }
Node* Node_get_nextSibling(Node& self) { return node_next_sibling(self); }
std::optional<std::u16string> Node_get_nodeValue(Node& self) {
    if (self.type() == Type::Text || self.type() == Type::Comment || self.type() == Type::ProcessingInstruction)
        return text_content_of(self);
    return std::nullopt;
}
void Node_set_nodeValue(Node& self, std::optional<std::u16string> value) {
    if (self.type() == Type::Text || self.type() == Type::Comment) CharacterData_set_data(self, value.value_or(u""));
}
std::optional<std::u16string> Node_get_textContent(Node& self) {
    if (self.type() == Type::Document || self.type() == Type::DocumentType) return std::nullopt;
    return text_content_of(self);
}
void Node_set_textContent(Node& self, std::optional<std::u16string> value) {
    if (self.type() == Type::Text || self.type() == Type::Comment) {
        CharacterData_set_data(self, value.value_or(u""));
        return;
    }
    if (self.type() != Type::Element && self.type() != Type::DocumentFragment) return;
    std::u16string text = value.value_or(u"");
    replace_all(self, text.empty() ? nullptr : self.document().create<dom::Text>(to_dom(text)));
}
void Node_normalize(Node& self) {
    std::vector<Node*> children(self.children().begin(), self.children().end());
    dom::Text* previous = nullptr;
    for (Node* c : children) {
        if (c->type() == Type::Text) {
            auto* t = static_cast<dom::Text*>(c);
            if (t->data.empty()) {
                self.remove_child(t);
                continue;
            }
            if (previous) {
                previous->set_data(previous->data + t->data);
                self.remove_child(t);
                continue;
            }
            previous = t;
        } else {
            previous = nullptr;
            Node_normalize(*c);
        }
    }
}
Node* Node_cloneNode(Node& self, bool deep) { return clone(self, self.document(), deep); }
bool Node_isEqualNode(Node& self, Node* other) { return other && equal_nodes(self, *other); }
bool Node_isSameNode(Node& self, Node* other) { return &self == other; }
bool Node_contains(Node& self, Node* other) { return other && self.is_inclusive_ancestor_of(other); }
Node* Node_insertBefore(Node& self, Node* node, Node* child) { return pre_insert(self, *node, child); }
Node* Node_appendChild(Node& self, Node* node) { return pre_insert(self, *node, nullptr); }
Node* Node_replaceChild(Node& self, Node* node, Node* child) {
    if (child->parent() != &self) throw_dom_exception(u"NotFoundError", u"Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node.");
    check_pre_insert(self, *node, nullptr);
    Node* reference = node_next_sibling(*child);
    if (reference == node) reference = node_next_sibling(*node);
    self.remove_child(child);
    insert(self, *node, reference);
    return child;
}
Node* Node_removeChild(Node& self, Node* child) {
    if (child->parent() != &self)
        throw_dom_exception(u"NotFoundError", u"Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.");
    self.remove_child(child);
    return child;
}

// ---- ParentNode, NonElementParentNode, ChildNode ----

HTMLCollection* ParentNode_get_children(Node& self) {
    return cached<HTMLCollection>(&self, 1, [&] {
        Node* n = &self;
        return collection([n] {
            std::vector<dom::Element*> out;
            for (Node* c : n->children())
                if (dom::Element* e = c->as_element()) out.push_back(e);
            return out;
        });
    });
}
dom::Element* ParentNode_get_firstElementChild(Node& self) { return first_element_child(self); }
dom::Element* ParentNode_get_lastElementChild(Node& self) {
    for (auto it = self.children().rbegin(); it != self.children().rend(); ++it)
        if (dom::Element* e = (*it)->as_element()) return e;
    return nullptr;
}
uint32_t ParentNode_get_childElementCount(Node& self) {
    uint32_t n = 0;
    for (Node* c : self.children()) n += c->as_element() != nullptr;
    return n;
}
void ParentNode_prepend(Node& self, std::vector<js::Value> nodes) {
    Node* node = convert_nodes(self, nodes);
    pre_insert(self, *node, self.children().empty() ? nullptr : self.children().front());
}
void ParentNode_append(Node& self, std::vector<js::Value> nodes) { pre_insert(self, *convert_nodes(self, nodes), nullptr); }
void ParentNode_replaceChildren(Node& self, std::vector<js::Value> nodes) {
    Node* node = convert_nodes(self, nodes);
    check_pre_insert(self, *node, nullptr);
    replace_all(self, node);
}
dom::Element* ParentNode_querySelector(Node& self, std::u16string selectors) {
    auto list = parse_selectors(selectors, "querySelector", self.type() == Type::Document ? "Document" : "Element");
    dom::Element* found = nullptr;
    each_descendant(self, [&](Node& n) {
        if (found) return;
        if (dom::Element* e = n.as_element(); e && matches_any(list, *e)) found = e;
    });
    return found;
}
NodeList* ParentNode_querySelectorAll(Node& self, std::u16string selectors) {
    auto list = parse_selectors(selectors, "querySelectorAll", self.type() == Type::Document ? "Document" : "Element");
    std::vector<Node*> found;
    each_descendant(self, [&](Node& n) {
        if (dom::Element* e = n.as_element(); e && matches_any(list, *e)) found.push_back(e);
    });
    auto* l = node_list([found] { return found; });
    return l;
}
dom::Element* NonElementParentNode_getElementById(Node& self, std::u16string id) {
    std::u32string want = to_dom(id);
    dom::Element* found = nullptr;
    each_descendant(self, [&](Node& n) {
        if (dom::Element* e = n.as_element(); e && !found && e->attribute(U"id") == want) found = e;
    });
    return found;
}
void ChildNode_before(Node& self, std::vector<js::Value> nodes) {
    Node* parent = self.parent();
    if (!parent) return;
    Node* node = convert_nodes(self, nodes);
    pre_insert(*parent, *node, &self == node ? node_next_sibling(self) : &self);
}
void ChildNode_after(Node& self, std::vector<js::Value> nodes) {
    Node* parent = self.parent();
    if (!parent) return;
    Node* next = node_next_sibling(self);
    pre_insert(*parent, *convert_nodes(self, nodes), next);
}
void ChildNode_replaceWith(Node& self, std::vector<js::Value> nodes) {
    Node* parent = self.parent();
    if (!parent) return;
    Node* next = node_next_sibling(self);
    Node* node = convert_nodes(self, nodes);
    parent->remove_child(&self);
    pre_insert(*parent, *node, next && next->parent() == parent ? next : nullptr);
}
void ChildNode_remove(Node& self) { remove(self); }
dom::Element* NonDocumentTypeChildNode_get_previousElementSibling(Node& self) {
    for (Node* n = self.previous_sibling(); n; n = n->previous_sibling())
        if (dom::Element* e = n->as_element()) return e;
    return nullptr;
}
dom::Element* NonDocumentTypeChildNode_get_nextElementSibling(Node& self) {
    for (Node* n = node_next_sibling(self); n; n = node_next_sibling(*n))
        if (dom::Element* e = n->as_element()) return e;
    return nullptr;
}

// ---- Document ----

dom::Document* Document_construct() { return new dom::Document(*net::parse_url(U"about:blank")); }
std::u16string Document_get_URL(dom::Document& self) { return js::to_u16(self.url().serialise()); }
std::u16string Document_get_documentURI(dom::Document& self) { return js::to_u16(self.url().serialise()); }
std::u16string Document_get_compatMode(dom::Document& self) {
    return self.mode() == dom::Document::Mode::Quirks ? u"BackCompat" : u"CSS1Compat";
}
std::u16string Document_get_characterSet(dom::Document&) { return u"UTF-8"; }
std::u16string Document_get_contentType(dom::Document&) { return u"text/html"; }
dom::Element* Document_get_documentElement(dom::Document& self) { return self.document_element(); }
namespace {
HTMLCollection* by_tag(Node& root_node, const std::u16string& name) {
    Node* root = &root_node;
    std::u32string n = to_dom(name), lower = lowered(n);
    return collection([root, n, lower] {
        return descendant_elements(*root, [&](dom::Element& e) {
            return n == U"*" || (e.ns() == dom::Namespace::Html ? e.local_name() == lower : e.local_name() == n);
        });
    });
}
HTMLCollection* by_class(Node& root_node, const std::u16string& names) {
    Node* root = &root_node;
    std::vector<std::u32string> wanted = split_space(to_dom(names));
    return collection([root, wanted] {
        return descendant_elements(*root, [&](dom::Element& e) {
            if (wanted.empty()) return false;
            auto classes = split_space(e.attribute(U"class").value_or(U""));
            for (const auto& w : wanted)
                if (std::find(classes.begin(), classes.end(), w) == classes.end()) return false;
            return true;
        });
    });
}
}  // namespace
HTMLCollection* Document_getElementsByTagName(dom::Document& self, std::u16string name) { return by_tag(self, name); }
HTMLCollection* Document_getElementsByClassName(dom::Document& self, std::u16string names) { return by_class(self, names); }
dom::Element* Document_createElement(dom::Document& self, std::u16string name, js::Value) {
    if (name.empty() || name.find_first_of(u" \t\n\f\r<>/=\"'") != std::u16string::npos)
        throw_dom_exception(u"InvalidCharacterError", u"Failed to execute 'createElement' on 'Document': The tag name provided ('" + name + u"') is not a valid name.");
    dom::Element* e = forms::create_element(self, dom::Namespace::Html, lowered(to_dom(name)));
    forms::element_created(*e);
    return e;
}
dom::Element* Document_createElementNS(dom::Document& self, std::optional<std::u16string> ns, std::u16string name) {
    dom::Namespace n = dom::Namespace::None;
    if (ns == u"http://www.w3.org/1999/xhtml") n = dom::Namespace::Html;
    else if (ns == u"http://www.w3.org/2000/svg") n = dom::Namespace::Svg;
    else if (ns == u"http://www.w3.org/1998/Math/MathML") n = dom::Namespace::MathMl;
    std::u32string local = to_dom(name);
    if (auto colon = local.find(':'); colon != std::u32string::npos) local = local.substr(colon + 1);
    dom::Element* e = forms::create_element(self, n, local);
    forms::element_created(*e);
    return e;
}
dom::DocumentFragment* Document_createDocumentFragment(dom::Document& self) { return self.create<dom::DocumentFragment>(); }
dom::Text* Document_createTextNode(dom::Document& self, std::u16string data) { return self.create<dom::Text>(to_dom(data)); }
dom::Comment* Document_createComment(dom::Document& self, std::u16string data) { return self.create<dom::Comment>(to_dom(data)); }
Node* Document_importNode(dom::Document& self, Node* node, bool deep) {
    if (node->type() == Type::Document) throw_dom_exception(u"NotSupportedError", u"Failed to execute 'importNode' on 'Document': The node provided is a document, which may not be imported.");
    return clone(*node, self, deep);
}
Node* Document_adoptNode(dom::Document& self, Node* node) {
    if (node->type() == Type::Document) throw_dom_exception(u"NotSupportedError", u"Failed to execute 'adoptNode' on 'Document': The node provided is a document, which may not be adopted.");
    remove(*node);
    node->adopt(&self);
    return node;
}
Location* Document_get_location(dom::Document& self) {
    return current_script_host() && current_script_host()->document == &self ? &current_script_host()->location : nullptr;
}
std::u16string Document_get_title(dom::Document& self) { return from_dom(self.title()); }
void Document_set_title(dom::Document& self, std::u16string value) {
    dom::Element* title = nullptr;
    each_descendant(self, [&](Node& n) {
        if (dom::Element* e = n.as_element(); e && !title && e->is_html(U"title")) title = e;
    });
    if (!title) {
        dom::Element* head = Document_get_head(self);
        if (!head) return;
        title = forms::create_element(self, dom::Namespace::Html, U"title");
        head->append_child(title);
    }
    replace_all(*title, value.empty() ? nullptr : self.create<dom::Text>(to_dom(value)));
}
dom::Element* Document_get_body(dom::Document& self) {
    dom::Element* html = self.document_element();
    if (!html) return nullptr;
    for (Node* c : html->children())
        if (dom::Element* e = c->as_element(); e && (e->is_html(U"body") || e->is_html(U"frameset"))) return e;
    return nullptr;
}
void Document_set_body(dom::Document& self, dom::Element* value) {
    if (!value || !(value->is_html(U"body") || value->is_html(U"frameset")))
        throw_dom_exception(u"HierarchyRequestError", u"Failed to set the 'body' property on 'Document': The new body element is of type '" + (value ? from_dom(value->local_name()) : u"null") + u"'. It must be either a 'BODY' or 'FRAMESET' element.");
    dom::Element* html = self.document_element();
    if (!html) throw_dom_exception(u"HierarchyRequestError", u"No document element");
    if (dom::Element* old = Document_get_body(self)) Node_replaceChild(*html, value, old);
    else pre_insert(*html, *value, nullptr);
}
dom::Element* Document_get_head(dom::Document& self) {
    dom::Element* html = self.document_element();
    if (!html) return nullptr;
    for (Node* c : html->children())
        if (dom::Element* e = c->as_element(); e && e->is_html(U"head")) return e;
    return nullptr;
}
HTMLCollection* Document_get_forms(dom::Document& self) {
    return cached<HTMLCollection>(&self, 2, [&] {
        Node* d = &self;
        return collection([d] { return descendant_elements(*d, [](dom::Element& e) { return e.is_html(U"form"); }); });
    });
}
std::u16string Document_get_readyState(dom::Document& self) {
    ScriptHost* p = current_script_host();
    return p && p->document == &self ? p->ready_state : u"complete";
}
std::u16string Document_get_visibilityState(dom::Document&) { return u"visible"; }
bool Document_get_hidden(dom::Document&) { return false; }
dom::Element* Document_get_activeElement(dom::Document& self) {
    return self.focused() ? self.focused() : Document_get_body(self);
}
Window* Document_get_defaultView(dom::Document& self) {
    ScriptHost* p = current_script_host();
    return p && p->document == &self ? &p->window : nullptr;
}
bool Document_hasFocus(dom::Document&) { return true; }

std::u16string DocumentType_get_name(dom::DocumentType& self) { return from_dom(self.name); }
std::u16string DocumentType_get_publicId(dom::DocumentType& self) { return from_dom(self.public_id); }
std::u16string DocumentType_get_systemId(dom::DocumentType& self) { return from_dom(self.system_id); }

// ---- Element ----

std::optional<std::u16string> Element_get_namespaceURI(dom::Element& self) {
    switch (self.ns()) {
    case dom::Namespace::Html: return u"http://www.w3.org/1999/xhtml";
    case dom::Namespace::Svg: return u"http://www.w3.org/2000/svg";
    case dom::Namespace::MathMl: return u"http://www.w3.org/1998/Math/MathML";
    default: return std::nullopt;
    }
}
std::optional<std::u16string> Element_get_prefix(dom::Element&) { return std::nullopt; }
std::u16string Element_get_localName(dom::Element& self) { return from_dom(self.local_name()); }
std::u16string Element_get_tagName(dom::Element& self) { return node_name(self); }
DOMTokenList* Element_get_classList(dom::Element& self) {
    return cached<DOMTokenList>(&self, 3, [&] {
        auto* l = new DOMTokenList;
        l->element = &self;
        l->attribute = U"class";
        return l;
    });
}
namespace {
// Attribute names are lowercased on HTML elements, as the DOM's
// HTML-document quirk says.
std::u32string attribute_name(dom::Element& e, const std::u16string& name) {
    return e.ns() == dom::Namespace::Html ? lowered(to_dom(name)) : to_dom(name);
}
void check_attribute_name(const std::u16string& name) {
    if (name.empty() || name.find_first_of(u" \t\n\f\r/>=\"'") != std::u16string::npos)
        throw_dom_exception(u"InvalidCharacterError", u"Failed to execute 'setAttribute' on 'Element': '" + name + u"' is not a valid attribute name.");
}
}  // namespace
bool Element_hasAttributes(dom::Element& self) { return !self.attributes().empty(); }
std::vector<std::u16string> Element_getAttributeNames(dom::Element& self) {
    std::vector<std::u16string> out;
    for (const auto& a : self.attributes()) out.push_back(from_dom(a.local_name));
    return out;
}
std::optional<std::u16string> Element_getAttribute(dom::Element& self, std::u16string name) {
    auto v = self.attribute(attribute_name(self, name));
    if (!v) return std::nullopt;
    return from_dom(*v);
}
void Element_setAttribute(dom::Element& self, std::u16string name, std::u16string value) {
    check_attribute_name(name);
    self.set_attribute(attribute_name(self, name), to_dom(value));
}
void Element_removeAttribute(dom::Element& self, std::u16string name) { self.remove_attribute(attribute_name(self, name)); }
bool Element_toggleAttribute(dom::Element& self, std::u16string name, std::optional<bool> force) {
    check_attribute_name(name);
    std::u32string n = attribute_name(self, name);
    if (self.has_attribute(n)) {
        if (force && *force) return true;
        self.remove_attribute(n);
        return false;
    }
    if (force && !*force) return false;
    self.set_attribute(n, U"");
    return true;
}
bool Element_hasAttribute(dom::Element& self, std::u16string name) { return self.has_attribute(attribute_name(self, name)); }
dom::Element* Element_closest(dom::Element& self, std::u16string selectors) {
    auto list = parse_selectors(selectors, "closest", "Element");
    for (Node* n = &self; n; n = n->parent())
        if (dom::Element* e = n->as_element(); e && matches_any(list, *e)) return e;
    return nullptr;
}
bool Element_matches(dom::Element& self, std::u16string selectors) {
    return matches_any(parse_selectors(selectors, "matches", "Element"), self);
}
bool Element_webkitMatchesSelector(dom::Element& self, std::u16string selectors) { return Element_matches(self, selectors); }
HTMLCollection* Element_getElementsByTagName(dom::Element& self, std::u16string name) { return by_tag(self, name); }
HTMLCollection* Element_getElementsByClassName(dom::Element& self, std::u16string names) { return by_class(self, names); }
namespace {
// Insert adjacent (DOM 4.9): where, relative to the element.
Node* insert_adjacent(dom::Element& self, const std::u16string& where, Node& node) {
    std::u16string w;
    for (char16_t c : where) w += c >= 'A' && c <= 'Z' ? c + 0x20 : c;
    if (w == u"beforebegin") {
        if (!self.parent()) return nullptr;
        return pre_insert(*self.parent(), node, &self);
    }
    if (w == u"afterbegin") return pre_insert(self, node, self.children().empty() ? nullptr : self.children().front());
    if (w == u"beforeend") return pre_insert(self, node, nullptr);
    if (w == u"afterend") {
        if (!self.parent()) return nullptr;
        return pre_insert(*self.parent(), node, node_next_sibling(self));
    }
    throw_dom_exception(u"SyntaxError", u"Failed to execute 'insertAdjacent' on 'Element': The value provided ('" + where + u"') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'.");
}
}  // namespace
dom::Element* Element_insertAdjacentElement(dom::Element& self, std::u16string where, dom::Element* element) {
    Node* n = insert_adjacent(self, where, *element);
    return n ? element : nullptr;
}
void Element_insertAdjacentText(dom::Element& self, std::u16string where, std::u16string data) {
    insert_adjacent(self, where, *self.document().create<dom::Text>(to_dom(data)));
}
void Element_insertAdjacentHTML(dom::Element& self, std::u16string where, std::u16string html) {
    std::u16string w;
    for (char16_t c : where) w += c >= 'A' && c <= 'Z' ? c + 0x20 : c;
    dom::Element* context = (w == u"beforebegin" || w == u"afterend") && self.parent() ? self.parent()->as_element() : &self;
    if (!context) context = &self;
    auto* fragment = self.document().create<dom::DocumentFragment>();
    for (Node* n : html::parse_fragment(*context, to_dom(html))) fragment->append_child(n);
    insert_adjacent(self, where, *fragment);
}
std::u16string Element_get_innerHTML(dom::Element& self) {
    std::u32string out;
    if (self.is_html(U"template") && self.template_contents()) serialise_children(*self.template_contents(), out);
    else serialise_children(self, out);
    return from_dom(out);
}
void Element_set_innerHTML(dom::Element& self, std::u16string value) {
    std::vector<Node*> nodes = html::parse_fragment(self, to_dom(value));
    Node* target = self.is_html(U"template") && self.template_contents() ? static_cast<Node*>(self.template_contents()) : &self;
    auto* fragment = self.document().create<dom::DocumentFragment>();
    for (Node* n : nodes) fragment->append_child(n);
    replace_all(*target, fragment);
}
std::u16string Element_get_outerHTML(dom::Element& self) {
    std::u32string out;
    serialise(self, out);
    return from_dom(out);
}
void Element_set_outerHTML(dom::Element& self, std::u16string value) {
    Node* parent = self.parent();
    if (!parent) return;
    if (parent->type() == Type::Document)
        throw_dom_exception(u"NoModificationAllowedError", u"Failed to set the 'outerHTML' property on 'Element': This element's parent is of type '#document'.");
    dom::Element* context = parent->as_element();
    if (!context) context = forms::create_element(self.document(), dom::Namespace::Html, U"body");
    auto* fragment = self.document().create<dom::DocumentFragment>();
    for (Node* n : html::parse_fragment(*context, to_dom(value))) fragment->append_child(n);
    Node_replaceChild(*parent, fragment, &self);
}

// ---- CharacterData and Text ----

std::u16string CharacterData_get_data(Node& self) { return text_content_of(self); }
void CharacterData_set_data(Node& self, std::u16string value) {
    if (self.type() == Type::Text) static_cast<dom::Text&>(self).set_data(to_dom(value));
    else if (self.type() == Type::Comment) static_cast<dom::Comment&>(self).data = to_dom(value);
    else if (self.type() == Type::ProcessingInstruction) static_cast<dom::ProcessingInstruction&>(self).data = to_dom(value);
}
uint32_t CharacterData_get_length(Node& self) { return static_cast<uint32_t>(text_content_of(self).size()); }
void CharacterData_appendData(Node& self, std::u16string data) { CharacterData_set_data(self, text_content_of(self) + data); }
dom::Text* Text_construct(std::u16string data) {
    ScriptHost* p = current_script_host();
    return p->document->create<dom::Text>(to_dom(data));
}
dom::Comment* Comment_construct(std::u16string data) {
    ScriptHost* p = current_script_host();
    return p->document->create<dom::Comment>(to_dom(data));
}
dom::DocumentFragment* DocumentFragment_construct() { return current_script_host()->document->create<dom::DocumentFragment>(); }
std::u16string Text_get_wholeText(dom::Text& self) {
    Node* start = &self;
    while (start->previous_sibling() && start->previous_sibling()->type() == Type::Text) start = start->previous_sibling();
    std::u16string out;
    for (Node* n = start; n && n->type() == Type::Text; n = node_next_sibling(*n)) out += text_content_of(*n);
    return out;
}

// ---- NodeList, HTMLCollection, DOMTokenList ----

Node* NodeList_item(NodeList& self, uint32_t index) {
    auto nodes = self.nodes();
    return index < nodes.size() ? nodes[index] : nullptr;
}
uint32_t NodeList_get_length(NodeList& self) { return static_cast<uint32_t>(self.nodes().size()); }
uint32_t HTMLCollection_get_length(HTMLCollection& self) { return static_cast<uint32_t>(self.elements().size()); }
dom::Element* HTMLCollection_item(HTMLCollection& self, uint32_t index) {
    auto elements = self.elements();
    return index < elements.size() ? elements[index] : nullptr;
}
dom::Element* HTMLCollection_namedItem(HTMLCollection& self, std::u16string name) {
    if (name.empty()) return nullptr;
    std::u32string n = to_dom(name);
    for (dom::Element* e : self.elements())
        if (e->attribute(U"id") == n || (e->ns() == dom::Namespace::Html && e->attribute(U"name") == n)) return e;
    return nullptr;
}
std::vector<std::u16string> HTMLCollection_supported_names(HTMLCollection& self) {
    std::vector<std::u16string> out;
    for (dom::Element* e : self.elements())
        for (auto attr : {U"id", U"name"})
            if (auto v = e->attribute(attr); v && !v->empty() && std::find(out.begin(), out.end(), from_dom(*v)) == out.end())
                out.push_back(from_dom(*v));
    return out;
}

std::vector<std::u16string> DOMTokenList::tokens() const {
    std::vector<std::u16string> out;
    for (const auto& t : split_space(element->attribute(attribute).value_or(U"")))
        if (std::find(out.begin(), out.end(), from_dom(t)) == out.end()) out.push_back(from_dom(t));
    return out;
}
void DOMTokenList::write(const std::vector<std::u16string>& tokens) {
    std::u16string joined;
    for (const auto& t : tokens) joined += (joined.empty() ? u"" : u" ") + t;
    element->set_attribute(attribute, to_dom(joined));
}
namespace {
void check_token(const std::u16string& token, const char* method) {
    if (token.empty())
        throw_dom_exception(u"SyntaxError", js::to_u16(std::string("Failed to execute '") + method + "' on 'DOMTokenList': The token provided must not be empty."));
    if (token.find_first_of(u" \t\n\f\r") != std::u16string::npos)
        throw_dom_exception(u"InvalidCharacterError", js::to_u16(std::string("Failed to execute '") + method + "' on 'DOMTokenList': The token provided ('") + token + u"') contains HTML space characters, which are not valid in tokens.");
}
}  // namespace
uint32_t DOMTokenList_get_length(DOMTokenList& self) { return static_cast<uint32_t>(self.tokens().size()); }
std::optional<std::u16string> DOMTokenList_item(DOMTokenList& self, uint32_t index) {
    auto t = self.tokens();
    if (index >= t.size()) return std::nullopt;
    return t[index];
}
bool DOMTokenList_contains(DOMTokenList& self, std::u16string token) {
    auto t = self.tokens();
    return std::find(t.begin(), t.end(), token) != t.end();
}
void DOMTokenList_add(DOMTokenList& self, std::vector<std::u16string> tokens) {
    for (const auto& token : tokens) check_token(token, "add");
    auto t = self.tokens();
    for (const auto& token : tokens)
        if (std::find(t.begin(), t.end(), token) == t.end()) t.push_back(token);
    self.write(t);
}
void DOMTokenList_remove(DOMTokenList& self, std::vector<std::u16string> tokens) {
    for (const auto& token : tokens) check_token(token, "remove");
    auto t = self.tokens();
    for (const auto& token : tokens) std::erase(t, token);
    self.write(t);
}
bool DOMTokenList_toggle(DOMTokenList& self, std::u16string token, std::optional<bool> force) {
    check_token(token, "toggle");
    auto t = self.tokens();
    bool has = std::find(t.begin(), t.end(), token) != t.end();
    if (has) {
        if (force && *force) return true;
        std::erase(t, token);
        self.write(t);
        return false;
    }
    if (force && !*force) return false;
    t.push_back(token);
    self.write(t);
    return true;
}
bool DOMTokenList_replace(DOMTokenList& self, std::u16string token, std::u16string replacement) {
    check_token(token, "replace");
    check_token(replacement, "replace");
    auto t = self.tokens();
    auto it = std::find(t.begin(), t.end(), token);
    if (it == t.end()) return false;
    *it = replacement;
    std::vector<std::u16string> deduped;
    for (const auto& x : t)
        if (std::find(deduped.begin(), deduped.end(), x) == deduped.end()) deduped.push_back(x);
    self.write(deduped);
    return true;
}
std::u16string DOMTokenList_get_value(DOMTokenList& self) { return from_dom(self.element->attribute(self.attribute).value_or(U"")); }
void DOMTokenList_set_value(DOMTokenList& self, std::u16string value) { self.element->set_attribute(self.attribute, to_dom(value)); }

}  // namespace bindings
