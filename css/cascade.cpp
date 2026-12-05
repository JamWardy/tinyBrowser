// CSS Cascade Level 5's sorting and value stages, and CSS Custom
// Properties 1's var(), as DESIGN.md describes them.

#include "css/cascade.h"

#include <algorithm>
#include <functional>
#include <set>

#include "css/hints.h"
#include "forms/elements.h"

namespace css {

namespace {

using T = Token::Type;
using V = std::vector<ComponentValue>;

bool has_var(const V& values) {
    for (const auto& v : values) {
        if (const Function* f = v.function()) {
            std::u32string name = f->name;
            for (char32_t& c : name)
                if (c >= 'A' && c <= 'Z') c += 0x20;
            if (name == U"var" || has_var(f->value)) return true;
        } else if (const SimpleBlock* b = v.block()) {
            if (has_var(b->value)) return true;
        }
    }
    return false;
}

// A value that's only a CSS-wide keyword.
std::optional<CascadeDeclaration::Kind> wide_keyword(const V& values) {
    const Token* only = nullptr;
    for (const auto& v : values) {
        if (v.is_whitespace()) continue;
        if (only || !v.token()) return std::nullopt;
        only = v.token();
    }
    if (!only) return std::nullopt;
    using K = CascadeDeclaration::Kind;
    if (only->is_ident(U"initial")) return K::Initial;
    if (only->is_ident(U"inherit")) return K::Inherit;
    if (only->is_ident(U"unset")) return K::Unset;
    if (only->is_ident(U"revert") || only->is_ident(U"revert-layer")) return K::Revert;
    return std::nullopt;
}

// Replaces each var() with its custom property's tokens or its
// fallback; nullopt if one has neither.
std::optional<V> substitute(const V& values, const std::map<std::u32string, V>& custom) {
    V out;
    for (const auto& v : values) {
        if (const Function* f = v.function()) {
            std::u32string name = f->name;
            for (char32_t& c : name)
                if (c >= 'A' && c <= 'Z') c += 0x20;
            if (name == U"var") {
                size_t i = 0;
                while (i < f->value.size() && f->value[i].is_whitespace()) i++;
                if (i == f->value.size() || !f->value[i].is(T::Ident)) return std::nullopt;
                const std::u32string& property = f->value[i].token()->value;
                if (!property.starts_with(U"--")) return std::nullopt;
                i++;
                while (i < f->value.size() && f->value[i].is_whitespace()) i++;
                std::optional<V> fallback;
                if (i < f->value.size()) {
                    if (!f->value[i].is(T::Comma)) return std::nullopt;
                    fallback = V(f->value.begin() + i + 1, f->value.end());
                }
                const V* replacement = nullptr;
                if (auto it = custom.find(property); it != custom.end()) replacement = &it->second;
                else if (fallback) replacement = &*fallback;
                else return std::nullopt;
                auto inner = substitute(*replacement, custom);
                if (!inner) return std::nullopt;
                out.insert(out.end(), inner->begin(), inner->end());
                continue;
            }
            auto inner = substitute(f->value, custom);
            if (!inner) return std::nullopt;
            out.push_back({Function{f->name, std::move(*inner)}});
        } else if (const SimpleBlock* b = v.block()) {
            auto inner = substitute(b->value, custom);
            if (!inner) return std::nullopt;
            out.push_back({SimpleBlock{b->open, std::move(*inner)}});
        } else {
            out.push_back(v);
        }
    }
    return out;
}

// The var()s a custom property's value refers to.
void var_names(const V& values, std::set<std::u32string>& names) {
    for (const auto& v : values) {
        if (const Function* f = v.function()) {
            for (const auto& arg : f->value) {
                if (arg.is(T::Ident) && arg.token()->value.starts_with(U"--")) {
                    names.insert(arg.token()->value);
                    break;
                }
                if (!arg.is_whitespace()) break;
            }
            var_names(f->value, names);
        } else if (const SimpleBlock* b = v.block()) {
            var_names(b->value, names);
        }
    }
}

using Substituted = std::unordered_map<const CascadeDeclaration*, std::optional<CascadeDeclaration>>;

// False if the property should take its inherited or initial value. A
// var() declaration is substituted and parsed once for the element, not
// once for each longhand of a shorthand, when there's a cache.
bool apply_declared(PropertyId id, const CascadeDeclaration& d, ComputedStyle& style, const ComputeContext& context,
                    Substituted* cache) {
    using K = CascadeDeclaration::Kind;
    switch (d.kind) {
    case K::Parsed:
        for (const auto& [longhand, value] : d.values) {
            if (longhand == id) {
                apply(id, value, style, context);
                return true;
            }
        }
        return false;
    case K::Initial:
        apply_initial(id, style, context);
        return true;
    case K::Inherit:
        apply_inherited(id, style, context.parent);
        return true;
    case K::Unset:
    case K::Revert:
    case K::Custom:
        return false;
    case K::Pending: {
        Substituted local;
        Substituted& map = cache ? *cache : local;
        auto [it, added] = map.try_emplace(&d);
        if (added) {
            if (auto raw = substitute(d.raw, style.custom.get())) {
                if (auto wide = wide_keyword(*raw)) {
                    it->second.emplace().kind = *wide;
                } else if (auto parsed = parse_property(d.name, *raw)) {
                    it->second.emplace().kind = K::Parsed;
                    it->second->values = std::move(*parsed);
                }
            }
        }
        return it->second && apply_declared(id, *it->second, style, context, cache);
    }
    }
    return false;
}

// Where a matched declaration sits in the cascade: higher sorts later
// and wins.
struct Rank {
    int origin_importance;  // normal UA, normal author, important author, important UA
    bool attached;          // from a style attribute
    Specificity specificity;
    int order;
    auto operator<=>(const Rank&) const = default;
};

struct Matched {
    Rank rank;
    Origin origin;
    const CascadeDeclaration* declaration;
};

int origin_importance(Origin origin, bool important) {
    if (origin == Origin::UserAgent) return important ? 3 : 0;
    return important ? 2 : 1;
}

// The display a box blockified has (CSS Display 3 section 2.7), as
// absolute and fixed positioning make it (CSS Positioned Layout 3
// section 2).
Display blockified(Display d) {
    switch (d) {
    case Display::InlineFlex: return Display::Flex;
    case Display::InlineGrid: return Display::Grid;
    case Display::InlineTable: return Display::Table;
    case Display::None:
    case Display::Block:
    case Display::ListItem:
    case Display::Flex:
    case Display::Grid:
    case Display::FlowRoot:
    case Display::Table: return d;
    default: return Display::Block;
    }
}

class Cascade {
public:
    Cascade(const std::vector<const StyleSheet*>& sheets, double root_font_size, const MediaValues& media)
        : sheets_(sheets), vw_(media.width), vh_(media.height), media_(media), root_font_size_(root_font_size) {}

