// The box tree, as CSS 2.1 section 9.2 makes it from the elements'
// computed display.

#include "layout/box.h"

namespace layout {

namespace {

using css::Display;

bool is_block_level(Display d) {
    return d == Display::Block || d == Display::ListItem || d == Display::Flex || d == Display::Grid ||
           d == Display::FlowRoot;
}

// An anonymous box's style: its parent's inherited properties, and
// initial values for the rest, as CSS 2.1 section 9.2.1.1 says.
std::unique_ptr<css::ComputedStyle> anonymous_style(const css::ComputedStyle& parent) {
    auto s = std::make_unique<css::ComputedStyle>();
    s->display = Display::Block;
    s->color = parent.color;
    s->font_family = parent.font_family;
    s->font_size = parent.font_size;
    s->font_weight = parent.font_weight;
    s->italic = parent.italic;
    s->line_height = parent.line_height;
    s->text_align = parent.text_align;
    s->white_space = parent.white_space;
    s->list_style_type = parent.list_style_type;
    s->list_style_position = parent.list_style_position;
    s->custom = parent.custom;
    s->border_color = {parent.color, parent.color, parent.color, parent.color};
    s->text_decoration_color = parent.color;
    return s;
}

using FlowItem = std::variant<std::unique_ptr<BlockBox>, InlineItem>;

class Builder {
public:
    explicit Builder(const css::StyleMap& styles) : styles_(styles) {}

    std::unique_ptr<BlockBox> block_for(const dom::Element& element, std::vector<Decoration> decorations,
                                        const dom::Element* link) {
        auto box = std::make_unique<BlockBox>();
        box->element = &element;
        box->style = &style_of(element);
        add_decoration(*box->style, decorations);
        box->decorations = decorations;

        Display d = box->style->display;
        if (d == Display::Flex || d == Display::InlineFlex || d == Display::Grid || d == Display::InlineGrid) {
            add_container_items(element, *box, decorations, link);
            return box;
        }
        std::vector<FlowItem> flow;
        add_children(element, *box, decorations, link, flow);
        sort_flow(*box, std::move(flow));
        return box;
    }

private:
    // Flex and grid items, as CSS Flexbox 1 section 4 and CSS Grid 1
    // section 6 make them alike: each child element is an item, laid out
    // as a block whatever its display; each run of text is wrapped in an
    // anonymous item, unless it's only whitespace.
    void add_container_items(const dom::Element& element, BlockBox& box, const std::vector<Decoration>& decorations,
                        const dom::Element* link) {
        std::unique_ptr<BlockBox> text_item;
        bool text_visible = false;
        auto finish_text = [&] {
            if (text_item && text_visible) box.children.push_back(std::move(text_item));
            text_item.reset();
            text_visible = false;
        };
        const css::ComputedStyle& parent_style = style_of(element);
        for (const dom::Node* child : element.children()) {
            if (child->type() == dom::Node::Type::Text) {
                const auto& data = static_cast<const dom::Text*>(child)->data;
                if (!text_item) {
                    text_item = std::make_unique<BlockBox>();
                    text_item->own_style = anonymous_style(parent_style);
                    text_item->style = text_item->own_style.get();
                    text_item->decorations = box.decorations;
                }
                for (char32_t c : data)
                    if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') text_visible = true;
                text_item->inline_content.push_back(TextRun{data, &parent_style, link, box.decorations});
                continue;
            }
            const dom::Element* e = child->as_element();
            if (!e || style_of(*e).display == Display::None) continue;
            finish_text();
            const dom::Element* inner_link = link;
            if ((e->is_html(U"a") || e->is_html(U"area")) && e->has_attribute(U"href")) inner_link = e;
            box.children.push_back(block_for(*e, decorations, inner_link));
        }
        finish_text();
    }

public:

private:
    const css::ComputedStyle& style_of(const dom::Element& e) { return *styles_.at(&e); }

    static void add_decoration(const css::ComputedStyle& s, std::vector<Decoration>& decorations) {
        if (s.text_decoration_line) decorations.push_back({s.text_decoration_line, s.text_decoration_color});
    }

