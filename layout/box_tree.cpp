// The box tree, as CSS 2.1 section 9.2 makes it from the elements'
// computed display.

#include "layout/box.h"
#include "layout/layout.h"

#include <functional>
#include <unordered_map>

#include "forms/elements.h"
#include "images/image_element.h"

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

// The flat tree: a shadow host shows its shadow tree, not its children.
const std::vector<dom::Node*>& children_of(const dom::Element& e) {
    return e.shadow_root() ? e.shadow_root()->children() : e.children();
}

// A text node's run, its characters each drawn as a shape where
// -webkit-text-security says.
TextRun text_run(const dom::Text& node, const css::ComputedStyle& style, const dom::Element* link,
                 std::vector<Decoration> decorations) {
    TextRun run{node.data, &style, link, std::move(decorations), &node};
    using S = css::TextSecurity;
    if (style.text_security != S::None) {
        char32_t shape = style.text_security == S::Disc ? U'•' : style.text_security == S::Circle ? U'◦' : U'■';
        for (char32_t& c : run.text) c = shape;
    }
    return run;
}

// An absolutely positioned box in a flow: among inline content if any is
// beside it, else among the blocks; either way it splits nothing.
struct Positioned {
    std::unique_ptr<BlockBox> box;
};
using FlowItem = std::variant<std::unique_ptr<BlockBox>, InlineItem, Positioned>;
using Nodes = std::vector<const dom::Node*>;

bool is_whitespace_only(const dom::Node* node) {
    if (node->type() != dom::Node::Type::Text) return false;
    for (char32_t c : static_cast<const dom::Text*>(node)->data)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') return false;
    return true;
}

// A proper table child (CSS Tables 3 section 2.1.1): what a table holds
// directly, besides rows of cells.
bool is_proper_table_child(Display d) {
    return d == Display::TableRowGroup || d == Display::TableHeaderGroup || d == Display::TableFooterGroup ||
           d == Display::TableRow || d == Display::TableColumnGroup || d == Display::TableColumn ||
           d == Display::TableCaption;
}

bool is_row_group(Display d) {
    return d == Display::TableRowGroup || d == Display::TableHeaderGroup || d == Display::TableFooterGroup;
}

class Builder {
public:
    Builder(const css::StyleMap& styles, const css::PseudoStyles& pseudo, const GeneratedTexts& generated,
            std::unique_ptr<BlockBox>& old)
        : styles_(styles), pseudo_(pseudo), generated_(generated) {
        if (old) collect(old);
    }

    std::unique_ptr<BlockBox> block_for(const dom::Element& element, std::vector<Decoration> decorations,
                                        const dom::Element* link, int ordinal = 0) {
        if (auto kept = keep(element, decorations, link, ordinal)) return kept;
        auto box = build(element, decorations, link);
        box->inherited_decorations = std::move(decorations);
        box->link = link;
        box->list_ordinal = ordinal;
        return box;
    }

private:
    // The old tree's boxes by element, each where it's owned, so a kept
    // one can be moved out. A table's is its wrapper; inside a table,
    // nothing is kept on its own.
    void collect(std::unique_ptr<BlockBox>& slot) {
        BlockBox& box = *slot;
        if (box.table_part<BlockBox::TableWrapper>()) {
            for (auto& child : box.children)
                if (child->table_part<BlockBox::TableGrid>() && child->element) old_.emplace(child->element, &slot);
            return;
        }
        if (box.element && box.pseudo == BlockBox::Pseudo::None) old_.emplace(box.element, &slot);
        for (auto& child : box.children) collect(child);
        for (auto& atomic : box.atomic_boxes) collect(atomic);
    }

    // An element's old box, if it and everything in it is unchanged and
    // it's built in the same context.
    std::unique_ptr<BlockBox> keep(const dom::Element& element, const std::vector<Decoration>& decorations,
                                   const dom::Element* link, int ordinal) {
        if (in_table_ || element.needs_reattach || element.child_needs_reattach) return nullptr;
        auto it = old_.find(&element);
        if (it == old_.end() || !*it->second) return nullptr;
        const BlockBox& old = **it->second;
        if (old.inherited_decorations != decorations || old.link != link || old.list_ordinal != ordinal)
            return nullptr;
        return std::move(*it->second);
    }

