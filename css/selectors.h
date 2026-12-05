#pragma once

#include <memory>
#include <optional>
#include <unordered_set>
#include <string>
#include <variant>
#include <vector>

#include "css/parser.h"
#include "dom/node.h"

namespace css {

struct ComplexSelector;
using SelectorList = std::vector<ComplexSelector>;

struct TypeSelector {
    std::u32string name;  // lowercased; "*" for the universal selector
};
struct IdSelector {
    std::u32string name;
};
struct ClassSelector {
    std::u32string name;
};
struct AttributeSelector {
    enum class Match { Exists, Equals, Includes, DashMatch, Prefix, Suffix, Substring };
    std::u32string name;  // lowercased
    Match match = Match::Exists;
    std::u32string value;
    bool ignore_case = false;  // the i flag
};
// An+B, for :nth-child() and its family.
struct Nth {
    int a = 0, b = 0;
};
struct PseudoClass {
    enum class Kind {
        Root, Empty, FirstChild, LastChild, OnlyChild, NthChild, NthLastChild,
        FirstOfType, LastOfType, OnlyOfType, NthOfType, NthLastOfType,
        Link, AnyLink, Checked, Disabled, Enabled, Not, Is, Where,
        Focus, FocusVisible, FocusWithin, PlaceholderShown, Required, Optional, ReadOnly, ReadWrite,
        Valid, Invalid, UserValid, UserInvalid, Modal,
        // :has(), and the element its relative selectors are anchored at,
        // which ends each of them.
        Has, HasAnchor,
        Hover, Active,
    };
    Kind kind;
    Nth nth;
    // The argument of :not(), :is(), :where() and :has().
    std::shared_ptr<SelectorList> list;
};

using SimpleSelector = std::variant<TypeSelector, IdSelector, ClassSelector, AttributeSelector, PseudoClass>;
using CompoundSelector = std::vector<SimpleSelector>;

// Compound selectors joined by combinators, kept rightmost first, as
// matching goes: compounds[0] is the subject, combinators[i] joins
// compounds[i] to the one left of it, compounds[i + 1].
struct ComplexSelector {
    enum class Combinator { Descendant, Child, NextSibling, SubsequentSibling };
    std::vector<CompoundSelector> compounds;
    std::vector<Combinator> combinators;
    // A pseudo-element at its end. "placeholder" and the like match that
    // part of a user-agent shadow tree whose host the rest matches;
    // "backdrop" matches only when styling that pseudo-element of an
    // element the rest matches.
    std::u32string pseudo_element;
};

// IDs, then classes, attributes and pseudo-classes, then types.
struct Specificity {
    int a = 0, b = 0, c = 0;
    auto operator<=>(const Specificity&) const = default;
};

// A rule's prelude as a selector list, or nullopt if any of it is
// invalid or unsupported, which drops the whole rule.
std::optional<SelectorList> parse_selector_list(const std::vector<ComponentValue>& prelude);

// Whether a selector matches an element. In a user-agent shadow tree,
// only the default style sheet's selectors match, besides those ending
// in a pseudo-element.
// Styling a pseudo-element of the element, `pseudo` names it, and only
// selectors ending in it match.
bool matches(const ComplexSelector& selector, const dom::Element& element, bool user_agent,
             std::u32string_view pseudo = {});

Specificity specificity(const ComplexSelector& selector);

// What matching found a style depends on beyond the element's own
// features, as Blink's restyle flags record it: the parents whose
// children were matched by position or a sibling combinator, and the
// elements matched against :empty. Kept while one is set.
struct MatchRecord {
    std::unordered_set<const dom::Node*> children_affected;
    std::unordered_set<const dom::Node*> affected_by_empty;
    // The elements :has() was tested on, as Blink's AffectedBySubjectHas
    // and AffectedByNonSubjectHas flags mark them.
    std::unordered_set<const dom::Node*> affected_by_has;
};
void set_match_record(MatchRecord* record);

}  // namespace css