    std::unique_ptr<ComputedStyle> compute(const dom::Element& element, const ComputedStyle& parent,
                                           std::u32string_view pseudo, std::vector<bool>* important) {
        auto style = std::make_unique<ComputedStyle>();
        std::vector<Matched> matched = match(element, pseudo);
        // A pseudo-element no rule styles has no style, and no box.
        if (!pseudo.empty() && matched.empty()) return nullptr;
        // Lowest first, so a later entry for a property replaces an
        // earlier one.
        std::stable_sort(matched.begin(), matched.end(),
                         [](const Matched& a, const Matched& b) { return a.rank < b.rank; });

        std::vector<const Matched*> winner(property_count(), nullptr);
        std::vector<const Matched*> ua_winner(property_count(), nullptr);  // for revert
        std::map<std::u32string, const Matched*> custom_winner;
        for (const Matched& m : matched) {
            if (m.declaration->kind == CascadeDeclaration::Kind::Custom) {
                custom_winner[m.declaration->name] = &m;
                continue;
            }
            for (PropertyId id : m.declaration->longhands) {
                winner[id] = &m;
                if (m.origin == Origin::UserAgent) ua_winner[id] = &m;
            }
        }

        bool is_root = !element.parent() || element.parent()->type() == dom::Node::Type::Document;
        bool used_viewport = false;
        ComputeContext context{parent, is_root ? 16.0 : root_font_size_, vw_, vh_, &used_viewport};
        compute_custom(*style, parent, custom_winner);

        substituted_.clear();
        for (PropertyId id = 0; id < property_count(); id++) {
            const Matched* m = winner[id];
            if (m && m->declaration->kind == CascadeDeclaration::Kind::Revert)
                m = m->origin == Origin::Author ? ua_winner[id] : nullptr;
            if (important) important->push_back(m && m->declaration->important);
            if (!m || !apply_declaration(id, *m->declaration, *style, context)) {
                // No value from the cascade, or one invalid at
                // computed-value time: inherited or initial.
                if (is_inherited(id))
                    apply_inherited(id, *style, parent);
                else
                    apply_initial(id, *style, context);
            }
        }
        for (int side = 0; side < 4; side++)
            if (style->border_style[side] == BorderStyle::None || style->border_style[side] == BorderStyle::Hidden)
                style->border_width[side] = 0;
        if (style->outline_style == OutlineStyle::None) style->outline_width = 0;
        style->has_viewport_units = used_viewport;
        // A checkbox or radio drawn natively takes no padding or border,
        // as Blink's LayoutTheme::AdjustCheckboxStyle and AdjustRadioStyle
        // reset them, radii included.
        if (auto* input = dynamic_cast<const forms::InputElement*>(&element);
            input && pseudo.empty() && style->appearance == Appearance::Auto &&
            (input->type() == forms::InputType::Checkbox || input->type() == forms::InputType::Radio)) {
            for (int side = 0; side < 4; side++) {
                style->padding[side] = Px{0};
                style->border_width[side] = 0;
                style->border_style[side] = BorderStyle::None;
                style->border_color[side] = style->color;
                style->border_radius[side] = Px{0};
            }
        }
        style->original_display = style->display;
        // In the top layer, it's positioned whatever it says (CSS
        // Positioned Layout 4 section 3.1).
        if (pseudo.empty() && element.document().in_top_layer(element) && style->position != Position::Absolute &&
            style->position != Position::Fixed)
            style->position = Position::Absolute;
        if (style->position == Position::Absolute || style->position == Position::Fixed)
            style->display = blockified(style->display);
        hints_.clear();
        return style;
    }

private:

    bool apply_declaration(PropertyId id, const CascadeDeclaration& d, ComputedStyle& style,
                           const ComputeContext& context) {
        return apply_declared(id, d, style, context, &substituted_);
    }

    // Custom properties inherit, then this element's own replace them,
    // with their var()s resolved and cycles made invalid.
    void compute_custom(ComputedStyle& style, const ComputedStyle& parent,
                        const std::map<std::u32string, const Matched*>& winners) {
        style.custom = parent.custom;
        if (winners.empty()) return;
        CustomMap custom = parent.custom.get();
        std::map<std::u32string, V> own;
        for (const auto& [name, m] : winners) {
            if (auto wide = wide_keyword(m->declaration->raw)) {
                if (*wide == CascadeDeclaration::Kind::Initial) custom.erase(name);
                continue;  // inherit, unset and revert keep the inherited value
            }
            own[name] = m->declaration->raw;
        }
        // Only resolved values go into the map, so a reference to one of
        // this element's own properties waits for it to resolve, and a
        // reference into a cycle finds nothing.
        for (const auto& entry : own) custom.erase(entry.first);
        std::vector<std::u32string> resolving;  // the chain being resolved, in order
        std::set<std::u32string> done, in_cycle;
        std::function<void(const std::u32string&)> resolve = [&](const std::u32string& name) {
            if (done.count(name) || !own.count(name)) return;
            if (auto at = std::find(resolving.begin(), resolving.end(), name); at != resolving.end()) {
                in_cycle.insert(at, resolving.end());  // from where the chain loops back
                return;
            }
            resolving.push_back(name);
            std::set<std::u32string> uses;
            var_names(own[name], uses);
            for (const auto& u : uses) resolve(u);
            resolving.pop_back();
            done.insert(name);
            // Every property in a cycle is invalid at computed-value time.
            if (in_cycle.count(name)) return;
            if (auto resolved = substitute(own[name], custom)) custom[name] = std::move(*resolved);
        };
        for (const auto& entry : own) resolve(entry.first);
        style.custom.map = std::make_shared<const CustomMap>(std::move(custom));
    }

