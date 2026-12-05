#include "css/style_engine.h"

#include <algorithm>
#include <functional>

#include "css/properties.h"

namespace css {

namespace {

using K = PseudoClass::Kind;
using C = ComplexSelector::Combinator;

// The pseudo-classes whose state the engine compares at each update.
constexpr K kStateKinds[] = {
    K::Link,          K::AnyLink,          K::Checked,  K::Disabled, K::Enabled,   K::Focus,
    K::FocusVisible,  K::FocusWithin,      K::PlaceholderShown, K::Required, K::Optional,
    K::ReadOnly,      K::ReadWrite,        K::Valid,    K::Invalid,  K::UserValid, K::UserInvalid, K::Modal, K::Hover, K::Active,
};

bool is_state(K kind) {
    for (K k : kStateKinds)
        if (k == kind) return true;
    return false;
}

// A compound's features, with those of the subjects of any :is(),
// :where() and :not() in it.
struct Features {
    std::set<std::u32string> classes, ids, tags, attributes;
    std::set<K> pseudos;
    bool has_filter() const { return !classes.empty() || !ids.empty() || !tags.empty() || !attributes.empty(); }
};

void add_features(const CompoundSelector& compound, Features& f, std::vector<const ComplexSelector*>& inner) {
    for (const SimpleSelector& simple : compound) {
        if (auto* t = std::get_if<TypeSelector>(&simple)) {
            if (t->name != U"*") f.tags.insert(t->name);
        } else if (auto* id = std::get_if<IdSelector>(&simple)) {
            f.ids.insert(id->name);
        } else if (auto* c = std::get_if<ClassSelector>(&simple)) {
            f.classes.insert(c->name);
        } else if (auto* a = std::get_if<AttributeSelector>(&simple)) {
            f.attributes.insert(a->name);
        } else if (auto* p = std::get_if<PseudoClass>(&simple)) {
            if (is_state(p->kind)) f.pseudos.insert(p->kind);
            // What's in a :has() is about other elements (StyleEngine::
            // scan_has).
            if (p->list && p->kind != K::Has)
                for (const ComplexSelector& s : *p->list) {
                    add_features(s.compounds[0], f, inner);
                    inner.push_back(&s);
                }
        }
    }
}

std::vector<std::u32string> class_list(const std::optional<std::u32string>& value) {
    std::vector<std::u32string> out;
    if (!value) return out;
    size_t i = 0;
    while (i < value->size()) {
        size_t end = value->find_first_of(U" \t\n\f\r", i);
        if (end == std::u32string::npos) end = value->size();
        if (end > i) out.push_back(value->substr(i, end - i));
        i = end + 1;
    }
    return out;
}

// The element children of a node in the flat tree's styling order:
// its children, then its shadow tree's.
template <typename F>
void for_each_child_element(dom::Element& e, F f) {
    for (dom::Node* child : e.children())
        if (dom::Element* c = child->as_element()) f(*c);
    if (dom::ShadowRoot* shadow = e.shadow_root())
        for (dom::Node* child : shadow->children())
            if (dom::Element* c = child->as_element()) f(*c);
}

// Whether an element has one of a descendant set's features.
bool has_feature(const dom::Element& e, const InvalidationSet& set) {
    if (set.tags.count(e.local_name())) return true;
    if (auto id = e.attribute(U"id"); id && set.ids.count(*id)) return true;
    for (const auto& c : class_list(e.attribute(U"class")))
        if (set.classes.count(c)) return true;
    for (const auto& a : set.attributes)
        if (e.has_attribute(a)) return true;
    return false;
}

void mark_descendants(dom::Element& e, const InvalidationSet& set) {
    for_each_child_element(e, [&](dom::Element& c) {
        if (has_feature(c, set)) c.set_needs_style_recalc(dom::StyleChange::Local);
        mark_descendants(c, set);
    });
}

}  // namespace

StyleEngine::StyleEngine(dom::Document& document) : document_(document) { document_.change_observer = this; }

StyleEngine::~StyleEngine() {
    if (document_.change_observer == this) document_.change_observer = nullptr;
}

// ---- Invalidation sets (Blink's RuleFeatureSet) ----

void StyleEngine::collect_features(const std::vector<const StyleSheet*>& sheets) {
    by_class_.clear();
    by_id_.clear();
    by_attribute_.clear();
    by_pseudo_.clear();
    uses_has_ = has_before_sibling_ = false;
    has_pseudos_.clear();
    auto add_sheet = [&](const StyleSheet& sheet) {
        for (const StyleRule& rule : sheet.rules)
            for (const ComplexSelector& selector : rule.selectors) {
                add_selector(selector);
                scan_has(selector, false);
            }
    };
    add_sheet(user_agent_style_sheet());
    for (const StyleSheet* sheet : sheets) add_sheet(*sheet);
}

void StyleEngine::add_selector(const ComplexSelector& selector) {
    std::vector<const ComplexSelector*> inner;
    Features subject;
    add_features(selector.compounds[0], subject, inner);
    bool whole = !subject.has_filter() || !selector.pseudo_element.empty();

    // Each set a feature keys, by its kind.
    auto each_set = [&](const Features& f, auto apply) {
        for (const auto& c : f.classes) apply(by_class_[c]);
        for (const auto& i : f.ids) apply(by_id_[i]);
        for (const auto& a : f.attributes) apply(by_attribute_[a]);
        for (K p : f.pseudos) apply(by_pseudo_[p]);
    };
    each_set(subject, [&](InvalidationSet& s) {
        s.self = true;
        // A pseudo-element's style is its host's shadow tree's.
        if (!selector.pseudo_element.empty()) s.whole_subtree = true;
    });

    for (size_t i = 1; i < selector.compounds.size(); i++) {
        Features left;
        add_features(selector.compounds[i], left, inner);
        C combinator = selector.combinators[i - 1];
        if (combinator == C::NextSibling || combinator == C::SubsequentSibling) {
            bool descends = false;
            for (size_t j = 0; j + 1 < i; j++)
                descends = descends || selector.combinators[j] == C::Descendant || selector.combinators[j] == C::Child;
            each_set(left, [&](InvalidationSet& s) {
                s.siblings = true;
                if (descends) s.sibling_subtrees = true;
            });
            continue;
        }
        each_set(left, [&](InvalidationSet& s) {
            if (whole) {
                s.whole_subtree = true;
                return;
            }
            s.classes.insert(subject.classes.begin(), subject.classes.end());
            s.ids.insert(subject.ids.begin(), subject.ids.end());
            s.tags.insert(subject.tags.begin(), subject.tags.end());
            s.attributes.insert(subject.attributes.begin(), subject.attributes.end());
        });
    }

    // An :is(), :where() or :not()'s own complex selectors: their
    // subjects count as the outer compound's, and features further left
    // invalidate the whole subtree.
    for (const ComplexSelector* s : inner) {
        add_selector(*s);
        for (size_t i = 1; i < s->compounds.size(); i++) {
            Features left;
            std::vector<const ComplexSelector*> nested;
            add_features(s->compounds[i], left, nested);
            each_set(left, [&](InvalidationSet& set) {
                set.self = true;
                set.whole_subtree = true;
            });
        }
    }
}

// The :has()es in a selector: the states their arguments test are
// polled, and whether one is followed by a sibling combinator noted.
void StyleEngine::scan_has(const ComplexSelector& selector, bool inside) {
    for (size_t i = 0; i < selector.compounds.size(); i++)
        for (const SimpleSelector& simple : selector.compounds[i]) {
            auto* p = std::get_if<PseudoClass>(&simple);
            if (!p) continue;
            if (inside && is_state(p->kind)) {
                has_pseudos_.insert(p->kind);
                by_pseudo_[p->kind];
            }
            if (p->kind == K::Has) {
                uses_has_ = true;
                if (i > 0 && (selector.combinators[i - 1] == C::NextSibling ||
                              selector.combinators[i - 1] == C::SubsequentSibling))
                    has_before_sibling_ = true;
            }
            if (p->list)
                for (const ComplexSelector& s : *p->list) scan_has(s, inside || p->kind == K::Has);
        }
}

// Something changed at node: each element :has() was tested on that it
// could have reached (an ancestor, or an earlier sibling of one) is
// restyled with its subtree, and its later siblings too if a :has() is
// followed by a sibling combinator. Blink instead walks only the
// ancestors and siblings its :has() invalidation sets name.
void StyleEngine::has_changed(dom::Node& node) {
    if (!uses_has_) return;
    auto restyle = [&](dom::Element& e) {
        e.set_needs_style_recalc(dom::StyleChange::Subtree);
        if (has_before_sibling_ && e.parent()) {
            bool after = false;
            for (dom::Node* n : e.parent()->children()) {
                if (dom::Element* s = n->as_element(); s && after) s->set_needs_style_recalc(dom::StyleChange::Subtree);
                after = after || n == &e;
            }
        }
    };
    for (dom::Node* a = &node; a; a = a->parent()) {
        for (dom::Node* s = a; s; s = s->previous_sibling())
            if (dom::Element* e = s->as_element(); e && record_.affected_by_has.count(e)) restyle(*e);
    }
}

void StyleEngine::invalidate(dom::Element& element, const InvalidationSet& set) {
    if (set.self) element.set_needs_style_recalc(dom::StyleChange::Local);
    if (set.whole_subtree) element.set_needs_style_recalc(dom::StyleChange::Subtree);
    else if (!set.classes.empty() || !set.ids.empty() || !set.tags.empty() || !set.attributes.empty())
        mark_descendants(element, set);
    if (set.siblings && element.parent()) {
        const auto& siblings = element.parent()->children();
        auto it = std::find(siblings.begin(), siblings.end(), &element);
        for (++it; it != siblings.end(); ++it)
            if (dom::Element* s = (*it)->as_element())
                s->set_needs_style_recalc(set.sibling_subtrees ? dom::StyleChange::Subtree : dom::StyleChange::Local);
    }
}

// ---- Changes ----

void StyleEngine::attribute_changed(dom::Element& element, const std::u32string& name,
                                    const std::optional<std::u32string>& old_value) {
    if (!styled_) return;
    // The element's own style and box, for its style attribute, its
    // presentational hints, and what layout reads from attributes.
    element.set_needs_style_recalc(dom::StyleChange::Local);
    element.set_needs_reattach();
    auto lookup = [&](const auto& map, const std::u32string& key) {
        if (auto it = map.find(key); it != map.end()) invalidate(element, it->second);
    };
    if (name == U"class") {
        auto before = class_list(old_value), after = class_list(element.attribute(U"class"));
        std::set<std::u32string> a(before.begin(), before.end()), b(after.begin(), after.end());
        for (const auto& c : a)
            if (!b.count(c)) lookup(by_class_, c);
        for (const auto& c : b)
            if (!a.count(c)) lookup(by_class_, c);
    } else if (name == U"id") {
        if (old_value) lookup(by_id_, *old_value);
        if (auto now = element.attribute(U"id")) lookup(by_id_, *now);
    }
    lookup(by_attribute_, name);
    has_changed(element);
}

void StyleEngine::children_changed(dom::Node& parent) {
    parent.set_needs_reattach();
    // A child gone or come may have been what a :has() found, at any of
    // its siblings.
    for (dom::Node* child : parent.children())
        if (dom::Element* e = child->as_element(); e && record_.affected_by_has.count(e))
            e->set_needs_style_recalc(dom::StyleChange::Subtree);
    has_changed(parent);
    if (record_.affected_by_empty.count(&parent)) parent.set_needs_style_recalc(dom::StyleChange::Local);
    if (record_.children_affected.count(&parent))
        for (dom::Node* child : parent.children())
            if (dom::Element* e = child->as_element()) e->set_needs_style_recalc(dom::StyleChange::Subtree);
}

void StyleEngine::child_inserted(dom::Node& parent, dom::Node& child) {
    if (!styled_) return;
    // One styled before, moved back in, has styles that may be stale all
    // through.
    if (dom::Element* e = child.as_element())
        e->set_needs_style_recalc(styles_.count(e) ? dom::StyleChange::Subtree : dom::StyleChange::Local);
    children_changed(parent);
}

void StyleEngine::child_removed(dom::Node& parent) {
    if (styled_) children_changed(parent);
}

// Going into the top layer or out of it changes its position, and moves
// its boxes from its parent's to beside the root's.
void StyleEngine::top_layer_changed(dom::Element& element) {
    if (!styled_) return;
    element.set_needs_style_recalc(dom::StyleChange::Local);
    element.set_needs_reattach();
    if (dom::Node* parent = element.flat_parent()) parent->set_needs_reattach();
    if (dom::Element* root = document_.document_element()) root->set_needs_reattach();
}

void StyleEngine::text_changed(dom::Text& text) {
    if (!styled_ || !text.parent()) return;
    children_changed(*text.parent());
}

// Each element's state of the pseudo-classes the sheets use, compared
// with the last update's; Blink instead calls PseudoStateChanged where
// each state changes.
void StyleEngine::poll_states() {
    std::vector<std::pair<K, ComplexSelector>> probes;
    for (const auto& [kind, set] : by_pseudo_) {
        ComplexSelector s;
        s.compounds.push_back({PseudoClass{kind, {}, nullptr}});
        probes.emplace_back(kind, std::move(s));
    }
    if (probes.empty()) return;
    std::unordered_map<const dom::Element*, uint32_t> now;
    std::function<void(dom::Element&)> visit = [&](dom::Element& e) {
        uint32_t bits = 0;
        for (size_t i = 0; i < probes.size(); i++)
            if (matches(probes[i].second, e, true)) bits |= 1u << i;
        now[&e] = bits;
        if (auto it = states_.find(&e); it != states_.end() && it->second != bits)
            for (size_t i = 0; i < probes.size(); i++)
                if ((it->second ^ bits) & (1u << i)) {
                    invalidate(e, by_pseudo_.at(probes[i].first));
                    if (has_pseudos_.count(probes[i].first)) has_changed(e);
                }
        for_each_child_element(e, visit);
    };
    if (dom::Element* root = document_.document_element()) visit(*root);
    states_ = std::move(now);
}

// ---- Recalc ----

void StyleEngine::update(const std::vector<const StyleSheet*>& sheets, const MediaValues& media) {
    dom::Element* root = document_.document_element();
    if (!root) return;
    if (!styled_ || sheets != sheets_) collect_features(sheets);
    // New sheets, or a media query's result changed: everything, as the
    // rules that apply may give any element a new style. Otherwise a new
    // viewport restyles only what used its size, as Blink restyles what
    // has viewport units.
    bool media_changed = !(media == media_);
    bool sheets_changed = !styled_ || sheets != sheets_;
    bool results_changed = (sheets_changed || media_changed) && media_results_changed(sheets, media);
    if (sheets_changed || results_changed) {
        sheets_ = sheets;
        media_ = media;
        states_.clear();
        root->set_needs_style_recalc(dom::StyleChange::Subtree);
    } else if (media_changed) {
        media_ = media;
        for (const auto& [e, style] : styles_)
            if (style->has_viewport_units) const_cast<dom::Element*>(e)->set_needs_style_recalc(dom::StyleChange::Local);
        for (const StyleMap* pseudo : {&pseudo_.before, &pseudo_.after})
            for (const auto& [e, style] : *pseudo)
                if (style->has_viewport_units)
                    const_cast<dom::Element*>(e)->set_needs_style_recalc(dom::StyleChange::Local);
    }
    poll_states();
    // What animates is styled again at the new time; what left the
    // document stops.
    for (dom::Element* e : animations_.ticking()) {
        if (e->is_connected()) e->set_needs_style_recalc(dom::StyleChange::Local);
        else animations_.remove(*e);
    }
    styled_ = true;
    set_match_record(&record_);
    static const ComputedStyle initial;
    recalc(*root, initial, Propagate::None);
    set_match_record(nullptr);
    document_.child_needs_style_recalc = false;
    update_backdrops();
}

// Whether any of the sheets' @media rules match differently now, each
// list's last result kept.
bool StyleEngine::media_results_changed(const std::vector<const StyleSheet*>& sheets, const MediaValues& media) {
    bool changed = false;
    std::unordered_map<const MediaQueryList*, bool> now;
    for (const StyleSheet* sheet : sheets)
        for (const StyleRule& rule : sheet->rules)
            for (const auto& list : rule.media) {
                if (now.count(list.get())) continue;
                bool match = matches(*list, media);
                now[list.get()] = match;
                auto it = media_results_.find(list.get());
                if (it == media_results_.end() || it->second != match) changed = true;
            }
    media_results_ = std::move(now);
    return changed;
}

// An element's ::before or ::after, inheriting from it, restyled with
// it; a change rebuilds the element's boxes.
void StyleEngine::update_pseudo(StyleMap& map, dom::Element& element, const ComputedStyle& style,
                                std::u32string_view name) {
    const dom::Element* root = document_.document_element();
    double root_font_size = &element == root ? 16 : styles_.at(root)->font_size;
    auto next = compute_style(element, style, sheets_, root_font_size, media_, name);
    auto it = map.find(&element);
    if (!next) {
        if (it != map.end()) {
            map.erase(it);
            element.set_needs_reattach();
        }
        return;
    }
    if (it == map.end()) {
        map.emplace(&element, std::move(next));
        element.set_needs_reattach();
    } else if (!(*it->second == *next)) {
        *it->second = std::move(*next);
        element.set_needs_reattach();
    }
}

// Each top-layer element's ::backdrop, inheriting from it; there are
// few, so they're styled at every update.
void StyleEngine::update_backdrops() {
    StyleMap next;
    for (dom::Element* e : document_.top_layer()) {
        auto it = styles_.find(e);
        if (it == styles_.end()) continue;
        auto style = compute_style(*e, *it->second, sheets_, styles_.at(document_.document_element())->font_size,
                                   media_, U"backdrop");
        auto old = pseudo_.backdrop.find(e);
        if (old != pseudo_.backdrop.end() && *old->second == *style) {
            next.emplace(e, std::move(old->second));
        } else {
            e->set_needs_reattach();
            next.emplace(e, std::move(style));
        }
    }
    pseudo_.backdrop = std::move(next);
}

void StyleEngine::recalc(dom::Element& element, const ComputedStyle& parent, Propagate propagate) {
    using dom::StyleChange;
    bool subtree = element.style_change == StyleChange::Subtree || propagate == Propagate::Descendants;
    auto it = styles_.find(&element);
    bool needed = subtree || element.style_change == StyleChange::Local || propagate == Propagate::Children ||
                  it == styles_.end();
    Propagate children = subtree ? Propagate::Descendants : Propagate::None;
    if (needed) {
        const dom::Element* root = document_.document_element();
        double root_font_size = &element == root ? 16 : styles_.at(root)->font_size;
        std::vector<bool> important;
        auto style = compute_style(element, parent, sheets_, root_font_size, media_, {}, &important);
        bool animates = animations_.has(element) ||
                        std::any_of(style->animation_name.begin(), style->animation_name.end(),
                                    [](const std::u32string& n) { return n != U"none"; }) ||
                        std::any_of(style->transition_duration.begin(), style->transition_duration.end(),
                                    [](double d) { return d > 0; }) ||
                        std::any_of(style->transition_delay.begin(), style->transition_delay.end(),
                                    [](double d) { return d > 0; });
        if (animates) {
            ComputeContext context{parent, root_font_size, media_.width, media_.height};
            animations_.apply(element, it == styles_.end() ? nullptr : it->second.get(), *style, important, context,
                              sheets_, media_, displayed(element, *style));
        }
        if (it == styles_.end()) {
            it = styles_.emplace(&element, std::move(style)).first;
            children = std::max(children, Propagate::Children);
            element.set_needs_reattach();
        } else if (!(*it->second == *style)) {
            // As Blink's ComputeDifference: an inherited change reaches
            // the children, and the root's font size every rem.
            if (!inherited_equal(*it->second, *style)) children = std::max(children, Propagate::Children);
            if (&element == root && it->second->font_size != style->font_size) children = Propagate::Descendants;
            // In place, so the boxes' pointers to it stay good.
            *it->second = std::move(*style);
            element.set_needs_reattach();
        }
        update_pseudo(pseudo_.before, element, *it->second, U"before");
        update_pseudo(pseudo_.after, element, *it->second, U"after");
    }
    element.style_change = StyleChange::None;
    if (children != Propagate::None || element.child_needs_style_recalc) {
        const ComputedStyle& own = *it->second;
        for_each_child_element(element, [&](dom::Element& c) { recalc(c, own, children); });
    }
    element.child_needs_style_recalc = false;
    if (dom::ShadowRoot* shadow = element.shadow_root()) shadow->child_needs_style_recalc = false;
}

// Neither it nor an ancestor is display: none; those are styled before
// it.
bool StyleEngine::displayed(const dom::Element& element, const ComputedStyle& style) const {
    if (style.display == Display::None) return false;
    for (const dom::Node* n = element.flat_parent(); n; n = n->flat_parent()) {
        auto* e = dynamic_cast<const dom::Element*>(n);
        if (!e) continue;
        auto it = styles_.find(e);
        if (it != styles_.end() && it->second->display == Display::None) return false;
    }
    return true;
}

}  // namespace css
