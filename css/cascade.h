#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "css/media.h"
#include "css/parser.h"
#include "css/properties.h"
#include "css/selectors.h"
#include "css/style.h"
#include "dom/node.h"

namespace css {

enum class Origin { UserAgent, Author };

// A declaration ready for the cascade: checked against its property's
// grammar when it was read, unless it holds var() or sets a custom
// property, which can only be checked once the variables are known.
struct CascadeDeclaration {
    enum class Kind { Parsed, Initial, Inherit, Unset, Revert, Pending, Custom };
    Kind kind;
    std::u32string name;                // the property or shorthand as written
    std::vector<PropertyId> longhands;  // what it sets; empty for a custom property
    std::vector<std::pair<PropertyId, Specified>> values;  // for Parsed
    std::vector<ComponentValue> raw;    // for Pending and Custom
    bool important = false;
};

// Checks each declaration, keeping the valid ones, as the CSS Syntax
// spec's "valid in the current context" does.
std::vector<CascadeDeclaration> prepare(const std::vector<Declaration>& declarations);

struct StyleRule {
    SelectorList selectors;
    std::vector<CascadeDeclaration> declarations;
    // The @media rules it's in, all of which must match.
    std::vector<std::shared_ptr<const MediaQueryList>> media;
};

// An @keyframes rule (CSS Animations 1 section 3): its keyframes by
// offset, those at the same offset in the order written, each with its
// declarations (!important ones and animation-* dropped) and the easing
// to the next, if it gives one.
struct Keyframe {
    double offset;
    std::optional<EasingFunction> easing;
    std::vector<CascadeDeclaration> declarations;
};
struct KeyframesRule {
    std::u32string name;
    std::vector<Keyframe> keyframes;
    std::vector<std::shared_ptr<const MediaQueryList>> media;
};

struct StyleSheet {
    Origin origin;
    std::vector<StyleRule> rules;
    std::vector<KeyframesRule> keyframes;
    std::vector<FontFaceRule> font_faces;
    // What its url()s are relative to: the sheet's own URL, or its
    // document's for a style element. Set by whoever loads it.
    std::string base_url;
};

StyleSheet make_style_sheet(std::u32string_view text, Origin origin);

// The default style sheet, css/html.css, parsed once.
const StyleSheet& user_agent_style_sheet();

using StyleMap = std::unordered_map<const dom::Element*, std::unique_ptr<ComputedStyle>>;

// An element's computed style, from the default style sheet, its
// presentational hints, the page's style sheets in order, and its style
// attribute. The root's own font size is used for rem, and its own
// parent is an initial style. With `pseudo`, the style of that
// pseudo-element of it, from the style sheets' rules for it alone, or
// null if none applies.
// With `important`, which properties an !important declaration set.
std::unique_ptr<ComputedStyle> compute_style(const dom::Element& element, const ComputedStyle& parent,
                                             const std::vector<const StyleSheet*>& author_sheets,
                                             double root_font_size, const MediaValues& media,
                                             std::u32string_view pseudo = {}, std::vector<bool>* important = nullptr);

// Sets one longhand from a declaration, its var()s substituted from the
// style's custom properties; false if it gives no value (unset, revert,
// or invalid at computed-value time).
bool apply_declaration(PropertyId id, const CascadeDeclaration& d, ComputedStyle& style, const ComputeContext& context);

}  // namespace css