    std::vector<Matched> match(const dom::Element& element, std::u32string_view pseudo) {
        std::vector<Matched> matched;
        int order = 0;
        auto add_rules = [&](const StyleSheet& sheet) {
            for (const StyleRule& rule : sheet.rules) {
                bool applies = std::all_of(rule.media.begin(), rule.media.end(),
                                           [&](const auto& m) { return matches(*m, media_); });
                if (!applies) {
                    order++;
                    continue;
                }
                std::optional<Specificity> best;
                for (const ComplexSelector& selector : rule.selectors)
                    if (matches(selector, element, sheet.origin == Origin::UserAgent, pseudo))
                        best = std::max(best.value_or(Specificity{}), specificity(selector));
                if (best) {
                    for (const auto& d : rule.declarations)
                        matched.push_back({{origin_importance(sheet.origin, d.important), false, *best, order}, sheet.origin, &d});
                }
                order++;
            }
        };
        add_rules(user_agent_style_sheet());
        if (!pseudo.empty()) {
            for (const StyleSheet* sheet : sheets_) add_rules(*sheet);
            return matched;
        }

        // Presentational hints: author level, zero specificity, before
        // the page's own rules.
        hints_.push_back(prepare(presentational_hints(element)));
        for (const auto& d : hints_.back())
            matched.push_back({{origin_importance(Origin::Author, false), false, {}, order}, Origin::Author, &d});
        order++;

        for (const StyleSheet* sheet : sheets_) add_rules(*sheet);

        if (auto style = element.attribute(U"style")) {
            hints_.push_back(prepare(parse_declarations(*style)));
            for (const auto& d : hints_.back())
                matched.push_back({{origin_importance(Origin::Author, d.important), true, {}, order}, Origin::Author, &d});
        }
        return matched;
    }

