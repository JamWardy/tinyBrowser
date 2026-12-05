// Selectors Level 4: the part DESIGN.md lists, parsed from a rule's
// prelude and matched right to left.

#include "css/selectors.h"

#include "dialog/dialog_element.h"
#include "forms/elements.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace css {

namespace {

using T = Token::Type;
using V = std::vector<ComponentValue>;

char32_t lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; }
std::u32string lowered(std::u32string s) {
    for (char32_t& c : s) c = lower(c);
    return s;
}
bool iequals(std::u32string_view a, std::u32string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
bool is_space(char32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

// Splits values at top-level commas.
std::vector<V> split_commas(const V& values) {
    std::vector<V> parts(1);
    for (const auto& v : values) {
        if (v.is(T::Comma))
            parts.emplace_back();
        else
            parts.back().push_back(v);
    }
    return parts;
}

// An+B, from the tokens' text with whitespace removed: "odd", "even",
// "3", "-n+2", "2n", "2n+1".
std::optional<Nth> parse_nth(const V& values) {
    std::string text;
    for (const auto& v : values) {
        const Token* t = v.token();
        if (!t) return std::nullopt;
        auto number = [&] {
            char buffer[32];
            std::snprintf(buffer, sizeof buffer, "%s%d", t->number >= 0 ? "+" : "", static_cast<int>(t->number));
            return std::string(buffer);
        };
        switch (t->type) {
        case T::Whitespace: break;
        case T::Ident:
        case T::Delim:
            for (char32_t c : t->value) text += static_cast<char>(lower(c));
            break;
        case T::Number:
            if (!t->integer) return std::nullopt;
            text += number();
            break;
        case T::Dimension:
            if (!t->integer) return std::nullopt;
            text += number();
            for (char32_t c : t->value) text += static_cast<char>(lower(c));
            break;
        default:
            return std::nullopt;
        }
    }
    if (text == "odd") return Nth{2, 1};
    if (text == "even") return Nth{2, 0};
    size_t n = text.find('n');
    auto parse_int = [](const std::string& s, int& out) {
        if (s.empty()) return false;
        char* end;
        long v = std::strtol(s.c_str(), &end, 10);
        if (*end) return false;
        out = static_cast<int>(v);
        return true;
    };
    Nth nth;
    if (n == std::string::npos) return parse_int(text, nth.b) ? std::optional<Nth>(nth) : std::nullopt;
    std::string a = text.substr(0, n), b = text.substr(n + 1);
    if (a.empty() || a == "+")
        nth.a = 1;
    else if (a == "-")
        nth.a = -1;
    else if (!parse_int(a, nth.a))
        return std::nullopt;
    if (!b.empty() && !parse_int(b, nth.b)) return std::nullopt;
    if (!b.empty() && b[0] != '+' && b[0] != '-') return std::nullopt;
    return nth;
}

class SelectorParser {
public:
    // A complex selector from one comma-separated part.
    static std::optional<ComplexSelector> complex(const V& values, bool allow_pseudo_element = true) {
        SelectorParser p(values);
        std::vector<CompoundSelector> left_to_right;
        std::vector<ComplexSelector::Combinator> combinators;
        p.skip_whitespace();
        for (;;) {
            auto compound = p.compound();
            if (!compound) return std::nullopt;
            left_to_right.push_back(std::move(*compound));
            bool whitespace = p.skip_whitespace();
            if (p.done()) break;
            if (!p.pseudo_element_.empty()) return std::nullopt;  // a pseudo-element comes last
            auto combinator = ComplexSelector::Combinator::Descendant;
            if (const Token* t = p.peek_token(); t && t->type == T::Delim) {
                if (t->is_delim('>'))
                    combinator = ComplexSelector::Combinator::Child;
                else if (t->is_delim('+'))
                    combinator = ComplexSelector::Combinator::NextSibling;
                else if (t->is_delim('~'))
                    combinator = ComplexSelector::Combinator::SubsequentSibling;
                else if (!whitespace)
                    return std::nullopt;
                if (combinator != ComplexSelector::Combinator::Descendant) {
                    p.i_++;
                    p.skip_whitespace();
                }
            } else if (!whitespace) {
                return std::nullopt;
            }
            combinators.push_back(combinator);
        }
        if (!p.pseudo_element_.empty() && !allow_pseudo_element) return std::nullopt;
        ComplexSelector selector;
        selector.pseudo_element = p.pseudo_element_;
        selector.compounds.assign(left_to_right.rbegin(), left_to_right.rend());
        selector.combinators.assign(combinators.rbegin(), combinators.rend());
        return selector;
    }

    // A relative selector: its leading combinator, a descendant one if
    // none is written, joins it to the :has() element, the anchor, kept
    // as its leftmost compound.
    static std::optional<ComplexSelector> relative(const V& values) {
        size_t i = 0;
        while (i < values.size() && values[i].is_whitespace()) i++;
        auto leading = ComplexSelector::Combinator::Descendant;
        if (i < values.size() && values[i].token() && values[i].token()->is(T::Delim)) {
            const Token* t = values[i].token();
            if (t->is_delim('>')) leading = ComplexSelector::Combinator::Child, i++;
            else if (t->is_delim('+')) leading = ComplexSelector::Combinator::NextSibling, i++;
            else if (t->is_delim('~')) leading = ComplexSelector::Combinator::SubsequentSibling, i++;
        }
        auto selector = complex(V(values.begin() + i, values.end()), false);
        if (!selector) return std::nullopt;
        selector->compounds.push_back({PseudoClass{PseudoClass::Kind::HasAnchor, {}, nullptr}});
        selector->combinators.push_back(leading);
        return selector;
    }

    static std::optional<SelectorList> list(const V& values, bool forgiving, bool nested = false) {
        SelectorList result;
        for (const V& part : split_commas(values)) {
            auto selector = complex(part, !nested);
            if (selector)
                result.push_back(std::move(*selector));
            else if (!forgiving)
                return std::nullopt;
        }
        return result;
    }

private:
    explicit SelectorParser(const V& values) : v_(values) {}

    std::u32string pseudo_element_;
    static inline bool in_has_ = false;

    bool done() const { return i_ >= v_.size(); }
    const Token* peek_token() const { return done() ? nullptr : v_[i_].token(); }
    bool skip_whitespace() {
        bool any = false;
        while (!done() && v_[i_].is_whitespace()) {
            i_++;
            any = true;
        }
        return any;
    }

    std::optional<CompoundSelector> compound() {
        CompoundSelector compound;
        if (const Token* t = peek_token()) {
            if (t->is(T::Ident)) {
                compound.push_back(TypeSelector{lowered(t->value)});
                i_++;
            } else if (t->is_delim('*')) {
                compound.push_back(TypeSelector{U"*"});
                i_++;
            }
        }
        if (const Token* t = peek_token(); t && t->is_delim('|')) return std::nullopt;  // namespaces
        while (!done()) {
            const ComponentValue& v = v_[i_];
            if (const Token* t = v.token()) {
                if (t->is(T::Hash)) {
                    if (!t->id) return std::nullopt;
                    compound.push_back(IdSelector{t->value});
                    i_++;
                } else if (t->is_delim('.')) {
                    i_++;
                    const Token* name = peek_token();
                    if (!name || !name->is(T::Ident)) return std::nullopt;
                    compound.push_back(ClassSelector{name->value});
                    i_++;
                } else if (t->is(T::Colon) && i_ + 1 < v_.size() && v_[i_ + 1].is(T::Colon)) {
                    i_ += 2;
                    auto name = pseudo_element();
                    if (!name) return std::nullopt;
                    pseudo_element_ = *name;
                    break;
                } else if (t->is(T::Colon) && i_ + 1 < v_.size() && v_[i_ + 1].token() &&
                           (v_[i_ + 1].token()->is_ident(U"before") || v_[i_ + 1].token()->is_ident(U"after"))) {
                    // CSS 2's one-colon form of these pseudo-elements.
                    i_++;
                    pseudo_element_ = *pseudo_element();
                    break;
                } else if (t->is(T::Colon)) {
                    i_++;
                    auto pseudo = pseudo_class();
                    if (!pseudo) return std::nullopt;
                    compound.push_back(std::move(*pseudo));
                } else {
                    break;
                }
            } else if (const SimpleBlock* block = v.block(); block && block->open == T::LeftSquare) {
                auto attribute = attribute_selector(block->value);
                if (!attribute) return std::nullopt;
                compound.push_back(std::move(*attribute));
                i_++;
            } else {
                return std::nullopt;
            }
        }
        if (compound.empty() && pseudo_element_.empty()) return std::nullopt;
        return compound;
    }

    // The pseudo-elements of controls' shadow trees; any other, ::before
    // among them, is unsupported.
    std::optional<std::u32string> pseudo_element() {
        const Token* t = peek_token();
        if (!t || !t->is(T::Ident)) return std::nullopt;
        i_++;
        std::u32string name = lowered(t->value);
        if (name == U"placeholder" || name == U"-webkit-input-placeholder") return U"placeholder";
        if (name == U"-internal-inner-editor" || name == U"-internal-menu-list-inner") return name;
        if (name == U"backdrop" || name == U"before" || name == U"after") return name;
        return std::nullopt;
    }

    std::optional<PseudoClass> pseudo_class() {
        if (done()) return std::nullopt;
        using K = PseudoClass::Kind;
        const ComponentValue& v = v_[i_++];
        if (const Token* t = v.token()) {
            if (!t->is(T::Ident)) return std::nullopt;  // :: pseudo-elements among them
            static const std::pair<std::u32string_view, K> names[] = {
                {U"root", K::Root}, {U"empty", K::Empty}, {U"first-child", K::FirstChild},
                {U"last-child", K::LastChild}, {U"only-child", K::OnlyChild},
                {U"first-of-type", K::FirstOfType}, {U"last-of-type", K::LastOfType},
                {U"only-of-type", K::OnlyOfType}, {U"link", K::Link}, {U"any-link", K::AnyLink},
                {U"checked", K::Checked}, {U"disabled", K::Disabled}, {U"enabled", K::Enabled},
                {U"focus", K::Focus}, {U"focus-visible", K::FocusVisible}, {U"focus-within", K::FocusWithin},
                {U"placeholder-shown", K::PlaceholderShown}, {U"required", K::Required},
                {U"optional", K::Optional}, {U"read-only", K::ReadOnly}, {U"read-write", K::ReadWrite},
                {U"valid", K::Valid}, {U"invalid", K::Invalid}, {U"user-valid", K::UserValid},
                {U"user-invalid", K::UserInvalid}, {U"modal", K::Modal}, {U"hover", K::Hover},
                {U"active", K::Active},
            };
            for (auto [name, kind] : names)
                if (iequals(t->value, name)) return PseudoClass{kind, {}, nullptr};
            return std::nullopt;
        }
        const Function* f = v.function();
        if (!f) return std::nullopt;
        if (iequals(f->name, U"has")) {
            // Relative selectors, unforgiving, with no :has() or
            // pseudo-element in them (Selectors 4 section 4.5).
            if (in_has_) return std::nullopt;
            in_has_ = true;
            SelectorList list;
            bool ok = true;
            for (const V& part : split_commas(f->value)) {
                auto r = relative(part);
                if (!r) {
                    ok = false;
                    break;
                }
                list.push_back(std::move(*r));
            }
            in_has_ = false;
            if (!ok || list.empty()) return std::nullopt;
            return PseudoClass{K::Has, {}, std::make_shared<SelectorList>(std::move(list))};
        }
        if (iequals(f->name, U"not") || iequals(f->name, U"is") || iequals(f->name, U"where")) {
            bool is_not = iequals(f->name, U"not");
            auto list = SelectorParser::list(f->value, !is_not, true);
            if (!list) return std::nullopt;
            K kind = is_not ? K::Not : iequals(f->name, U"is") ? K::Is : K::Where;
            return PseudoClass{kind, {}, std::make_shared<SelectorList>(std::move(*list))};
        }
        static const std::pair<std::u32string_view, K> nth_names[] = {
            {U"nth-child", K::NthChild}, {U"nth-last-child", K::NthLastChild},
            {U"nth-of-type", K::NthOfType}, {U"nth-last-of-type", K::NthLastOfType},
        };
        for (auto [name, kind] : nth_names) {
            if (iequals(f->name, name)) {
                auto nth = parse_nth(f->value);
                if (!nth) return std::nullopt;
                return PseudoClass{kind, *nth, nullptr};
            }
        }
        return std::nullopt;
    }

    static std::optional<AttributeSelector> attribute_selector(const V& values) {
        SelectorParser p(values);
        p.skip_whitespace();
        const Token* name = p.peek_token();
        if (!name || !name->is(T::Ident)) return std::nullopt;
        AttributeSelector selector;
        selector.name = lowered(name->value);
        p.i_++;
        p.skip_whitespace();
        if (p.done()) return selector;

        using M = AttributeSelector::Match;
        const Token* op = p.peek_token();
        if (!op || op->type != T::Delim) return std::nullopt;
        char32_t c = op->value[0];
        p.i_++;
        if (c == '=') {
            selector.match = M::Equals;
        } else {
            const Token* eq = p.peek_token();
            if (!eq || !eq->is_delim('=')) return std::nullopt;
            p.i_++;
            switch (c) {
            case '~': selector.match = M::Includes; break;
            case '|': selector.match = M::DashMatch; break;
            case '^': selector.match = M::Prefix; break;
            case '$': selector.match = M::Suffix; break;
            case '*': selector.match = M::Substring; break;
            default: return std::nullopt;
            }
        }
        p.skip_whitespace();
        const Token* value = p.peek_token();
        if (!value || !(value->is(T::Ident) || value->is(T::String))) return std::nullopt;
        selector.value = value->value;
        p.i_++;
        p.skip_whitespace();
        if (const Token* flag = p.peek_token()) {
            if (flag->is_ident(U"i"))
                selector.ignore_case = true;
            else if (!flag->is_ident(U"s"))
                return std::nullopt;
            p.i_++;
            p.skip_whitespace();
        }
        if (!p.done()) return std::nullopt;
        return selector;
    }

    const V& v_;
    size_t i_ = 0;
};

const dom::Element* parent_element(const dom::Element& e) {
    return e.parent() ? e.parent()->as_element() : nullptr;
}

// The element siblings before and after an element, of any type or of
// its type.
struct Position {
    int before = 0, after = 0;
};
MatchRecord* record = nullptr;

Position position(const dom::Element& e, bool same_type) {
    if (record && e.parent()) record->children_affected.insert(e.parent());
    Position p;
    if (!e.parent()) return p;
    bool seen = false;
    for (const dom::Node* sibling : e.parent()->children()) {
        const dom::Element* s = sibling->as_element();
        if (!s) continue;
        if (s == &e) {
            seen = true;
            continue;
        }
        if (same_type && (s->local_name() != e.local_name() || s->ns() != e.ns())) continue;
        (seen ? p.after : p.before)++;
    }
    return p;
}

bool nth_matches(Nth nth, int index) {
    if (nth.a == 0) return index == nth.b;
    int n = index - nth.b;
    return n % nth.a == 0 && n / nth.a >= 0;
}

bool quirks(const dom::Element& e) { return e.document().mode() == dom::Document::Mode::Quirks; }

bool matches_attribute(const AttributeSelector& s, const dom::Element& e) {
    auto value = e.attribute(s.name);
    if (!value) return false;
    using M = AttributeSelector::Match;
    std::u32string have = s.ignore_case ? lowered(*value) : *value;
    std::u32string want = s.ignore_case ? lowered(s.value) : s.value;
    switch (s.match) {
    case M::Exists: return true;
    case M::Equals: return have == want;
    case M::Includes: {
        if (want.empty()) return false;
        size_t start = 0;
        while (start <= have.size()) {
            size_t end = start;
            while (end < have.size() && !is_space(have[end])) end++;
            if (have.substr(start, end - start) == want) return true;
            start = end + 1;
        }
        return false;
    }
    case M::DashMatch: return have == want || have.starts_with(want + U"-");
    case M::Prefix: return !want.empty() && have.starts_with(want);
    case M::Suffix: return !want.empty() && have.ends_with(want);
    case M::Substring: return !want.empty() && have.find(want) != std::u32string::npos;
    }
    return false;
}

bool matches_any(const SelectorList& list, const dom::Element& e) {
    return std::any_of(list.begin(), list.end(), [&](const ComplexSelector& s) { return matches(s, e, true); });
}

bool matches_from(const ComplexSelector& s, size_t i, const dom::Element& e);

// :hover and :active (HTML 4.16.3): the element the pointer designates
// or activates, its flat tree ancestors, and the labeled control of a
// label among them.
bool designated_or_activated(const dom::Element& e, const dom::Element* pointed) {
    for (const dom::Node* n = pointed; n; n = n->flat_parent()) {
        if (n == &e) return true;
        const dom::Element* a = n->as_element();
        if (a && a->is_html(U"label") && forms::labeled_control(*a) == &e) return true;
    }
    return false;
}

// The :has() element its relative selectors are being matched against.
const dom::Element* g_anchor = nullptr;

void each_descendant(const dom::Element& e, const std::function<bool(const dom::Element&)>& f, bool& found) {
    for (const dom::Node* child : e.children()) {
        if (found) return;
        if (const dom::Element* c = child->as_element()) {
            if (f(*c)) found = true;
            else each_descendant(*c, f, found);
        }
    }
}

// Whether any relative selector matches an element its leading
// combinator reaches: a descendant, or a later sibling or a descendant
// of one.
bool matches_has(const SelectorList& list, const dom::Element& e) {
    if (record) record->affected_by_has.insert(&e);
    const dom::Element* saved = g_anchor;
    g_anchor = &e;
    bool found = false;
    for (const ComplexSelector& s : list) {
        auto test = [&](const dom::Element& x) { return matches_from(s, 0, x); };
        auto leading = s.combinators.back();
        if (leading == ComplexSelector::Combinator::Descendant || leading == ComplexSelector::Combinator::Child) {
            each_descendant(e, test, found);
        } else if (e.parent()) {
            bool after = false;
            for (const dom::Node* n : e.parent()->children()) {
                if (found) break;
                if (n == &e) {
                    after = true;
                    continue;
                }
                const dom::Element* sibling = n->as_element();
                if (!after || !sibling) continue;
                if (test(*sibling)) found = true;
                else each_descendant(*sibling, test, found);
            }
        }
        if (found) break;
    }
    g_anchor = saved;
    return found;
}

bool matches_simple(const SimpleSelector& simple, const dom::Element& e) {
    if (auto* type = std::get_if<TypeSelector>(&simple))
        return type->name == U"*" || lowered(e.local_name()) == type->name;
    if (auto* id = std::get_if<IdSelector>(&simple)) {
        auto value = e.attribute(U"id");
        return value && (quirks(e) ? iequals(*value, id->name) : *value == id->name);
    }
    if (auto* cls = std::get_if<ClassSelector>(&simple)) {
        auto value = e.attribute(U"class");
        if (!value) return false;
        size_t start = 0;
        while (start < value->size()) {
            size_t end = start;
            while (end < value->size() && !is_space((*value)[end])) end++;
            std::u32string_view name(value->data() + start, end - start);
            if (quirks(e) ? iequals(name, cls->name) : name == cls->name) return true;
            start = end + 1;
        }
        return false;
    }
    if (auto* attribute = std::get_if<AttributeSelector>(&simple)) return matches_attribute(*attribute, e);

    const auto& p = std::get<PseudoClass>(simple);
    using K = PseudoClass::Kind;
    switch (p.kind) {
    case K::Root: return e.parent() && e.parent()->type() == dom::Node::Type::Document;
    case K::Empty:
        if (record) record->affected_by_empty.insert(&e);
        for (const dom::Node* child : e.children()) {
            if (child->as_element()) return false;
            if (child->type() == dom::Node::Type::Text && !static_cast<const dom::Text*>(child)->data.empty())
                return false;
        }
        return true;
    case K::FirstChild: return position(e, false).before == 0;
    case K::LastChild: return position(e, false).after == 0;
    case K::OnlyChild: return position(e, false).before == 0 && position(e, false).after == 0;
    case K::NthChild: return nth_matches(p.nth, position(e, false).before + 1);
    case K::NthLastChild: return nth_matches(p.nth, position(e, false).after + 1);
    case K::FirstOfType: return position(e, true).before == 0;
    case K::LastOfType: return position(e, true).after == 0;
    case K::OnlyOfType: return position(e, true).before == 0 && position(e, true).after == 0;
    case K::NthOfType: return nth_matches(p.nth, position(e, true).before + 1);
    case K::NthLastOfType: return nth_matches(p.nth, position(e, true).after + 1);
    case K::Link:
    case K::AnyLink:
        return (e.is_html(U"a") || e.is_html(U"area")) && e.has_attribute(U"href");
    case K::Checked: return forms::is_checked(e);
    case K::Disabled: return forms::can_be_disabled(e) && forms::is_disabled(e);
    case K::Enabled: return forms::can_be_disabled(e) && !forms::is_disabled(e);
    case K::Focus: return e.document().focused() == &e;
    case K::FocusVisible: return e.document().focused() == &e && e.document().focus_visible();
    case K::FocusWithin: {
        const dom::Element* focused = e.document().focused();
        return focused && e.is_inclusive_ancestor_of(focused);
    }
    case K::PlaceholderShown: return forms::placeholder_shown(e);
    case K::Required: return forms::is_required(e);
    case K::Optional: return forms::can_be_required(e) && !forms::is_required(e);
    case K::ReadWrite: return forms::is_read_write(e);
    case K::ReadOnly: return !forms::is_read_write(e);
    case K::Valid: return forms::validity_applies(e) && forms::is_valid(e);
    case K::Invalid: return forms::validity_applies(e) && !forms::is_valid(e);
    case K::UserValid: return forms::user_validity(e) && forms::is_valid(e);
    case K::UserInvalid: return forms::user_validity(e) && !forms::is_valid(e);
    // A dialog shown with showModal() (Selectors 4 section 9.9).
    case K::Modal: {
        auto* d = dynamic_cast<const dialog::DialogElement*>(&e);
        return d && d->is_modal;
    }
    case K::Not: return !matches_any(*p.list, e);
    case K::Has: return matches_has(*p.list, e);
    case K::Hover: return designated_or_activated(e, e.document().hovered);
    case K::Active: return designated_or_activated(e, e.document().active);
    case K::HasAnchor: return &e == g_anchor;
    case K::Is:
    case K::Where: return matches_any(*p.list, e);
    }
    return false;
}

bool matches_from(const ComplexSelector& s, size_t i, const dom::Element& e) {
    for (const SimpleSelector& simple : s.compounds[i])
        if (!matches_simple(simple, e)) return false;
    if (i + 1 == s.compounds.size()) return true;
    using C = ComplexSelector::Combinator;
    switch (s.combinators[i]) {
    case C::Descendant:
        for (const dom::Element* a = parent_element(e); a; a = parent_element(*a))
            if (matches_from(s, i + 1, *a)) return true;
        return false;
    case C::Child: {
        const dom::Element* parent = parent_element(e);
        return parent && matches_from(s, i + 1, *parent);
    }
    case C::NextSibling:
    case C::SubsequentSibling: {
        if (!e.parent()) return false;
        if (record) record->children_affected.insert(e.parent());
        const auto& siblings = e.parent()->children();
        auto it = std::find(siblings.begin(), siblings.end(), &e);
        while (it != siblings.begin()) {
            --it;
            const dom::Element* sibling = (*it)->as_element();
            if (!sibling) continue;
            if (matches_from(s, i + 1, *sibling)) return true;
            if (s.combinators[i] == C::NextSibling) return false;
        }
        return false;
    }
    }
    return false;
}

Specificity max_specificity(const SelectorList& list) {
    Specificity most;
    for (const auto& s : list) most = std::max(most, specificity(s));
    return most;
}

}  // namespace

std::optional<SelectorList> parse_selector_list(const std::vector<ComponentValue>& prelude) {
    return SelectorParser::list(prelude, false);
}

void set_match_record(MatchRecord* r) { record = r; }

bool matches(const ComplexSelector& selector, const dom::Element& element, bool user_agent,
             std::u32string_view pseudo) {
    if (selector.pseudo_element == U"backdrop" || selector.pseudo_element == U"before" ||
        selector.pseudo_element == U"after" || !pseudo.empty()) {
        if (selector.pseudo_element != pseudo) return false;
        return selector.compounds[0].empty() ? selector.compounds.size() == 1 : matches_from(selector, 0, element);
    }
    const dom::Element* host = element.shadow_host();
    if (!selector.pseudo_element.empty()) {
        if (!host || element.shadow_pseudo() != selector.pseudo_element) return false;
        return selector.compounds[0].empty() ? selector.compounds.size() == 1 : matches_from(selector, 0, *host);
    }
    if (host && !user_agent) return false;
    return matches_from(selector, 0, element);
}

Specificity specificity(const ComplexSelector& selector) {
    Specificity s;
    if (!selector.pseudo_element.empty()) s.c++;
    for (const auto& compound : selector.compounds) {
        for (const auto& simple : compound) {
            if (std::holds_alternative<IdSelector>(simple)) {
                s.a++;
            } else if (auto* type = std::get_if<TypeSelector>(&simple)) {
                if (type->name != U"*") s.c++;
            } else if (auto* pseudo = std::get_if<PseudoClass>(&simple)) {
                using K = PseudoClass::Kind;
                if (pseudo->kind == K::Where || pseudo->kind == K::HasAnchor) continue;
                if (pseudo->kind == K::Not || pseudo->kind == K::Is || pseudo->kind == K::Has) {
                    Specificity inner = max_specificity(*pseudo->list);
                    s.a += inner.a;
                    s.b += inner.b;
                    s.c += inner.c;
                } else {
                    s.b++;
                }
            } else {
                s.b++;  // classes and attributes
            }
        }
    }
    return s;
}

}  // namespace css
