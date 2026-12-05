#pragma once

// Keeping every element's style up to date as the document changes, as
// Blink's StyleEngine does: invalidation sets, the nodes' dirty flags,
// and recalc (DESIGN.md, "Updating the page").

#include <map>
#include <set>
#include <unordered_map>

#include "css/animations.h"
#include "css/cascade.h"
#include "css/selectors.h"

namespace css {

// What a change to one feature (a class, an id, an attribute or a
// pseudo-class's state) invalidates, as Blink's InvalidationSet.
struct InvalidationSet {
    bool self = false;
    // Descendants: all of them, or those with one of these features.
    bool whole_subtree = false;
    std::set<std::u32string> classes, ids, tags, attributes;
    // Following siblings, and their subtrees.
    bool siblings = false, sibling_subtrees = false;
};

// The styles of elements' pseudo-elements that generate boxes, by their
// originating elements: only those some rule styles.
struct PseudoStyles {
    StyleMap backdrop, before, after;
};

class StyleEngine : public dom::ChangeObserver {
public:
    explicit StyleEngine(dom::Document& document);
    ~StyleEngine() override;

    // Brings every element's style up to date, marking the boxes of
    // those whose style changed for rebuilding.
    void update(const std::vector<const StyleSheet*>& sheets, const MediaValues& media);
    const StyleMap& styles() const { return styles_; }
    const PseudoStyles& pseudo_styles() const { return pseudo_; }

    // Animations and transitions: the time the next update styles them
    // at, in ms; whether any changes with time, so needs more frames;
    // and the events they've fired since last asked.
    void set_time(double now) { animations_.set_time(now); }
    bool animating() const { return !animations_.ticking().empty(); }
    std::vector<AnimationEvent> take_animation_events() { return animations_.take_events(); }

    void attribute_changed(dom::Element& element, const std::u32string& name,
                           const std::optional<std::u32string>& old_value) override;
    void child_inserted(dom::Node& parent, dom::Node& child) override;
    void child_removed(dom::Node& parent) override;
    void text_changed(dom::Text& text) override;
    void top_layer_changed(dom::Element& element) override;

private:
    enum class Propagate { None, Children, Descendants };

    void collect_features(const std::vector<const StyleSheet*>& sheets);
    void add_selector(const ComplexSelector& selector);
    void invalidate(dom::Element& element, const InvalidationSet& set);
    void scan_has(const ComplexSelector& selector, bool inside);
    void has_changed(dom::Node& node);
    void children_changed(dom::Node& parent);
    void poll_states();
    void recalc(dom::Element& element, const ComputedStyle& parent, Propagate propagate);
    void update_backdrops();
    bool media_results_changed(const std::vector<const StyleSheet*>& sheets, const MediaValues& media);
    void update_pseudo(StyleMap& map, dom::Element& element, const ComputedStyle& style, std::u32string_view name);

    bool displayed(const dom::Element& element, const ComputedStyle& style) const;

    dom::Document& document_;
    StyleMap styles_;
    Animations animations_;
    PseudoStyles pseudo_;
    bool styled_ = false;  // whether the first update has run
    std::vector<const StyleSheet*> sheets_;
    MediaValues media_;
    std::unordered_map<const MediaQueryList*, bool> media_results_;

    std::unordered_map<std::u32string, InvalidationSet> by_class_, by_id_, by_attribute_;
    std::map<PseudoClass::Kind, InvalidationSet> by_pseudo_;
    MatchRecord record_;
    bool uses_has_ = false, has_before_sibling_ = false;
    std::set<PseudoClass::Kind> has_pseudos_;
    // Each element's states of the pseudo-classes the sheets use, as
    // they were at the last update.
    std::unordered_map<const dom::Element*, uint32_t> states_;
};

}  // namespace css