    const std::vector<const StyleSheet*>& sheets_;
    double vw_, vh_;
    MediaValues media_;
    double root_font_size_;
    // Declarations made for the element (its hints and style attribute),
    // kept until its style is done.
    std::vector<std::vector<CascadeDeclaration>> hints_;
    // This element's var() declarations, substituted: invalid if empty.
    Substituted substituted_;
};

}  // namespace

std::vector<CascadeDeclaration> prepare(const std::vector<Declaration>& declarations) {
    using K = CascadeDeclaration::Kind;
    std::vector<CascadeDeclaration> out;
    for (const Declaration& d : declarations) {
        CascadeDeclaration c;
        c.name = d.name;
        c.important = d.important;
        if (d.name.starts_with(U"--")) {
            c.kind = K::Custom;
            c.raw = d.value;
            out.push_back(std::move(c));
            continue;
        }
        c.longhands = longhands_of(d.name);
        if (c.longhands.empty()) continue;  // a property tinybrowser doesn't know
        if (auto wide = wide_keyword(d.value)) {
            c.kind = *wide;
        } else if (has_var(d.value)) {
            c.kind = K::Pending;
            c.raw = d.value;
        } else if (auto parsed = parse_property(d.name, d.value)) {
            c.kind = K::Parsed;
            c.values = std::move(*parsed);
        } else {
            continue;  // invalid, so dropped
        }
        out.push_back(std::move(c));
    }
    return out;
}

namespace {

// Its name, a <custom-ident> or string; and each keyframe block whose
// selectors are all from, to or percentages from 0% to 100%.
std::optional<KeyframesRule> parse_keyframes(const Rule& rule) {
    KeyframesRule out;
    const ComponentValue* name = nullptr;
    for (const auto& v : rule.prelude) {
        if (v.is_whitespace()) continue;
        if (name) return std::nullopt;
        name = &v;
    }
    if (!name || !rule.has_block) return std::nullopt;
    if (name->is(T::String)) {
        out.name = name->token()->value;
    } else if (name->is(T::Ident)) {
        const Token& t = *name->token();
        if (t.is_ident(U"none") || t.is_ident(U"initial") || t.is_ident(U"inherit") || t.is_ident(U"unset") ||
            t.is_ident(U"default") || t.is_ident(U"revert") || t.is_ident(U"revert-layer"))
            return std::nullopt;
        out.name = t.value;
    } else {
        return std::nullopt;
    }
    for (const Rule& block : rule.rules) {
        if (!block.at_keyword.empty()) continue;
        std::vector<double> offsets;
        bool valid = true, expect = true;
        for (const auto& v : block.prelude) {
            if (v.is_whitespace()) continue;
            if (v.is(T::Comma) && !expect) {
                expect = true;
                continue;
            }
            const Token* t = v.token();
            if (!expect || !t) valid = false;
            else if (t->is_ident(U"from")) offsets.push_back(0);
            else if (t->is_ident(U"to")) offsets.push_back(1);
            else if (t->is(T::Percentage) && t->number >= 0 && t->number <= 100) offsets.push_back(t->number / 100);
            else valid = false;
            expect = false;
        }
        if (!valid || expect || offsets.empty()) continue;
        Keyframe frame{0, std::nullopt, {}};
        for (CascadeDeclaration& d : prepare(block.declarations)) {
            if (d.important) continue;
            std::u32string name = d.name;
            for (char32_t& c : name)
                if (c >= 'A' && c <= 'Z') c += 0x20;
            if (name.starts_with(U"animation")) {
                if (name == U"animation-timing-function" && d.kind == CascadeDeclaration::Kind::Parsed)
                    frame.easing = parse_easing(std::get<Raw>(d.values[0].second).values);
                continue;
            }
            frame.declarations.push_back(std::move(d));
        }
        for (double offset : offsets) {
            frame.offset = offset;
            out.keyframes.push_back(frame);
        }
    }
    std::stable_sort(out.keyframes.begin(), out.keyframes.end(),
                     [](const Keyframe& a, const Keyframe& b) { return a.offset < b.offset; });
    return out;
}

}  // namespace

bool apply_declaration(PropertyId id, const CascadeDeclaration& d, ComputedStyle& style, const ComputeContext& context) {
    return apply_declared(id, d, style, context, nullptr);
}

StyleSheet make_style_sheet(std::u32string_view text, Origin origin) {
    StyleSheet sheet{origin, {}, {}, {}, {}};
    // Style rules, those in @media rules (nested ones too) with their
    // conditions.
    std::function<void(const std::vector<Rule>&, const std::vector<std::shared_ptr<const MediaQueryList>>&)> add =
        [&](const std::vector<Rule>& rules, const std::vector<std::shared_ptr<const MediaQueryList>>& media) {
            for (const Rule& rule : rules) {
                if (rule.at_keyword == U"font-face") {
                    if (media.empty())
                        if (auto face = parse_font_face(rule.declarations)) sheet.font_faces.push_back(std::move(*face));
                    continue;
                }
                if (rule.at_keyword == U"media") {
                    if (!rule.has_block) continue;
                    auto inner = media;
                    inner.push_back(parse_media_query_list(rule.prelude));
                    add(rule.rules, inner);
                    continue;
                }
                if (rule.at_keyword == U"keyframes" || rule.at_keyword == U"-webkit-keyframes") {
                    if (auto k = parse_keyframes(rule)) {
                        k->media = media;
                        sheet.keyframes.push_back(std::move(*k));
                    }
                    continue;
                }
                if (!rule.at_keyword.empty()) continue;
                auto selectors = parse_selector_list(rule.prelude);
                if (!selectors) continue;
                sheet.rules.push_back({std::move(*selectors), prepare(rule.declarations), media});
            }
        };
    add(parse_stylesheet(text), {});
    return sheet;
}

const StyleSheet& user_agent_style_sheet() {
    static const StyleSheet sheet = make_style_sheet(
#include "css/html_css.inc"
        , Origin::UserAgent);
    return sheet;
}

std::unique_ptr<ComputedStyle> compute_style(const dom::Element& element, const ComputedStyle& parent,
                                             const std::vector<const StyleSheet*>& author_sheets,
                                             double root_font_size, const MediaValues& media,
                                             std::u32string_view pseudo, std::vector<bool>* important) {
    return Cascade(author_sheets, root_font_size, media).compute(element, parent, pseudo, important);
}

}  // namespace css
