#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dom/event_target.h"
#include "net/url.h"

namespace images {
class Loader;
}

namespace dom {

enum class Namespace { None, Html, Svg, MathMl, XLink, Xml, Xmlns };

class Document;
class Element;
class ShadowRoot;
class Node;
class Text;

// What a node's style needs, as Blink's StyleChangeType: nothing, its
// own recomputed, or its whole subtree's.
enum class StyleChange : uint8_t { None, Local, Subtree };

// Told of each change to a connected node, so styles and boxes can be
// marked dirty, as Blink's nodes tell its StyleEngine.
class ChangeObserver {
public:
    virtual ~ChangeObserver() = default;
    virtual void attribute_changed(Element& element, const std::u32string& name,
                                   const std::optional<std::u32string>& old_value) = 0;
    virtual void child_inserted(Node& parent, Node& child) = 0;
    virtual void child_removed(Node& parent) = 0;
    virtual void text_changed(Text& text) = 0;
    // An element went into the document's top layer or out of it.
    virtual void top_layer_changed(Element& element) = 0;
};

class Node : public EventTarget {
public:
    enum class Type {
        Document, DocumentType, DocumentFragment, ShadowRoot, Element, Text, Comment, ProcessingInstruction,
    };

    virtual ~Node() = default;
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    Type type() const { return type_; }
    Document& document() const { return *document_; }
    Node* parent() const { return parent_; }
    const std::vector<Node*>& children() const { return children_; }
    Node* last_child() const { return children_.empty() ? nullptr : children_.back(); }
    Node* previous_sibling() const;

    // child must have no parent; before must be one of this node's
    // children, or null to append.
    void insert_before(Node* child, Node* before);
    void append_child(Node* child) { insert_before(child, nullptr); }
    void remove_child(Node* child);

    // Whether this is node or one of its ancestors.
    bool is_inclusive_ancestor_of(const Node* node) const;

    Element* as_element();
    const Element* as_element() const;

    // The shadow host of the shadow tree this node is in, if it's in one.
    Element* shadow_host() const;

    // In its document's tree, not removed or never inserted.
    bool is_connected() const;
    // Moves it and its descendants to another document (DOM's adopt).
    void adopt(Document* document);

    // Run after a child is added or removed, or a child text node's data
    // changes, for elements whose state follows their children.
    virtual void children_changed() {}

    EventTarget* event_parent() override;

    // The flags Blink keeps on nodes for updating styles and boxes
    // (DESIGN.md, "Updating the page"). The child flags are set up the
    // flat tree, a shadow root's on its host.
    StyleChange style_change = StyleChange::None;
    bool child_needs_style_recalc = false;
    bool needs_reattach = false;
    bool child_needs_reattach = false;
    void set_needs_style_recalc(StyleChange change);
    void set_needs_reattach();
    // Its parent in the flat tree: a shadow root's is its host.
    Node* flat_parent() const;

protected:
    Node(Type type, Document* document) : type_(type), document_(document) {}

private:
    Type type_;
    Document* document_;
    Node* parent_ = nullptr;
    std::vector<Node*> children_;
};

struct Attribute {
    Namespace ns = Namespace::None;
    std::u32string prefix;
    std::u32string local_name;
    std::u32string value;
};

class DocumentFragment : public Node {
public:
    explicit DocumentFragment(Document* document) : Node(Type::DocumentFragment, document) {}
};

class Element : public Node {
public:
    Element(Document* document, Namespace ns, std::u32string local_name)
        : Node(Type::Element, document), ns_(ns), local_name_(std::move(local_name)) {}

    Namespace ns() const { return ns_; }
    const std::u32string& local_name() const { return local_name_; }
    // An HTML element with this local name.
    bool is_html(std::u32string_view name) const { return ns_ == Namespace::Html && local_name_ == name; }

    const std::vector<Attribute>& attributes() const { return attributes_; }
    // By name, for attributes without a namespace.
    std::optional<std::u32string> attribute(std::u32string_view name) const;
    bool has_attribute(std::u32string_view name) const { return attribute(name).has_value(); }
    void append_attribute(Attribute attribute) { attributes_.push_back(std::move(attribute)); }
    // Setting and removing an attribute without a namespace, which runs
    // attribute_changed.
    void set_attribute(const std::u32string& name, const std::u32string& value);
    void remove_attribute(const std::u32string& name);
    virtual void attribute_changed(const std::u32string& name) { (void)name; }
    // Taken out of the top layer because it left the document, as a
    // dialog's removing steps do.
    virtual void left_top_layer_on_removal() {}

    // A template's contents, which its children are parsed into.
    DocumentFragment* template_contents() const { return template_contents_; }
    void set_template_contents(DocumentFragment* contents) { template_contents_ = contents; }

