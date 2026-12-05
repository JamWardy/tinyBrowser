#pragma once

// CSS Animations 1 and CSS Transitions 1, timed as Web Animations 1
// times them: each element's running animations and transitions, the
// values they give now, and the events they fire (DESIGN.md,
// "Animations and transitions").

#include <unordered_map>
#include <unordered_set>

#include "css/cascade.h"

namespace css {

struct AnimationEvent {
    enum class Type {
        AnimationStart, AnimationIteration, AnimationEnd, AnimationCancel,
        TransitionRun, TransitionStart, TransitionEnd, TransitionCancel,
    };
    Type type;
    dom::Element* target;
    std::u32string name;  // the animation's, or the transition's property
    double elapsed;       // in seconds
};

class Animations {
public:
    // The document timeline's time, in ms.
    void set_time(double now) { now_ = now; }

    // The element's style now: `style` comes as the cascade gave it, with
    // `important` saying which properties an !important declaration set,
    // and goes with its animations' values over those that aren't, then
    // its transitions' over all. `before` is its style at the last style
    // change, if it had one; `displayed`, whether neither it nor an
    // ancestor is display: none, which cancels them all.
    void apply(dom::Element& element, const ComputedStyle* before, ComputedStyle& style, const std::vector<bool>& important,
               const ComputeContext& context, const std::vector<const StyleSheet*>& sheets, const MediaValues& media,
               bool displayed);
    // An element taken out of the document: its animations and
    // transitions go, cancelled.
    void remove(dom::Element& element);

    // The elements whose style changes with time: what needs another
    // frame.
    std::vector<dom::Element*> ticking() const;
    bool has(const dom::Element& element) const { return states_.count(const_cast<dom::Element*>(&element)) > 0; }
    std::vector<AnimationEvent> take_events() { return std::exchange(events_, {}); }

private:
    struct Animation {
        std::u32string name;
        double start_time;
        std::optional<double> hold;  // its local time, while paused
        // Where it was at the last update, for its events.
        enum class Phase { None, Before, Active, After } phase = Phase::None;
        double iteration = 0;
    };
    struct Transition {
        PropertyId property;
        double start_time, end_time;  // its delay is before start_time
        double delay;
        EasingFunction easing;
        std::shared_ptr<const ComputedStyle> from, to, reversing_adjusted_start;
        double shortening = 1;
        bool started = false;  // transitionstart fired
    };
    struct State {
        std::vector<Animation> animations;
        std::vector<Transition> running;
        std::unordered_map<PropertyId, std::shared_ptr<const ComputedStyle>> completed;  // by end value
    };

    void update_animations(dom::Element& element, State& state, ComputedStyle& style, const std::vector<bool>& important,
                           const ComputeContext& context, const std::vector<const StyleSheet*>& sheets,
                           const MediaValues& media, std::unordered_set<PropertyId>& animated);
    void update_transitions(dom::Element& element, State& state, const ComputedStyle& before, const ComputedStyle& after,
                            const std::unordered_set<PropertyId>& animated);
    void apply_transitions(dom::Element& element, State& state, ComputedStyle& style);
    void cancel(dom::Element& element, State& state);
    void cancel_transition(dom::Element& element, const Transition& t);

    double now_ = 0;
    std::unordered_map<dom::Element*, State> states_;
    // Those display: none at their last update, whose next style change
    // starts no transitions.
    std::unordered_set<const dom::Element*> hidden_;
    std::vector<AnimationEvent> events_;
};

}  // namespace css
