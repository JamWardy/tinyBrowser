#include "css/animations.h"

#include <cmath>

#include "css/interpolation.h"

namespace css {

namespace {

using Type = AnimationEvent::Type;

// An animation's timing: the index'th of each animation-* list, the
// lists repeated as needed (CSS Animations 1 section 4.2).
struct Timing {
    double duration, delay, iterations;
    EasingFunction easing;
    AnimationDirection direction;
    AnimationFillMode fill;
    bool paused;
    double active_duration() const { return duration == 0 || iterations == 0 ? 0 : duration * iterations; }
};

template <typename T>
T at(const std::vector<T>& list, size_t i) {
    return list[i % list.size()];
}

Timing timing_of(const ComputedStyle& s, size_t i) {
    return {at(s.animation_duration, i),    at(s.animation_delay, i),     at(s.animation_iteration_count, i),
            at(s.animation_timing_function, i), at(s.animation_direction, i), at(s.animation_fill_mode, i),
            at(s.animation_paused, i)};
}

// Web Animations 1 section 4.5: the phase at a local time, the current
// iteration, and the directed progress, none if it has no effect then.
struct Progress {
    enum class Phase { None, Before, Active, After } phase;
    double iteration = 0;
    std::optional<double> directed;
};

Progress progress_at(const Timing& t, double local) {
    using Phase = Progress::Phase;
    double active = t.active_duration();
    Progress p{local < t.delay ? Phase::Before : local < t.delay + active ? Phase::Active : Phase::After, 0, std::nullopt};
    std::optional<double> overall;
    bool backwards = t.fill == AnimationFillMode::Backwards || t.fill == AnimationFillMode::Both;
    bool forwards = t.fill == AnimationFillMode::Forwards || t.fill == AnimationFillMode::Both;
    if (p.phase == Phase::Before && backwards) overall = 0;
    if (p.phase == Phase::Active) overall = (local - t.delay) / t.duration;
    if (p.phase == Phase::After && forwards) overall = t.duration == 0 ? t.iterations : active / t.duration;
    if (!overall) return p;
    double simple = std::isinf(*overall) ? 0 : std::fmod(*overall, 1.0);
    // Ending on an iteration's end is the end of the last, not the start
    // of the next.
    if (simple == 0 && p.phase == Phase::After && t.iterations != 0 && *overall != 0) simple = 1;
    p.iteration = simple == 1 ? t.iterations - 1 : std::floor(*overall);
    bool reversed = t.direction == AnimationDirection::Reverse;
    if (t.direction == AnimationDirection::Alternate || t.direction == AnimationDirection::AlternateReverse) {
        bool odd = std::isinf(p.iteration) ? false : std::fmod(p.iteration, 2) == 1;
        reversed = t.direction == AnimationDirection::Alternate ? odd : !odd;
    }
    p.directed = reversed ? 1 - simple : simple;
    return p;
}

// The last @keyframes of a name whose media matches.
const KeyframesRule* keyframes_named(const std::u32string& name, const std::vector<const StyleSheet*>& sheets,
                                     const MediaValues& media) {
    const KeyframesRule* found = nullptr;
    for (const StyleSheet* sheet : sheets)
        for (const KeyframesRule& rule : sheet->keyframes)
            if (rule.name == name &&
                std::all_of(rule.media.begin(), rule.media.end(), [&](const auto& m) { return matches(*m, media); }))
                found = &rule;
    return found;
}

std::shared_ptr<const ComputedStyle> snapshot(PropertyId id, const ComputedStyle& from) {
    auto s = std::make_shared<ComputedStyle>();
    copy_property(id, *s, from);
    return s;
}

// A value at an eased progress between two styles' values: by type, or
// either one as discrete values are.
void blend_into(PropertyId id, const ComputedStyle& a, const ComputedStyle& b, double t, ComputedStyle& out) {
    if (!interpolate(id, a, b, t, out)) copy_property(id, out, t < 0.5 ? a : b);
}

}  // namespace

void Animations::apply(dom::Element& element, const ComputedStyle* before, ComputedStyle& style,
                       const std::vector<bool>& important, const ComputeContext& context,
                       const std::vector<const StyleSheet*>& sheets, const MediaValues& media, bool displayed) {
    auto it = states_.find(&element);
    if (!displayed) {
        if (it != states_.end()) {
            cancel(element, it->second);
            states_.erase(it);
        }
        hidden_.insert(&element);
        return;
    }
    // Shown again, it starts afresh: no transitions from how it was.
    if (hidden_.erase(&element)) before = nullptr;
    bool animations = std::any_of(style.animation_name.begin(), style.animation_name.end(),
                                  [](const std::u32string& n) { return n != U"none"; });
    bool transitions = false;
    for (size_t i = 0; i < std::max(style.transition_duration.size(), style.transition_delay.size()); i++)
        transitions = transitions || std::max(0.0, at(style.transition_duration, i)) + at(style.transition_delay, i) > 0;
    if (it == states_.end()) {
        if (!animations && !(transitions && before)) return;
        it = states_.emplace(&element, State{}).first;
    }
    State& state = it->second;
    std::unordered_set<PropertyId> animated;
    update_animations(element, state, style, important, context, sheets, media, animated);
    if (before) update_transitions(element, state, *before, style, animated);
    apply_transitions(element, state, style);
    if (state.animations.empty() && state.running.empty() && state.completed.empty()) states_.erase(it);
}

// CSS Animations 1 section 4.2: the names matched with the running
// animations from the end of the list, so a name's last one keeps
// running and the others start; then each one's keyframes applied in
// order, the last winning.
void Animations::update_animations(dom::Element& element, State& state, ComputedStyle& style,
                                   const std::vector<bool>& important, const ComputeContext& context,
                                   const std::vector<const StyleSheet*>& sheets, const MediaValues& media,
                                   std::unordered_set<PropertyId>& animated) {
    std::vector<const KeyframesRule*> rules(style.animation_name.size(), nullptr);
    std::vector<Animation> next(style.animation_name.size());
    std::vector<Animation> old = std::move(state.animations);
    for (size_t i = style.animation_name.size(); i-- > 0;) {
        const std::u32string& name = style.animation_name[i];
        // One with no @keyframes doesn't run, and fires no events.
        if (name != U"none") rules[i] = keyframes_named(name, sheets, media);
        if (!rules[i]) continue;
        auto match = std::find_if(old.rbegin(), old.rend(), [&](const Animation& a) { return a.name == name; });
        if (match != old.rend()) {
            next[i] = *match;
            old.erase(std::next(match).base());
        } else {
            next[i] = Animation{name, now_, std::nullopt};
        }
    }
    for (Animation& gone : old) {
        // Its last timing isn't kept, so the cancel's elapsed time is how
        // long it had run.
        double ran = gone.hold.value_or(now_ - gone.start_time);
        if (gone.phase == Animation::Phase::Active)
            events_.push_back({Type::AnimationCancel, &element, gone.name, std::max(0.0, ran) / 1000});
    }
    const ComputedStyle underlying = style;
    for (size_t i = 0; i < next.size(); i++) {
        if (!rules[i]) continue;
        Animation& a = next[i];
        Timing t = timing_of(style, i);
        if (t.paused && !a.hold) a.hold = now_ - a.start_time;
        if (!t.paused && a.hold) {
            a.start_time = now_ - *a.hold;
            a.hold.reset();
        }
        double local = a.hold.value_or(now_ - a.start_time);
        Progress p = progress_at(t, local);

        // Section 5.2's events, from where it was to where it is.
        using Phase = Animation::Phase;
        Phase phase = static_cast<Phase>(p.phase);
        bool was_running = a.phase == Phase::Active;
        bool was_done = a.phase == Phase::After;
        double start_elapsed = std::min(std::max(-t.delay, 0.0), t.active_duration()) / 1000;
        if (phase == Phase::Active && !was_running)
            events_.push_back({Type::AnimationStart, &element, a.name, start_elapsed});
        if (phase == Phase::After && !was_done) {
            if (!was_running) events_.push_back({Type::AnimationStart, &element, a.name, start_elapsed});
            events_.push_back({Type::AnimationEnd, &element, a.name, t.active_duration() / 1000});
        }
        if (phase == Phase::Active && was_running && p.iteration != a.iteration)
            events_.push_back({Type::AnimationIteration, &element, a.name, p.iteration * t.duration / 1000});
        a.phase = phase;
        a.iteration = p.iteration;
        if (!p.directed) continue;

        // Each keyframe's values, computed for this element over what's
        // underneath: the base style, which the missing 0% and 100%
        // keyframes take too (section 3).
        const auto& frames = rules[i]->keyframes;
        std::vector<ComputedStyle> values(frames.size(), underlying);
        std::vector<std::unordered_set<PropertyId>> sets(frames.size());
        for (size_t f = 0; f < frames.size(); f++)
            for (const CascadeDeclaration& d : frames[f].declarations)
                for (PropertyId id : d.longhands)
                    if (apply_declaration(id, d, values[f], context)) sets[f].insert(id);
        std::unordered_set<PropertyId> properties;
        for (const auto& set : sets) properties.insert(set.begin(), set.end());
        for (PropertyId id : properties) {
            if (important[id]) continue;
            struct Stop {
                double offset;
                const ComputedStyle* value;
                std::optional<EasingFunction> easing;
            };
            std::vector<Stop> stops;
            for (size_t f = 0; f < frames.size(); f++) {
                if (!sets[f].count(id)) continue;
                // At one offset, the last wins.
                if (!stops.empty() && stops.back().offset == frames[f].offset) stops.pop_back();
                stops.push_back({frames[f].offset, &values[f], frames[f].easing});
            }
            if (stops.front().offset > 0) stops.insert(stops.begin(), {0, &underlying, std::nullopt});
            if (stops.back().offset < 1) stops.push_back({1, &underlying, std::nullopt});
            double d = *p.directed;
            size_t k = 0;
            while (k + 2 < stops.size() && stops[k + 1].offset <= d) k++;
            const Stop &from = stops[k], &to = stops[k + 1];
            double span = to.offset - from.offset;
            double local_progress = span > 0 ? (d - from.offset) / span : 1;
            // A keyframe's own easing, else the animation's, to the next.
            double eased = from.easing.value_or(t.easing)(local_progress);
            blend_into(id, *from.value, *to.value, eased, style);
            animated.insert(id);
        }
    }
    state.animations.clear();
    for (size_t i = 0; i < next.size(); i++)
        if (rules[i]) state.animations.push_back(next[i]);
}

// CSS Transitions 1 section 3, for each property a transition-property
// item matches or that has a transition: the steps as numbered there.
// What an animation animates starts none.
void Animations::update_transitions(dom::Element& element, State& state, const ComputedStyle& before,
                                    const ComputedStyle& after, const std::unordered_set<PropertyId>& animated) {
    // The matching transition-property value: the last item for it.
    std::unordered_map<PropertyId, size_t> matching;
    for (size_t i = 0; i < after.transition_property.size(); i++) {
        const std::u32string& name = after.transition_property[i];
        if (name == U"none") continue;
        if (name == U"all") {
            for (PropertyId id = 0; id < property_count(); id++)
                if (interpolable(id)) matching[id] = i;
            continue;
        }
        for (PropertyId id : longhands_of(name)) matching[id] = i;
    }
    std::unordered_set<PropertyId> properties;
    for (const auto& [id, i] : matching) properties.insert(id);
    for (const Transition& t : state.running) properties.insert(t.property);
    for (const auto& [id, end] : state.completed) properties.insert(id);

    for (PropertyId id : properties) {
        if (animated.count(id)) continue;
        auto running = std::find_if(state.running.begin(), state.running.end(),
                                    [&](const Transition& t) { return t.property == id; });
        auto completed = state.completed.find(id);
        auto match = matching.find(id);
        double duration = 0, delay = 0;
        EasingFunction easing;
        if (match != matching.end()) {
            duration = std::max(0.0, at(after.transition_duration, match->second));
            delay = at(after.transition_delay, match->second);
            easing = at(after.transition_timing_function, match->second);
        }
        bool combined = match != matching.end() && duration + delay > 0;
        auto start = [&](std::shared_ptr<const ComputedStyle> from, std::shared_ptr<const ComputedStyle> ras,
                         double factor, double start_time, double length) {
            state.running.push_back({id, start_time, start_time + length, delay, easing, std::move(from),
                                     snapshot(id, after), std::move(ras), factor});
            events_.push_back({Type::TransitionRun, &element, std::u32string(property_name(id)), std::min(std::max(-delay, 0.0), length) / 1000});
        };
        // 1. A new one.
        if (running == state.running.end() && !property_equal(id, before, after) && transitionable(id, before, after) &&
            (completed == state.completed.end() || !property_equal(id, *completed->second, after)) && combined) {
            if (completed != state.completed.end()) state.completed.erase(completed);
            auto from = snapshot(id, before);
            start(from, from, 1, now_ + delay, duration);
            continue;
        }
        // 2.
        if (completed != state.completed.end() && !property_equal(id, *completed->second, after))
            state.completed.erase(completed);
        // 3.
        if (match == matching.end()) {
            if (running != state.running.end()) {
                cancel_transition(element, *running);
                state.running.erase(running);
            }
            state.completed.erase(id);
            continue;
        }
        // 4.
        if (running == state.running.end() || property_equal(id, *running->to, after)) continue;
        Transition old = *running;
        state.running.erase(running);
        cancel_transition(element, old);
        double length = old.end_time - old.start_time;
        double output = old.easing(length > 0 ? std::clamp((now_ - old.start_time) / length, 0.0, 1.0) : 1);
        auto current = std::make_shared<ComputedStyle>();
        blend_into(id, *old.from, *old.to, output, *current);
        // 4.1 and 4.2: cancelled, no more.
        if (property_equal(id, *current, after) || !transitionable(id, *old.to, after) || !combined ||
            !transitionable(id, *current, after))
            continue;
        if (property_equal(id, *old.reversing_adjusted_start, after)) {
            // 4.3: back the way it came, shortened.
            double factor = std::abs(std::clamp(output * old.shortening + (1 - old.shortening), 0.0, 1.0));
            double start_time = now_ + (delay >= 0 ? delay : factor * delay);
            start(current, old.to, factor, start_time, duration * factor);
            continue;
        }
        // 4.4.
        start(current, current, 1, now_ + delay, duration);
    }
}

// Their values now, over everything else, the before phase holding the
// start value; those done kept as completed.
void Animations::apply_transitions(dom::Element& element, State& state, ComputedStyle& style) {
    for (auto it = state.running.begin(); it != state.running.end();) {
        Transition& t = *it;
        double length = t.end_time - t.start_time;
        if (now_ >= t.start_time && !t.started) {
            t.started = true;
            events_.push_back({Type::TransitionStart, &element, std::u32string(property_name(t.property)), std::min(std::max(-t.delay, 0.0), length) / 1000});
        }
        if (now_ >= t.end_time) {
            events_.push_back({Type::TransitionEnd, &element, std::u32string(property_name(t.property)), length / 1000});
            copy_property(t.property, style, *t.to);
            state.completed[t.property] = t.to;
            it = state.running.erase(it);
            continue;
        }
        double progress = now_ < t.start_time ? 0 : (now_ - t.start_time) / length;
        blend_into(t.property, *t.from, *t.to, t.easing(progress), style);
        ++it;
    }
}

void Animations::cancel_transition(dom::Element& element, const Transition& t) {
    double length = t.end_time - t.start_time;
    events_.push_back({Type::TransitionCancel, &element, std::u32string(property_name(t.property)), std::clamp(now_ - t.start_time, 0.0, length) / 1000});
}

void Animations::cancel(dom::Element& element, State& state) {
    for (const Animation& a : state.animations)
        if (a.phase == Animation::Phase::Active)
            events_.push_back({Type::AnimationCancel, &element, a.name, std::max(0.0, a.hold.value_or(now_ - a.start_time)) / 1000});
    for (const Transition& t : state.running) cancel_transition(element, t);
}

void Animations::remove(dom::Element& element) {
    if (auto it = states_.find(&element); it != states_.end()) {
        cancel(element, it->second);
        states_.erase(it);
    }
    hidden_.erase(&element);
}

std::vector<dom::Element*> Animations::ticking() const {
    std::vector<dom::Element*> out;
    for (const auto& [element, state] : states_) {
        bool ticks = !state.running.empty();
        for (const Animation& a : state.animations) ticks = ticks || (!a.hold && a.phase != Animation::Phase::After);
        if (ticks) out.push_back(element);
    }
    return out;
}

}  // namespace css