    // A block's children are blocks or inline content, so runs of inline
    // content beside blocks go into anonymous blocks; an inline element
    // that a block splits is closed before it and opened again after.
    void sort_flow(BlockBox& box, std::vector<FlowItem> flow) {
        bool has_blocks = false;
        for (const auto& item : flow) has_blocks = has_blocks || std::holds_alternative<std::unique_ptr<BlockBox>>(item);
        if (!has_blocks) {
            for (auto& item : flow) box.inline_content.push_back(std::move(std::get<InlineItem>(item)));
            return;
        }
        std::unique_ptr<BlockBox> anonymous;
        std::vector<InlineBox*> open;
        auto start_anonymous = [&] {
            anonymous = std::make_unique<BlockBox>();
            anonymous->own_style = anonymous_style(*box.style);
            anonymous->style = anonymous->own_style.get();
            anonymous->decorations = box.decorations;
            for (InlineBox* inline_box : open) anonymous->inline_content.push_back(InlineStart{inline_box, false});
        };
        auto finish_anonymous = [&] {
            if (!anonymous) return;
            for (auto it = open.rbegin(); it != open.rend(); ++it)
                anonymous->inline_content.push_back(InlineEnd{*it, false});
            box.children.push_back(std::move(anonymous));
        };
        for (auto& item : flow) {
            if (auto* block = std::get_if<std::unique_ptr<BlockBox>>(&item)) {
                finish_anonymous();
                box.children.push_back(std::move(*block));
                continue;
            }
            if (!anonymous) start_anonymous();
            InlineItem& inline_item = std::get<InlineItem>(item);
            if (auto* start = std::get_if<InlineStart>(&inline_item)) open.push_back(start->box);
            if (std::holds_alternative<InlineEnd>(inline_item)) open.pop_back();
            anonymous->inline_content.push_back(std::move(inline_item));
        }
        finish_anonymous();
        // The inline boxes and atomic blocks stay owned by the box that
        // made them.
    }

    void add_children(const dom::Element& parent, BlockBox& owner, const std::vector<Decoration>& decorations,
                      const dom::Element* link, std::vector<FlowItem>& flow) {
        const css::ComputedStyle& parent_style = style_of(parent);
        int ordinal = 0;
        for (const dom::Node* child : parent.children()) {
            if (child->type() == dom::Node::Type::Text) {
                flow.push_back(InlineItem{TextRun{static_cast<const dom::Text*>(child)->data, &parent_style, link,
                                                  decorations}});
                continue;
            }
            const dom::Element* element = child->as_element();
            if (!element) continue;
            const css::ComputedStyle& s = style_of(*element);
            if (s.display == Display::None) continue;

            const dom::Element* inner_link = link;
            if ((element->is_html(U"a") || element->is_html(U"area")) && element->has_attribute(U"href"))
                inner_link = element;

            if (is_block_level(s.display)) {
                auto block = block_for(*element, decorations, inner_link);
                if (s.display == Display::ListItem) block->list_ordinal = ++ordinal;
                flow.push_back(std::move(block));
            } else if (s.display == Display::InlineBlock || s.display == Display::InlineFlex ||
                       s.display == Display::InlineGrid) {
                // Decorations don't reach into atomic inlines.
                auto block = block_for(*element, {}, inner_link);
                flow.push_back(InlineItem{Atomic{block.get()}});
                owner.atomic_boxes.push_back(std::move(block));
            } else if (element->is_html(U"br")) {
                flow.push_back(InlineItem{LineBreak{&s}});
            } else {
                auto inline_box = std::make_unique<InlineBox>(InlineBox{element, &s});
                InlineBox* raw = inline_box.get();
                owner.inline_boxes.push_back(std::move(inline_box));
                std::vector<Decoration> inner = decorations;
                add_decoration(s, inner);
                flow.push_back(InlineItem{InlineStart{raw, true}});
                add_children(*element, owner, inner, inner_link, flow);
                flow.push_back(InlineItem{InlineEnd{raw, true}});
            }
        }
    }

    const css::StyleMap& styles_;
};

}  // namespace

std::unique_ptr<BlockBox> build_box_tree(const dom::Document& document, const css::StyleMap& styles) {
    const dom::Element* root = document.document_element();
    if (!root || styles.at(root)->display == Display::None) return nullptr;
    return Builder(styles).block_for(*root, {}, nullptr);
}

}  // namespace layout
