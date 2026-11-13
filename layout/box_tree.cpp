#include <algorithm>
#include <initializer_list>
#include <string_view>

#include "layout/box.h"

namespace layout {

namespace {

bool one_of(std::u32string_view s, std::initializer_list<std::u32string_view> names) {
    return std::find(names.begin(), names.end(), s) != names.end();
}

bool ascii_iequals(std::u32string_view a, std::u32string_view b) {
    auto lower = [](char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; };
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

// What the boxes inside an element inherit from it.
struct Context {
    bool preserve_whitespace = false;
    const dom::Element* link = nullptr;
};

class Builder {
public:
    std::unique_ptr<BlockBox> block_for(const dom::Element& element, Context context) {
        auto box = std::make_unique<BlockBox>();
        box->element = &element;
        if (element.ns() == dom::Namespace::Html &&
            one_of(element.local_name(), {U"pre", U"listing", U"plaintext", U"xmp"}))
            context.preserve_whitespace = true;

        // The flow of blocks and inline content, before any anonymous
        // blocks are made.
        std::vector<std::variant<std::unique_ptr<BlockBox>, InlineItem>> flow;
        add_children(element, context, flow);

        bool has_blocks = std::any_of(flow.begin(), flow.end(), [](const auto& item) {
            return std::holds_alternative<std::unique_ptr<BlockBox>>(item);
        });
        if (!has_blocks) {
            for (auto& item : flow) box->inline_content.push_back(std::move(std::get<InlineItem>(item)));
            return box;
        }
        // Runs of inline content between blocks go in anonymous blocks.
        std::unique_ptr<BlockBox> anonymous;
        for (auto& item : flow) {
            if (auto* block = std::get_if<std::unique_ptr<BlockBox>>(&item)) {
                if (anonymous) box->children.push_back(std::move(anonymous));
                box->children.push_back(std::move(*block));
            } else {
                if (!anonymous) anonymous = std::make_unique<BlockBox>();
                anonymous->inline_content.push_back(std::move(std::get<InlineItem>(item)));
            }
        }
        if (anonymous) box->children.push_back(std::move(anonymous));
        return box;
    }

private:
    // An inline element's children join its parent's flow, so a block
    // inside an inline element ends up beside the inline content around
    // it, breaking the inline element around it as CSS 2.1 says.
    void add_children(const dom::Node& parent, Context context,
                      std::vector<std::variant<std::unique_ptr<BlockBox>, InlineItem>>& flow) {
        for (const dom::Node* child : parent.children()) {
            if (child->type() == dom::Node::Type::Text) {
                flow.push_back(TextRun{static_cast<const dom::Text*>(child)->data, context.preserve_whitespace,
                                       context.link});
                continue;
            }
            const dom::Element* element = child->as_element();
            if (!element) continue;
            switch (display_of(*element)) {
            case Display::None:
                break;
            case Display::Block:
                flow.push_back(block_for(*element, context));
                break;
            case Display::Inline: {
                if (element->is_html(U"br")) {
                    flow.push_back(LineBreak{});
                    break;
                }
                Context inner = context;
                if ((element->is_html(U"a") || element->is_html(U"area")) && element->has_attribute(U"href"))
                    inner.link = element;
                add_children(*element, inner, flow);
                break;
            }
            }
        }
    }
};

}  // namespace

Display display_of(const dom::Element& e) {
    // SVG and MathML aren't drawn, so their elements are inline and any
    // text in them shows.
    if (e.ns() != dom::Namespace::Html) return Display::Inline;

    const std::u32string& n = e.local_name();
    if (one_of(n, {U"area", U"base", U"basefont", U"datalist", U"head", U"link", U"meta", U"noembed",
                   U"noframes", U"param", U"rp", U"script", U"style", U"template", U"title"}))
        return Display::None;
    if (auto hidden = e.attribute(U"hidden"); hidden && !ascii_iequals(*hidden, U"until-found") && n != U"embed")
        return Display::None;
    if (n == U"input") {
        if (auto type = e.attribute(U"type"); type && ascii_iequals(*type, U"hidden")) return Display::None;
    }
    if (n == U"dialog" && !e.has_attribute(U"open")) return Display::None;

    if (one_of(n, {U"html", U"body", U"address", U"blockquote", U"center", U"dialog", U"div", U"figure",
                   U"figcaption", U"footer", U"form", U"header", U"hr", U"legend", U"listing", U"main", U"p",
                   U"plaintext", U"pre", U"search", U"xmp", U"article", U"aside", U"h1", U"h2", U"h3", U"h4",
                   U"h5", U"h6", U"hgroup", U"nav", U"section", U"dir", U"dd", U"dl", U"dt", U"menu", U"ol",
                   U"ul", U"li", U"fieldset", U"details", U"summary"}))
        return Display::Block;
    // Tables are blocks until there's table layout.
    if (one_of(n, {U"table", U"caption", U"colgroup", U"col", U"thead", U"tbody", U"tfoot", U"tr", U"td", U"th"}))
        return Display::Block;
    return Display::Inline;
}

std::unique_ptr<BlockBox> build_box_tree(const dom::Document& document) {
    const dom::Element* root = document.document_element();
    if (!root || display_of(*root) == Display::None) return nullptr;
    return Builder().block_for(*root, {});
}

}  // namespace layout
