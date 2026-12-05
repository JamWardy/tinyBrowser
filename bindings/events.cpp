// Events (DOM section 2): Event objects, listeners, event handlers, and
// dispatch; and DOMException.

#include <chrono>

#include "bindings/animation.h"
#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "js/parser.h"

namespace bindings {

double high_res_now() {
    static auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

namespace {

js::Value target_value(dom::EventTarget* t) { return wrap_value(t, &kInfo_EventTarget); }

// addEventListener's options: a boolean (capture) or a dictionary.
void flatten_options(js::Value options, bool& capture, bool& once, bool& passive) {
    if (options.is_object()) {
        js::Object* o = options.as_object();
        capture = js::to_boolean(o->get(u"capture"));
        once = js::to_boolean(o->get(u"once"));
        passive = js::to_boolean(o->get(u"passive"));
    } else {
        capture = js::to_boolean(options);
    }
}

// An event handler's attribute, compiled into a function the first time
// it's needed (HTML 8.1.8.1, "getting the current value of the event
// handler").
js::Value compile_handler(dom::EventTarget& target, const std::u16string& name) {
    auto* element = dynamic_cast<dom::Element*>(&target);
    if (!element) return js::Value::null();
    auto body = element->attribute(to_dom(name));
    if (!body) return js::Value::null();
    std::u16string source = u"(function " + name + u"(event) {\n" + from_dom(*body) + u"\n})";
    try {
        auto program = js::parse_script(source, js::to_u16(element->document().url().serialise()));
        return js::run_script(std::shared_ptr<const js::Program>(program.release()));
    } catch (const js::SyntaxError& e) {
        std::printf("Uncaught SyntaxError: %s\n", e.what());
        return js::Value::null();
    } catch (const js::ThrowCompletion& e) {
        if (ScriptHost* p = current_script_host()) p->report_exception(e.value);
        return js::Value::null();
    }
}

// The listener an event handler stands behind, added the first time
// the handler's set.
void ensure_handler_listener(dom::EventTarget& target, const std::u16string& name, bool at_front) {
    for (const auto& l : target.listeners)
        if (l->handler == name && !l->removed) return;
    auto l = std::make_shared<dom::EventListener>();
    l->type = name.substr(2);
    l->handler = name;
    if (at_front) target.listeners.insert(target.listeners.begin(), l);
    else target.listeners.push_back(l);
}

// Handlers written as attributes in the page take part in dispatch even
// if no script ever read them.
void ensure_attribute_handlers(dom::EventTarget& target, const std::u16string& type) {
    auto* element = dynamic_cast<dom::Element*>(&target);
    if (!element) return;
    std::u16string name = u"on" + type;
    if (target.handlers.count(name) || !element->has_attribute(to_dom(name))) return;
    target.handlers[name] = compile_handler(target, name);
    ensure_handler_listener(target, name, true);
}

// Inner invoke (DOM 2.9): each listener for the type, capturing ones
// or the rest.
void invoke(Event& event, dom::EventTarget& target, bool capturing) {
    ensure_attribute_handlers(target, event.type);
    auto listeners = target.listeners;
    event.current_target = &target;
    for (const auto& l : listeners) {
        if (l->removed || l->type != event.type || l->capture != capturing) continue;
        if (l->once) {
            l->removed = true;
            std::erase(target.listeners, l);
        }
        js::Value this_value = target_value(&target);
        js::Value event_value = wrap_event(&event);
        ScriptHost* script_host = current_script_host();
        if (!l->handler.empty()) {
            // An event handler: called with the event; returning false
            // cancels the event.
            auto it = target.handlers.find(l->handler);
            if (it == target.handlers.end() || !js::is_callable(it->second)) continue;
            if (script_host) script_host->enter_script();
            try {
                js::Value r = js::call(it->second, this_value, js::Args(&event_value, 1));
                if (r.is_boolean() && !r.as_boolean() && event.cancelable) event.canceled = true;
            } catch (const js::ThrowCompletion& e) {
                if (script_host) script_host->report_exception(e.value);
            }
        } else {
            event.in_passive_listener = l->passive;
            js::Value callback = l->callback;
            if (script_host) script_host->enter_script();
            try {
                if (js::is_callable(callback)) {
                    js::call(callback, this_value, js::Args(&event_value, 1));
                } else if (callback.is_object()) {
                    js::Value handle = callback.as_object()->get(u"handleEvent");
                    if (!js::is_callable(handle)) js::throw_type_error("The listener's handleEvent is not a function");
                    js::call(handle, callback, js::Args(&event_value, 1));
                }
            } catch (const js::ThrowCompletion& e) {
                if (script_host) script_host->report_exception(e.value);
            }
            event.in_passive_listener = false;
        }
        if (script_host) script_host->leave_script();
        if (event.stop_immediate) return;
    }
}

}  // namespace

void Event::trace(js::Tracer& t) {
    t.mark(state);
    t.mark(detail_value);
    t.mark(promise);
    t.mark(reason);
    if (form_data && form_data->wrapper) t.mark(form_data->wrapper);
    if (data_transfer && data_transfer->wrapper) t.mark(data_transfer->wrapper);
}

Event* make_event(const InterfaceInfo* info, const std::u16string& type, bool bubbles, bool cancelable) {
    auto* e = new Event;
    e->info = info;
    e->type = type;
    e->bubbles = bubbles;
    e->cancelable = cancelable;
    e->time_stamp = high_res_now();
    return e;
}

js::Value wrap_event(Event* event) { return wrap(event, event->info ? event->info : &kInfo_Event); }

// Dispatch (DOM 2.9), with activation behaviour.
bool dispatch(Event& event, dom::EventTarget& target, Activation* activation) {
    // The wrapper keeps the event alive while it's dispatched.
    js::Value keep = wrap_event(&event);
    (void)keep;
    event.dispatching = true;
    event.target = &target;
    std::vector<dom::EventTarget*> path;
    for (dom::EventTarget* t = &target; t; t = t->event_parent()) path.push_back(t);
    event.path = path;
    if (activation && activation->target && activation->pre) activation->pre(*activation->target);
    // Capturing, from the top down to the target; then the target's
    // other listeners and, if it bubbles, back up.
    for (size_t i = path.size(); i-- > 0;) {
        event.phase = i == 0 ? 2 : 1;
        invoke(event, *path[i], true);
        if (event.stop_propagation) break;
    }
    for (size_t i = 0; i < path.size() && !event.stop_propagation; i++) {
        if (i > 0 && !event.bubbles) break;
        event.phase = i == 0 ? 2 : 3;
        invoke(event, *path[i], false);
    }
    event.phase = 0;
    event.current_target = nullptr;
    event.dispatching = false;
    event.stop_propagation = event.stop_immediate = false;
    if (activation && activation->target) {
        if (event.canceled) {
            if (activation->canceled) activation->canceled(*activation->target);
        } else if (activation->behaviour) {
            activation->behaviour(*activation->target);
        }
    }
    return !event.canceled;
}

bool fire(const std::u16string& type, dom::EventTarget& target, bool bubbles, bool cancelable) {
    Event* e = make_event(&kInfo_Event, type, bubbles, cancelable);
    e->trusted = true;
    return dispatch(*e, target);
}

js::Value get_event_handler(dom::EventTarget& target, const std::u16string& name) {
    auto it = target.handlers.find(name);
    if (it == target.handlers.end()) {
        js::Value compiled = compile_handler(target, name);
        if (compiled.is_null()) return compiled;
        target.handlers[name] = compiled;
        ensure_handler_listener(target, name, true);
        return compiled;
    }
    return it->second;
}

void set_event_handler(dom::EventTarget& target, const std::u16string& name, js::Value value) {
    if (!value.is_object()) value = js::Value::null();
    target.handlers[name] = value;
    if (!value.is_null()) ensure_handler_listener(target, name, false);
}

void throw_dom_exception(const std::u16string& name, const std::u16string& message) {
    auto* e = new DOMException;
    e->name = name;
    e->message = message;
    js::Value v = wrap(e, &kInfo_DOMException);
    // The stack, so it reports like other errors.
    std::u16string stack = name + u": " + message;
    for (const js::SourcePosition& p : js::current_stack())
        stack += u"\n    at " + p.url + u":" + js::number_to_string(p.line) + u":" + js::number_to_string(p.column);
    v.as_object()->define(js::PropertyKey(u"stack"), js::Value(js::make_string(stack)));
    throw js::ThrowCompletion{v};
}

// ---- EventTarget ----

dom::EventTarget* EventTarget_construct() {
    auto* t = new dom::EventTarget;
    t->owned_by_wrapper = true;
    return t;
}

void EventTarget_addEventListener(dom::EventTarget& self, std::u16string type, js::Value callback, js::Value options) {
    if (callback.is_nullish()) return;
    bool capture = false, once = false, passive = false;
    flatten_options(options, capture, once, passive);
    for (const auto& l : self.listeners)
        if (!l->removed && l->handler.empty() && l->type == type && l->capture == capture && js::same_value(l->callback, callback)) return;
    auto l = std::make_shared<dom::EventListener>();
    l->type = type;
    l->callback = callback;
    l->capture = capture;
    l->once = once;
    l->passive = passive;
    self.listeners.push_back(l);
}

void EventTarget_removeEventListener(dom::EventTarget& self, std::u16string type, js::Value callback, js::Value options) {
    bool capture = false, once = false, passive = false;
    flatten_options(options, capture, once, passive);
    for (auto it = self.listeners.begin(); it != self.listeners.end(); ++it) {
        auto& l = *it;
        if (l->handler.empty() && l->type == type && l->capture == capture && js::same_value(l->callback, callback)) {
            l->removed = true;
            self.listeners.erase(it);
            return;
        }
    }
}

bool EventTarget_dispatchEvent(dom::EventTarget& self, Event* event) {
    if (event->dispatching) throw_dom_exception(u"InvalidStateError", u"The event is already being dispatched.");
    event->trusted = false;
    event->canceled = false;
    return dispatch(*event, self);
}

// ---- Event and its interfaces ----

namespace {
template <typename Init>
Event* event_from(const InterfaceInfo* info, const std::u16string& type, const Init& init) {
    Event* e = make_event(info, type, init.bubbles, init.cancelable);
    e->composed = init.composed;
    return e;
}
}  // namespace

Event* Event_construct(std::u16string type, const dict::EventInit& init) { return event_from(&kInfo_Event, type, init); }
Event* AnimationEvent_construct(std::u16string type, const dict::AnimationEventInit& init) {
    Event* e = event_from(&kInfo_AnimationEvent, type, init);
    e->css_name = init.animationName;
    e->elapsed_time = init.elapsedTime;
    e->pseudo_element = init.pseudoElement;
    return e;
}
std::u16string AnimationEvent_get_animationName(Event& self) { return self.css_name; }
double AnimationEvent_get_elapsedTime(Event& self) { return self.elapsed_time; }
std::u16string AnimationEvent_get_pseudoElement(Event& self) { return self.pseudo_element; }

Event* TransitionEvent_construct(std::u16string type, const dict::TransitionEventInit& init) {
    Event* e = event_from(&kInfo_TransitionEvent, type, init);
    e->css_name = init.propertyName;
    e->elapsed_time = init.elapsedTime;
    e->pseudo_element = init.pseudoElement;
    return e;
}
std::u16string TransitionEvent_get_propertyName(Event& self) { return self.css_name; }
double TransitionEvent_get_elapsedTime(Event& self) { return self.elapsed_time; }
std::u16string TransitionEvent_get_pseudoElement(Event& self) { return self.pseudo_element; }

// Fired as Blink fires them: bubbling, not cancelable.
void fire_animation_event(const css::AnimationEvent& a) {
    using T = css::AnimationEvent::Type;
    static const char16_t* const names[] = {u"animationstart", u"animationiteration", u"animationend",
                                            u"animationcancel", u"transitionrun", u"transitionstart",
                                            u"transitionend", u"transitioncancel"};
    bool transition = a.type >= T::TransitionRun;
    Event* e = make_event(transition ? &kInfo_TransitionEvent : &kInfo_AnimationEvent, names[static_cast<int>(a.type)],
                          true, false);
    e->trusted = true;
    e->css_name = from_dom(a.name);
    e->elapsed_time = a.elapsed;
    dispatch(*e, *a.target);
}

Event* CustomEvent_construct(std::u16string type, const dict::CustomEventInit& init) {
    Event* e = event_from(&kInfo_CustomEvent, type, init);
    e->detail_value = init.detail;
    return e;
}
Event* SubmitEvent_construct(std::u16string type, const dict::SubmitEventInit& init) {
    Event* e = event_from(&kInfo_SubmitEvent, type, init);
    e->submitter = init.submitter;
    return e;
}
Event* PopStateEvent_construct(std::u16string type, const dict::PopStateEventInit& init) {
    Event* e = event_from(&kInfo_PopStateEvent, type, init);
    e->state = init.state;
    return e;
}
Event* UIEvent_construct(std::u16string type, const dict::UIEventInit& init) {
    Event* e = event_from(&kInfo_UIEvent, type, init);
    e->detail = init.detail;
    return e;
}
Event* MouseEvent_construct(std::u16string type, const dict::MouseEventInit& init) {
    Event* e = event_from(&kInfo_MouseEvent, type, init);
    e->detail = init.detail;
    e->screen_x = init.screenX;
    e->screen_y = init.screenY;
    e->client_x = e->page_x = init.clientX;
    e->client_y = e->page_y = init.clientY;
    e->button = init.button;
    e->buttons = init.buttons;
    e->ctrl = init.ctrlKey;
    e->shift = init.shiftKey;
    e->alt = init.altKey;
    e->meta = init.metaKey;
    e->related_target = init.relatedTarget;
    return e;
}
Event* KeyboardEvent_construct(std::u16string type, const dict::KeyboardEventInit& init) {
    Event* e = event_from(&kInfo_KeyboardEvent, type, init);
    e->key = init.key;
    e->code = init.code;
    e->repeat = init.repeat;
    e->ctrl = init.ctrlKey;
    e->shift = init.shiftKey;
    e->alt = init.altKey;
    e->meta = init.metaKey;
    return e;
}
Event* FocusEvent_construct(std::u16string type, const dict::FocusEventInit& init) {
    Event* e = event_from(&kInfo_FocusEvent, type, init);
    e->related_target = init.relatedTarget;
    return e;
}
Event* InputEvent_construct(std::u16string type, const dict::InputEventInit& init) {
    Event* e = event_from(&kInfo_InputEvent, type, init);
    e->data = init.data;
    e->input_type = init.inputType;
    return e;
}

std::u16string Event_get_type(Event& self) { return self.type; }
dom::EventTarget* Event_get_target(Event& self) { return self.target; }
dom::EventTarget* Event_get_srcElement(Event& self) { return self.target; }
dom::EventTarget* Event_get_currentTarget(Event& self) { return self.current_target; }
std::vector<dom::EventTarget*> Event_composedPath(Event& self) { return self.dispatching ? self.path : std::vector<dom::EventTarget*>{}; }
int32_t Event_get_eventPhase(Event& self) { return self.phase; }
void Event_stopPropagation(Event& self) { self.stop_propagation = true; }
bool Event_get_cancelBubble(Event& self) { return self.stop_propagation; }
void Event_set_cancelBubble(Event& self, bool value) {
    if (value) self.stop_propagation = true;
}
void Event_stopImmediatePropagation(Event& self) { self.stop_propagation = self.stop_immediate = true; }
bool Event_get_bubbles(Event& self) { return self.bubbles; }
bool Event_get_cancelable(Event& self) { return self.cancelable; }
bool Event_get_returnValue(Event& self) { return !self.canceled; }
void Event_set_returnValue(Event& self, bool value) {
    if (!value && self.cancelable && !self.in_passive_listener) self.canceled = true;
}
void Event_preventDefault(Event& self) {
    if (self.cancelable && !self.in_passive_listener) self.canceled = true;
}
bool Event_get_defaultPrevented(Event& self) { return self.canceled; }
bool Event_get_composed(Event& self) { return self.composed; }
bool Event_get_isTrusted(Event& self) { return self.trusted; }
double Event_get_timeStamp(Event& self) { return self.time_stamp; }
js::Value CustomEvent_get_detail(Event& self) { return self.detail_value; }
dom::Element* SubmitEvent_get_submitter(Event& self) { return self.submitter; }
FormData* FormDataEvent_get_formData(Event& self) { return self.form_data; }
js::Value PopStateEvent_get_state(Event& self) { return self.state; }
std::u16string HashChangeEvent_get_oldURL(Event& self) { return self.old_url; }
std::u16string HashChangeEvent_get_newURL(Event& self) { return self.new_url; }
js::Value PromiseRejectionEvent_get_promise(Event& self) { return self.promise; }
js::Value PromiseRejectionEvent_get_reason(Event& self) { return self.reason; }
Window* UIEvent_get_view(Event&) { return current_script_host() ? &current_script_host()->window : nullptr; }
int32_t UIEvent_get_detail(Event& self) { return self.detail; }
double MouseEvent_get_screenX(Event& self) { return self.screen_x; }
double MouseEvent_get_screenY(Event& self) { return self.screen_y; }
double MouseEvent_get_clientX(Event& self) { return self.client_x; }
double MouseEvent_get_clientY(Event& self) { return self.client_y; }
double MouseEvent_get_pageX(Event& self) { return self.page_x; }
double MouseEvent_get_pageY(Event& self) { return self.page_y; }
double MouseEvent_get_x(Event& self) { return self.client_x; }
double MouseEvent_get_y(Event& self) { return self.client_y; }
double MouseEvent_get_offsetX(Event& self) { return self.offset_x; }
double MouseEvent_get_offsetY(Event& self) { return self.offset_y; }
bool MouseEvent_get_ctrlKey(Event& self) { return self.ctrl; }
bool MouseEvent_get_shiftKey(Event& self) { return self.shift; }
bool MouseEvent_get_altKey(Event& self) { return self.alt; }
bool MouseEvent_get_metaKey(Event& self) { return self.meta; }
int32_t MouseEvent_get_button(Event& self) { return self.button; }
int32_t MouseEvent_get_buttons(Event& self) { return self.buttons; }
dom::EventTarget* MouseEvent_get_relatedTarget(Event& self) { return self.related_target; }
namespace {
bool modifier(Event& e, const std::u16string& key) {
    if (key == u"Control") return e.ctrl;
    if (key == u"Shift") return e.shift;
    if (key == u"Alt") return e.alt;
    if (key == u"Meta") return e.meta;
    return false;
}
}  // namespace
bool MouseEvent_getModifierState(Event& self, std::u16string key) { return modifier(self, key); }
std::u16string KeyboardEvent_get_key(Event& self) { return self.key; }
std::u16string KeyboardEvent_get_code(Event& self) { return self.code; }
uint32_t KeyboardEvent_get_location(Event&) { return 0; }
bool KeyboardEvent_get_ctrlKey(Event& self) { return self.ctrl; }
bool KeyboardEvent_get_shiftKey(Event& self) { return self.shift; }
bool KeyboardEvent_get_altKey(Event& self) { return self.alt; }
bool KeyboardEvent_get_metaKey(Event& self) { return self.meta; }
bool KeyboardEvent_get_repeat(Event& self) { return self.repeat; }
bool KeyboardEvent_get_isComposing(Event&) { return false; }
bool KeyboardEvent_getModifierState(Event& self, std::u16string key) { return modifier(self, key); }
dom::EventTarget* FocusEvent_get_relatedTarget(Event& self) { return self.related_target; }
std::optional<std::u16string> InputEvent_get_data(Event& self) { return self.data; }
bool InputEvent_get_isComposing(Event&) { return false; }
std::u16string InputEvent_get_inputType(Event& self) { return self.input_type; }

// ---- DOMException ----

DOMException* DOMException_construct(std::u16string message, std::u16string name) {
    auto* e = new DOMException;
    e->message = message;
    e->name = name;
    return e;
}
std::u16string DOMException_get_name(DOMException& self) { return self.name; }
std::u16string DOMException_get_message(DOMException& self) { return self.message; }
int32_t DOMException_get_code(DOMException& self) {
    static const std::pair<const char16_t*, int> codes[] = {
        {u"IndexSizeError", 1},        {u"HierarchyRequestError", 3}, {u"WrongDocumentError", 4},
        {u"InvalidCharacterError", 5}, {u"NotFoundError", 8},         {u"NotSupportedError", 9},
        {u"InvalidStateError", 11},    {u"SyntaxError", 12},          {u"InvalidModificationError", 13},
        {u"NamespaceError", 14},       {u"InvalidAccessError", 15},   {u"TypeMismatchError", 17},
        {u"SecurityError", 18},        {u"NetworkError", 19},         {u"AbortError", 20},
        {u"TimeoutError", 23},         {u"DataCloneError", 25}};
    for (auto [n, c] : codes)
        if (self.name == n) return c;
    return 0;
}

}  // namespace bindings