    std::unique_ptr<BlockBox> build(const dom::Element& element, std::vector<Decoration> decorations,
                                    const dom::Element* link) {
        auto box = std::make_unique<BlockBox>();
        box->element = &element;
        box->style = &style_of(element);
        add_decoration(*box->style, decorations);
        box->decorations = decorations;

        if (is_svg_root(element)) {
            add_svg_shapes(element, *box);
            return box;
        }
        if (auto* image = dynamic_cast<const images::ImageElement*>(&element)) {
            // An image shown has no boxes inside; one that can't be shown
            // has its fallback.
            if (!image->potentially_available()) add_image_fallback(*image, *box, link);
            return box;
        }
        Display d = box->style->display;
        if (d == Display::Table || d == Display::InlineTable) {
            Nodes children(children_of(element).begin(), children_of(element).end());
            return make_table(&element, *box->style, children, decorations, link, d == Display::InlineTable);
        }
        if (d == Display::Flex || d == Display::InlineFlex || d == Display::Grid || d == Display::InlineGrid) {
            add_container_items(element, *box, decorations, link);
            return box;
        }
        std::vector<FlowItem> flow;
        add_children(element, *box, decorations, link, flow);
        sort_flow(*box, std::move(flow));
        return box;
    }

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
        auto generated = [&](BlockBox::Pseudo kind) {
            std::vector<FlowItem> flow;
            add_generated(element, kind, box, decorations, link, flow, true);
            for (auto& item : flow) {
                if (auto* b = std::get_if<std::unique_ptr<BlockBox>>(&item)) box.children.push_back(std::move(*b));
                else if (auto* p = std::get_if<Positioned>(&item)) box.children.push_back(std::move(p->box));
            }
        };
        generated(BlockBox::Pseudo::Before);
        for (const dom::Node* child : children_of(element)) {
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
                text_item->inline_content.push_back(text_run(*static_cast<const dom::Text*>(child), parent_style, link, box.decorations));
                continue;
            }
            const dom::Element* e = child->as_element();
            if (!e || style_of(*e).display == Display::None || e->document().in_top_layer(*e)) continue;
            finish_text();
            const dom::Element* inner_link = link;
            if ((e->is_html(U"a") || e->is_html(U"area")) && e->has_attribute(U"href")) inner_link = e;
            bool positioned = style_of(*e).position == css::Position::Absolute || style_of(*e).position == css::Position::Fixed;
            box.children.push_back(block_for(*e, positioned ? std::vector<Decoration>{} : decorations, inner_link));
        }
        finish_text();
        generated(BlockBox::Pseudo::After);
    }

    const css::ComputedStyle& style_of(const dom::Element& e) { return *styles_.at(&e); }

    // A broken img's fallback, the boxes Blink's alt-text shadow tree
    // makes: a broken-image icon and the alt text. With a size of its own
    // and no alt, it keeps that size, framed in silver, the icon only if
    // there's room; otherwise it's as big as its contents, and the icon
    // only shows if it represents something.
    void add_image_fallback(const images::ImageElement& image, BlockBox& box, const dom::Element* link) {
        const css::ComputedStyle& host = *box.style;
        auto fixed = [](const css::LengthPercentageAuto& v) -> std::optional<double> {
            if (auto* px = std::get_if<css::Px>(&v)) return px->v;
            return std::nullopt;
        };
        bool w = !std::holds_alternative<css::Auto>(host.width), h = !std::holds_alternative<css::Auto>(host.height);
        bool has_size = (w && h) || (host.aspect_ratio && (w || h));
        bool replaced = image.fallback_as_replaced(has_size);
        // Laid out as a block flow, which inline is inline-block.
        box.own_style = std::make_unique<css::ComputedStyle>(host);
        if (host.display == Display::Inline) box.own_style->display = Display::InlineBlock;
        if (!replaced) {
            box.own_style->width = css::Auto{};
            box.own_style->height = css::Auto{};
            box.own_style->aspect_ratio.reset();
        }
        box.style = box.own_style.get();

        // Blink's ImageSmallerThanAltImage: 16px for the icon, 2 for the
        // frame.
        constexpr double kPixelsForAltImage = 18;
        bool small = (fixed(host.width) && *fixed(host.width) < kPixelsForAltImage) ||
                     (fixed(host.height) && *fixed(host.height) < kPixelsForAltImage);
        bool icon = replaced ? !small : !image.represents_nothing();
        std::u32string alt = image.attribute(U"alt").value_or(U"");

        BlockBox* holder = &box;
        if (replaced) {
            auto container = std::make_unique<BlockBox>();
            container->own_style = anonymous_style(host);
            css::ComputedStyle& c = *container->own_style;
            c.display = Display::FlowRoot;
            c.overflow_x = c.overflow_y = css::Overflow::Hidden;
            c.width = css::Percent{100};
            c.height = css::Percent{100};
            c.box_sizing = css::BoxSizing::BorderBox;
            if (!small) {
                for (int side = 0; side < 4; side++) {
                    c.border_width[side] = 1;
                    c.border_style[side] = css::BorderStyle::Solid;
                    c.border_color[side] = css::Rgba{0xC0, 0xC0, 0xC0, 1};
                    c.padding[side] = css::Px{1};
                }
            }
            container->style = container->own_style.get();
            holder = container.get();
            box.children.push_back(std::move(container));
        }
        if (icon) {
            auto glyph = std::make_unique<BlockBox>();
            glyph->own_style = anonymous_style(*holder->style);
            glyph->own_style->display = Display::InlineBlock;
            glyph->own_style->width = css::Px{16};
            glyph->own_style->height = css::Px{16};
            glyph->style = glyph->own_style.get();
            glyph->broken_image_icon = true;
            holder->inline_content.push_back(Atomic{glyph.get()});
            holder->atomic_boxes.push_back(std::move(glyph));
        }
        if (!alt.empty()) holder->inline_content.push_back(TextRun{alt, holder->style, link, {}, nullptr});
    }

    static void add_decoration(const css::ComputedStyle& s, std::vector<Decoration>& decorations) {
        if (s.text_decoration_line)
            decorations.push_back({s.text_decoration_line, s.text_decoration_color, s.text_underline_offset});
    }

    // A block's children are blocks or inline content, so runs of inline
    // content beside blocks go into anonymous blocks; an inline element
    // that a block splits is closed before it and opened again after.
    void sort_flow(BlockBox& box, std::vector<FlowItem> flow) {
        bool has_blocks = false;
        for (const auto& item : flow) has_blocks = has_blocks || std::holds_alternative<std::unique_ptr<BlockBox>>(item);
        auto inline_positioned = [&](Positioned& p, BlockBox& holder) {
            holder.inline_content.push_back(OutOfFlow{p.box.get()});
            box.atomic_boxes.push_back(std::move(p.box));
        };
        if (!has_blocks) {
            for (auto& item : flow) {
                if (auto* p = std::get_if<Positioned>(&item)) inline_positioned(*p, box);
                else box.inline_content.push_back(std::move(std::get<InlineItem>(item)));
            }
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
            if (auto* p = std::get_if<Positioned>(&item)) {
                if (anonymous) inline_positioned(*p, *anonymous);
                else box.children.push_back(std::move(p->box));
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
        Nodes children(children_of(parent).begin(), children_of(parent).end());
        add_generated(parent, BlockBox::Pseudo::Before, owner, decorations, link, flow);
        add_nodes(children, style_of(parent), owner, decorations, link, flow);
        add_generated(parent, BlockBox::Pseudo::After, owner, decorations, link, flow);
    }

    void add_nodes(const Nodes& nodes, const css::ComputedStyle& parent_style, BlockBox& owner,
                   const std::vector<Decoration>& decorations, const dom::Element* link, std::vector<FlowItem>& flow) {
        int ordinal = 0;
        for (size_t i = 0; i < nodes.size(); i++) {
            const dom::Node* child = nodes[i];
            if (const dom::Element* e = child->as_element(); e && style_of(*e).display != Display::None &&
                                                             (is_proper_table_child(style_of(*e).display) ||
                                                              style_of(*e).display == Display::TableCell)) {
                // Table parts outside a table: an anonymous table goes
                // round each run of them (section 2.2.1, step 3).
                Nodes run;
                size_t j = i;
                for (; j < nodes.size(); j++) {
                    const dom::Element* x = nodes[j]->as_element();
                    if (x && (is_proper_table_child(style_of(*x).display) || style_of(*x).display == Display::TableCell))
                        run.push_back(nodes[j]);
                    else if (!is_whitespace_only(nodes[j]) && !(x && style_of(*x).display == Display::None))
                        break;
                }
                i = j - 1;
                bool inline_context = parent_style.display == Display::Inline;
                auto table = make_table(nullptr, parent_style, run, decorations, link, inline_context);
                if (inline_context) {
                    flow.push_back(InlineItem{Atomic{table.get()}});
                    owner.atomic_boxes.push_back(std::move(table));
                } else {
                    flow.push_back(std::move(table));
                }
                continue;
            }
            if (child->type() == dom::Node::Type::Text) {
                flow.push_back(InlineItem{text_run(*static_cast<const dom::Text*>(child), parent_style, link, decorations)});
                continue;
            }
            const dom::Element* element = child->as_element();
            if (!element) continue;
            const css::ComputedStyle& s = style_of(*element);
            if (s.display == Display::None || element->document().in_top_layer(*element)) continue;

            const dom::Element* inner_link = link;
            if ((element->is_html(U"a") || element->is_html(U"area")) && element->has_attribute(U"href"))
                inner_link = element;

            if (s.position == css::Position::Absolute || s.position == css::Position::Fixed) {
                // Decorations don't reach into it (CSS Text Decoration 3
                // section 2.1).
                flow.push_back(Positioned{block_for(*element, {}, inner_link)});
            } else if (s.display == Display::Table) {
                flow.push_back(block_for(*element, decorations, inner_link));
            } else if (is_block_level(s.display)) {
                int number = s.display == Display::ListItem ? ++ordinal : 0;
                flow.push_back(block_for(*element, decorations, inner_link, number));
            } else if (s.display == Display::InlineBlock || s.display == Display::InlineFlex ||
                       s.display == Display::InlineGrid || s.display == Display::InlineTable ||
                       dynamic_cast<const images::ImageElement*>(element) || is_svg_root(*element)) {
                // An inline img or svg is atomic, replaced (or for an img,
                // showing its fallback).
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

    // ---- Tables (CSS Tables 3 section 2.2) ----

    // A table: its wrapper box, holding its captions and its table grid
    // box, which holds its rows and columns. The table's margins are the
    // wrapper's (section 3.6.1). `element` is null for an anonymous one.
    std::unique_ptr<BlockBox> make_table(const dom::Element* element, const css::ComputedStyle& style,
                                         const Nodes& nodes, const std::vector<Decoration>& decorations,
                                         const dom::Element* link, bool inline_table) {
        in_table_++;
        struct Leave {
            int& depth;
            ~Leave() { depth--; }
        } leave{in_table_};
        auto wrapper = std::make_unique<BlockBox>();
        wrapper->table.emplace(BlockBox::TableWrapper{});
        wrapper->own_style = anonymous_style(style);
        wrapper->own_style->display = inline_table ? Display::InlineBlock : Display::Block;
        if (element) wrapper->own_style->margin = style.margin;
        wrapper->style = wrapper->own_style.get();
        wrapper->decorations = decorations;

        auto grid = std::make_unique<BlockBox>();
        grid->table.emplace(BlockBox::TableGrid{});
        grid->element = element;
        if (element) {
            grid->own_style = std::make_unique<css::ComputedStyle>(style);
            grid->own_style->margin = {css::Px{0}, css::Px{0}, css::Px{0}, css::Px{0}};
        } else {
            grid->own_style = anonymous_style(style);
            grid->own_style->display = Display::Table;
        }
        grid->style = grid->own_style.get();
        grid->decorations = decorations;

        Nodes stray;
        auto flush = [&] {
            add_anonymous_row(*grid, stray, decorations, link);
            stray.clear();
        };
        for (const dom::Node* node : nodes) {
            const dom::Element* e = node->as_element();
            Display d = e ? style_of(*e).display : Display::Inline;
            if (e && d == Display::None) continue;
            if (!e || !is_proper_table_child(d)) {
                stray.push_back(node);
                continue;
            }
            flush();
            if (d == Display::TableCaption) {
                auto caption = block_for(*e, decorations, link);
                caption->table.emplace(BlockBox::TableCaption{});
                wrapper->children.push_back(std::move(caption));
            } else if (d == Display::TableColumnGroup || d == Display::TableColumn) {
                grid->table_part<BlockBox::TableGrid>()->columns.push_back(column_box(*e));
            } else if (is_row_group(d)) {
                grid->children.push_back(row_group_box(*e, decorations, link));
            } else {
                grid->children.push_back(row_box(*e, decorations, link));
            }
        }
        flush();
        wrapper->children.push_back(std::move(grid));
        return wrapper;
    }

    // A column, or a column group with only its columns kept (2.2.1,
    // step 1).
    std::unique_ptr<BlockBox> column_box(const dom::Element& e) {
        auto box = std::make_unique<BlockBox>();
        box->element = &e;
        box->style = &style_of(e);
        if (box->style->display == Display::TableColumn) {
            box->table.emplace(BlockBox::TableColumn{});
            return box;
        }
        box->table.emplace(BlockBox::TableColumnGroup{});
        for (const dom::Node* child : children_of(e))
            if (const dom::Element* c = child->as_element(); c && style_of(*c).display == Display::TableColumn)
                box->children.push_back(column_box(*c));
        return box;
    }

    std::unique_ptr<BlockBox> row_group_box(const dom::Element& e, const std::vector<Decoration>& decorations,
                                            const dom::Element* link) {
        auto box = std::make_unique<BlockBox>();
        box->table.emplace(BlockBox::TableRowGroup{});
        box->element = &e;
        box->style = &style_of(e);
        Nodes stray;
        for (const dom::Node* child : children_of(e)) {
            const dom::Element* c = child->as_element();
            if (c && style_of(*c).display == Display::None) continue;
            if (c && style_of(*c).display == Display::TableRow) {
                add_anonymous_row(*box, stray, decorations, link);
                stray.clear();
                box->children.push_back(row_box(*c, decorations, link));
            } else {
                stray.push_back(child);
            }
        }
        add_anonymous_row(*box, stray, decorations, link);
        return box;
    }

    std::unique_ptr<BlockBox> row_box(const dom::Element& e, const std::vector<Decoration>& decorations,
                                      const dom::Element* link) {
        auto box = std::make_unique<BlockBox>();
        box->table.emplace(BlockBox::TableRow{});
        box->element = &e;
        box->style = &style_of(e);
        Nodes children(children_of(e).begin(), children_of(e).end());
        add_cells(*box, children, decorations, link);
        return box;
    }

    // An anonymous row around a run of a table's or row group's children
    // that aren't rows; a run of only whitespace goes instead.
    void add_anonymous_row(BlockBox& parent, const Nodes& nodes, const std::vector<Decoration>& decorations,
                           const dom::Element* link) {
        bool content = false;
        for (const dom::Node* n : nodes) content |= !is_whitespace_only(n);
        if (!content) return;
        auto row = std::make_unique<BlockBox>();
        row->table.emplace(BlockBox::TableRow{});
        row->own_style = anonymous_style(*parent.style);
        row->own_style->display = Display::TableRow;
        row->style = row->own_style.get();
        add_cells(*row, nodes, decorations, link);
        parent.children.push_back(std::move(row));
    }

    // A row's cells, with an anonymous cell around each run of anything
    // else.
    void add_cells(BlockBox& row, const Nodes& nodes, const std::vector<Decoration>& decorations,
                   const dom::Element* link) {
        Nodes stray;
        auto flush = [&] {
            bool content = false;
            for (const dom::Node* n : stray) content |= !is_whitespace_only(n);
            if (content) {
                auto cell = std::make_unique<BlockBox>();
                cell->table.emplace(BlockBox::TableCell{});
                cell->own_style = anonymous_style(*row.style);
                cell->own_style->display = Display::TableCell;
                cell->style = cell->own_style.get();
                cell->decorations = decorations;
                std::vector<FlowItem> flow;
                add_nodes(stray, *row.style, *cell, decorations, link, flow);
                sort_flow(*cell, std::move(flow));
                row.children.push_back(std::move(cell));
            }
            stray.clear();
        };
        for (const dom::Node* node : nodes) {
            const dom::Element* e = node->as_element();
            if (e && style_of(*e).display == Display::None) continue;
            if (e && style_of(*e).display == Display::TableCell) {
                flush();
                const dom::Element* inner_link = link;
                if ((e->is_html(U"a") || e->is_html(U"area")) && e->has_attribute(U"href")) inner_link = e;
                auto cell = block_for(*e, decorations, inner_link);
                cell->table.emplace(BlockBox::TableCell{});
                row.children.push_back(std::move(cell));
            } else {
                stray.push_back(node);
            }
        }
        flush();
    }

    // An element's ::before or ::after, with its text, as a box of the
    // kind its display makes, in the flow among its children.
    // A flex or grid container's are items, blockified.
    void add_generated(const dom::Element& e, BlockBox::Pseudo kind, BlockBox& owner,
                       std::vector<Decoration> decorations, const dom::Element* link, std::vector<FlowItem>& flow,
                       bool as_item = false) {
        auto g = generated_.find(&e);
        if (g == generated_.end()) return;
        const auto& text = kind == BlockBox::Pseudo::Before ? g->second.before : g->second.after;
        if (!text) return;
        const css::ComputedStyle& s = *(kind == BlockBox::Pseudo::Before ? pseudo_.before : pseudo_.after).at(&e);
        bool positioned = s.position == css::Position::Absolute || s.position == css::Position::Fixed;
        if (positioned) decorations.clear();
        add_decoration(s, decorations);
        TextRun run{*text, &s, link, decorations, nullptr};
        auto block = [&] {
            auto box = std::make_unique<BlockBox>();
            box->element = &e;
            box->pseudo = kind;
            box->style = &s;
            box->decorations = decorations;
            if (s.display == Display::Flex || s.display == Display::InlineFlex || s.display == Display::Grid ||
                s.display == Display::InlineGrid) {
                // Its text is an anonymous item.
                auto item = std::make_unique<BlockBox>();
                item->own_style = anonymous_style(s);
                item->style = item->own_style.get();
                item->decorations = decorations;
                item->inline_content.push_back(std::move(run));
                box->children.push_back(std::move(item));
            } else {
                box->inline_content.push_back(std::move(run));
            }
            return box;
        };
        if (positioned) {
            flow.push_back(Positioned{block()});
        } else if (as_item || is_block_level(s.display) || s.display == Display::Table) {
            flow.push_back(block());
        } else if (s.display == Display::InlineBlock || s.display == Display::InlineFlex ||
                   s.display == Display::InlineGrid || s.display == Display::InlineTable) {
            auto box = block();
            flow.push_back(InlineItem{Atomic{box.get()}});
            owner.atomic_boxes.push_back(std::move(box));
        } else {
            auto inline_box = std::make_unique<InlineBox>(InlineBox{&e, &s});
            InlineBox* raw = inline_box.get();
            owner.inline_boxes.push_back(std::move(inline_box));
            flow.push_back(InlineItem{InlineStart{raw, true}});
            flow.push_back(InlineItem{std::move(run)});
            flow.push_back(InlineItem{InlineEnd{raw, true}});
        }
    }

    // The rect and line elements in an svg, in order, through g and
    // nested svg elements, leaving out those with display none.
    void add_svg_shapes(const dom::Element& e, BlockBox& box) {
        for (const dom::Node* child : e.children()) {
            const dom::Element* c = child->as_element();
            if (!c || c->ns() != dom::Namespace::Svg) continue;
            auto it = styles_.find(c);
            if (it == styles_.end() || it->second->display == Display::None) continue;
            const std::u32string& n = c->local_name();
            if (n == U"rect" || n == U"line") box.svg_shapes.push_back({c, it->second.get()});
            else if (n == U"g" || n == U"svg" || n == U"a") add_svg_shapes(*c, box);
        }
    }

    const css::StyleMap& styles_;
    const css::PseudoStyles& pseudo_;
    const GeneratedTexts& generated_;
    std::unordered_map<const dom::Element*, std::unique_ptr<BlockBox>*> old_;
    int in_table_ = 0;
};

// ---- Counters (CSS Lists 3 section 4) ----

// A counter's value in a style, as counter() shows it: list-style-type's
// styles, alphabetic and roman ones falling back to decimal out of
// their range.
std::u32string counter_text(css::ListStyleType style, int n) {
    using L = css::ListStyleType;
    auto decimal = [](int v) {
        std::u32string out;
        for (char c : std::to_string(v)) out += static_cast<char32_t>(c);
        return out;
    };
    switch (style) {
    case L::None: return U"";
    case L::Disc: return U"•";
    case L::Circle: return U"◦";
    case L::Square: return U"▪";
    case L::Decimal: return decimal(n);
    case L::LowerAlpha:
    case L::UpperAlpha: {
        if (n < 1) return decimal(n);
        std::u32string out;
        for (int v = n; v > 0; v = (v - 1) / 26)
            out.insert(out.begin(), (style == L::UpperAlpha ? U'A' : U'a') + (v - 1) % 26);
        return out;
    }
    case L::LowerRoman:
    case L::UpperRoman: {
        if (n < 1 || n > 3999) return decimal(n);
        static const std::pair<int, const char*> numerals[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"},
                                                               {100, "c"},  {90, "xc"},  {50, "l"},  {40, "xl"},
                                                               {10, "x"},   {9, "ix"},   {5, "v"},   {4, "iv"},
                                                               {1, "i"}};
        std::u32string out;
        int v = n;
        for (auto [value, text] : numerals)
            for (; v >= value; v -= value)
                for (const char* c = text; *c; c++)
                    out += static_cast<char32_t>(style == L::UpperRoman ? *c - 32 : *c);
        return out;
    }
    }
    return decimal(n);
}

// The counters in scope as the tree is walked in order: each made by an
// element, for the rest of its parent's children and their descendants
// (CSS Lists 3 section 4.3).
class Counters {
public:
    // counter-reset, then counter-increment, then counter-set (section 4),
    // for an element or pseudo-element whose parent is `parent`. A list
    // item increments list-item unless it says what to do with it.
    void apply(const css::ComputedStyle& s, const dom::Node* parent) {
        for (const auto& [name, value] : s.counter_reset) {
            // One made by a previous sibling is replaced; one from an
            // ancestor stays, the new one nested in it (section 4.4.2).
            if (Instance* i = innermost(name); i && i->parent == parent) i->value = value;
            else stack_.push_back({name, value, parent});
        }
        bool list_item = false;
        for (const auto& [name, value] : s.counter_increment) {
            list_item = list_item || name == U"list-item";
            find_or_make(name, parent).value += value;
        }
        if (s.display == Display::ListItem && !list_item) find_or_make(U"list-item", parent).value += 1;
        for (const auto& [name, value] : s.counter_set) find_or_make(name, parent).value = value;
    }

    // The text of a content list, for an element.
    std::u32string text(const css::Content& content, const dom::Element& e, const dom::Node* parent) {
        std::u32string out;
        for (const css::ContentItem& item : content.items) {
            using K = css::ContentItem::Kind;
            if (item.kind == K::String) {
                out += item.text;
            } else if (item.kind == K::Attr) {
                out += e.attribute(item.text).value_or(U"");
            } else if (item.kind == K::Counter) {
                out += counter_text(item.style, find_or_make(item.text, parent).value);
            } else {
                find_or_make(item.text, parent);
                bool first = true;
                for (const Instance& i : stack_) {
                    if (i.name != item.text) continue;
                    if (!first) out += item.separator;
                    out += counter_text(item.style, i.value);
                    first = false;
                }
            }
        }
        return out;
    }

    // The counters made by an element's children end with it.
    void leave(const dom::Node* element) {
        std::erase_if(stack_, [&](const Instance& i) { return i.parent == element; });
    }

private:
    struct Instance {
        std::u32string name;
        int value;
        const dom::Node* parent;  // of the element that made it
    };
    Instance* innermost(const std::u32string& name) {
        for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
            if (it->name == name) return &*it;
        return nullptr;
    }
    // A counter used without one in scope is made, at 0 (section 4.5).
    Instance& find_or_make(const std::u32string& name, const dom::Node* parent) {
        if (Instance* i = innermost(name)) return *i;
        stack_.push_back({name, 0, parent});
        return stack_.back();
    }
    std::vector<Instance> stack_;
};

// Whether an element can have ::before and ::after: not an img or a
// form control but a button, as in Blink, whose LayoutObjects for them
// have no children.
bool has_generated_content(const dom::Element& e) {
    if (dynamic_cast<const images::ImageElement*>(&e) || e.ns() != dom::Namespace::Html) return false;
    auto* control = dynamic_cast<const forms::Control*>(&e);
    return !control || dynamic_cast<const forms::ButtonElement*>(&e);
}

// The text of each ::before and ::after with content to show, from a
// walk of the flat tree in order, skipping what has display none, which
// counts nothing (section 4.5).
GeneratedTexts generate_texts(const dom::Element& root, const css::StyleMap& styles, const css::PseudoStyles& pseudo) {
    GeneratedTexts out;
    Counters counters;
    auto shown = [](const css::ComputedStyle* s) {
        return s && s->content.kind == css::Content::Kind::List && s->display != Display::None;
    };
    std::function<void(const dom::Element&)> visit = [&](const dom::Element& e) {
        auto it = styles.find(&e);
        if (it == styles.end() || it->second->display == Display::None) return;
        counters.apply(*it->second, e.flat_parent());
        GeneratedText text;
        bool generates = has_generated_content(e);
        auto before = pseudo.before.find(&e);
        if (generates && before != pseudo.before.end() && shown(before->second.get())) {
            counters.apply(*before->second, &e);
            text.before = counters.text(before->second->content, e, &e);
        }
        const auto& children = e.shadow_root() ? e.shadow_root()->children() : e.children();
        for (const dom::Node* child : children)
            if (const dom::Element* c = child->as_element()) visit(*c);
        auto after = pseudo.after.find(&e);
        if (generates && after != pseudo.after.end() && shown(after->second.get())) {
            counters.apply(*after->second, &e);
            text.after = counters.text(after->second->content, e, &e);
        }
        counters.leave(&e);
        if (e.shadow_root()) counters.leave(e.shadow_root());
        if (text.before || text.after) out[&e] = std::move(text);
    };
    visit(root);
    return out;
}

// Each box's parent, the box its position is relative to.
void link_parents(BlockBox& box) {
    for (auto& child : box.children) {
        child->parent = &box;
        link_parents(*child);
    }
    for (auto& item : box.inline_content) {
        BlockBox* b = std::holds_alternative<Atomic>(item)      ? std::get<Atomic>(item).box
                      : std::holds_alternative<OutOfFlow>(item) ? std::get<OutOfFlow>(item).box
                                                                : nullptr;
        if (!b) continue;
        b->parent = &box;
        link_parents(*b);
    }
    if (auto* grid = box.table_part<BlockBox::TableGrid>())
        for (auto& column : grid->columns) {
            column->parent = &box;
            link_parents(*column);
        }
}

// The reattach flags, cleared down every marked path, the flat tree's
// included.
void clear_flags(dom::Node& node) {
    node.needs_reattach = false;
    if (!node.child_needs_reattach) return;
    node.child_needs_reattach = false;
    for (dom::Node* child : node.children()) clear_flags(*child);
    if (dom::Element* e = node.as_element(); e && e->shadow_root()) clear_flags(*e->shadow_root());
}

}  // namespace

std::unique_ptr<BlockBox> build_box_tree(dom::Document& document, const css::StyleMap& styles,
                                         const css::PseudoStyles& pseudo, std::unique_ptr<BlockBox> old,
                                         GeneratedTexts& generated) {
    const dom::Element* root = document.document_element();
    std::unique_ptr<BlockBox> tree;
    const css::StyleMap& backdrops = pseudo.backdrop;
    if (root && styles.at(root)->display != Display::None) {
        // Counters first: an element whose generated text changed has
        // its boxes built again.
        GeneratedTexts now = generate_texts(*root, styles, pseudo);
        for (const auto& [e, text] : now)
            if (auto it = generated.find(e); it == generated.end() || !(it->second == text))
                const_cast<dom::Element*>(e)->set_needs_reattach();
        for (const auto& [e, text] : generated)
            if (!now.count(e) && e->is_connected()) const_cast<dom::Element*>(e)->set_needs_reattach();
        generated = std::move(now);
        Builder builder(styles, pseudo, generated, old);
        tree = builder.block_for(*root, {}, nullptr);
        // An element with display none, or inside one, isn't rendered,
        // nor is its ::backdrop.
        auto rendered = [&](const dom::Element& e) {
            for (const dom::Node* n = &e; n; n = n->flat_parent())
                if (const dom::Element* a = n->as_element(); a && styles.at(a)->display == Display::None) return false;
            return true;
        };
        std::vector<std::unique_ptr<BlockBox>> layer;
        for (dom::Element* e : document.top_layer()) {
            if (!rendered(*e) || !backdrops.count(e)) continue;
            auto backdrop = std::make_unique<BlockBox>();
            backdrop->element = e;
            backdrop->pseudo = BlockBox::Pseudo::Backdrop;
            backdrop->style = backdrops.at(e).get();
            layer.push_back(std::move(backdrop));
            layer.push_back(builder.block_for(*e, {}, nullptr));
        }
        // A kept root box still holds the last ones, or the gaps where
        // they were kept from; its layout results name them, so they go.
        size_t before = tree->children.size();
        std::erase_if(tree->children, [](const auto& c) { return !c || c->in_top_layer(); });
        if (tree->children.size() != before || !layer.empty()) tree->layout_cache.reset();
        for (auto& b : layer) tree->children.push_back(std::move(b));
    }
    if (tree) {
        tree->parent = nullptr;
        link_parents(*tree);
    }
    clear_flags(document);
    return tree;
}

paint::Rect page_rect(const BlockBox& box) {
    paint::Rect r{box.x + box.offset_x, box.y + box.offset_y, box.width, box.height};
    for (const BlockBox* p = box.parent; p; p = p->parent) {
        r.x += p->x + p->offset_x;
        r.y += p->y + p->offset_y;
    }
    return r;
}

}  // namespace layout