    // The user-agent shadow root a form control draws its contents
    // from, which takes the place of its children when it's shown.
    ShadowRoot* shadow_root() const { return shadow_root_; }
    ShadowRoot* attach_shadow();

    // For an element in a user-agent shadow tree, the pseudo-element
    // name style sheets reach it by (Blink's shadow pseudo ID), such as
    // "placeholder"; else empty.
    const std::u32string& shadow_pseudo() const { return shadow_pseudo_; }
    void set_shadow_pseudo(std::u32string name) { shadow_pseudo_ = std::move(name); }

private:
    Namespace ns_;
    std::u32string local_name_;
    std::vector<Attribute> attributes_;
    DocumentFragment* template_contents_ = nullptr;
    ShadowRoot* shadow_root_ = nullptr;
    std::u32string shadow_pseudo_;
};

class ShadowRoot : public Node {
public:
    ShadowRoot(Document* document, Element* host) : Node(Type::ShadowRoot, document), host_(host) {}
    Element* host() const { return host_; }

private:
    Element* host_;
};

class DocumentType : public Node {
public:
    DocumentType(Document* document, std::u32string name, std::u32string public_id, std::u32string system_id)
        : Node(Type::DocumentType, document),
          name(std::move(name)),
          public_id(std::move(public_id)),
          system_id(std::move(system_id)) {}
    std::u32string name, public_id, system_id;
};

class Text : public Node {
public:
    Text(Document* document, std::u32string data) : Node(Type::Text, document), data(std::move(data)) {}
    std::u32string data;
    // Changing the data as a script does, telling the parent.
    void set_data(std::u32string d);
};

class Comment : public Node {
public:
    Comment(Document* document, std::u32string data) : Node(Type::Comment, document), data(std::move(data)) {}
    std::u32string data;
};

class ProcessingInstruction : public Node {
public:
    ProcessingInstruction(Document* document, std::u32string target, std::u32string data)
        : Node(Type::ProcessingInstruction, document), target(std::move(target)), data(std::move(data)) {}
    std::u32string target, data;
};

class Document : public Node {
public:
    enum class Mode { NoQuirks, Quirks, LimitedQuirks };

    explicit Document(net::Url url) : Node(Type::Document, this), url_(std::move(url)) {}

    const net::Url& url() const { return url_; }
    // history.pushState and fragment navigation change it in place.
    void set_url(net::Url url) { url_ = std::move(url); }
    Mode mode() const { return mode_; }
    void set_mode(Mode mode) { mode_ = mode; }

    // Every node the document makes is kept here, for as long as the
    // document lives, whether or not it's in the tree.
    template <typename T, typename... Args>
    T* create(Args&&... args) {
        auto node = std::make_unique<T>(this, std::forward<Args>(args)...);
        T* raw = node.get();
        nodes_.push_back(std::move(node));
        return raw;
    }

    Element* document_element() const;

    // The element with focus, if any, and whether it shows that it has
    // it (:focus-visible).
    Element* focused() const { return focused_; }
    bool focus_visible() const { return focus_visible_; }
    void set_focus(Element* element, bool visible) {
        focused_ = element;
        focus_visible_ = element && visible;
    }

    // The element the pointer designates (:hover), and the one being
    // activated with it held down (:active), as the renderer last found.
    Element* hovered = nullptr;
    Element* active = nullptr;

    // The top layer (CSS Positioned Layout 4 section 3): elements drawn
    // over the page in this order, the last on top. Only modal dialogs
    // go in it here.
    const std::vector<Element*>& top_layer() const { return top_layer_; }
    bool in_top_layer(const Element& element) const;
    void add_to_top_layer(Element& element);
    void remove_from_top_layer(Element& element);
    // The dialog blocking the document, if any: the topmost in its top
    // layer (HTML 6.3.1). All but it and its flat tree descendants are
    // inert.
    Element* blocking_dialog() const { return top_layer_.empty() ? nullptr : top_layer_.back(); }
    bool is_inert(const Node& node) const;

    // The Window, for an event's path from the document.
    EventTarget* window = nullptr;
    // Told of changes to its nodes; set by the renderer's style engine.
    ChangeObserver* change_observer = nullptr;
    // Loads its img elements' images; set by its scripts.
    images::Loader* image_loader = nullptr;
    EventTarget* event_parent() override { return window; }
    // The first title element's text, with whitespace stripped and
    // collapsed, as the HTML spec's document.title does.
    std::u32string title() const;

private:
    net::Url url_;
    Mode mode_ = Mode::NoQuirks;
    std::vector<std::unique_ptr<Node>> nodes_;
    Element* focused_ = nullptr;
    bool focus_visible_ = false;
    std::vector<Element*> top_layer_;
};

}  // namespace dom
