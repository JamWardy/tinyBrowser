#pragma once

// What the DOM's objects share with scripts: one wrapper each, and an
// EventTarget's listeners (DOM section 2.7).

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "js/value.h"

namespace js {
class Object;
}

namespace dom {

// Blink's ScriptWrappable: something a script can hold, through its one
// wrapper object.
class ScriptWrappable {
public:
    virtual ~ScriptWrappable() = default;
    js::Object* wrapper = nullptr;
    // Belongs to its wrapper, and goes with it, as events and URLs do;
    // nodes and the window's parts are kept elsewhere.
    bool owned_by_wrapper = false;
    // The script values it holds, for the collector.
    virtual void trace(js::Tracer&) {}
};

struct EventListener {
    std::u16string type;
    js::Value callback;  // a function, or an object with handleEvent
    bool capture = false, once = false, passive = false;
    bool removed = false;
    // An event handler (onclick and the like) is a listener that calls
    // whatever the handler is now.
    std::u16string handler;
};

class EventTarget : public ScriptWrappable {
public:
    std::vector<std::shared_ptr<EventListener>> listeners;
    // Event handlers by name ("onclick"): a function, or null.
    std::map<std::u16string, js::Value> handlers;
    // The DOM's "get the parent", for an event's path.
    virtual EventTarget* event_parent() { return nullptr; }
    void trace(js::Tracer& t) override {
        for (const auto& l : listeners) t.mark(l->callback);
        for (const auto& [name, h] : handlers) t.mark(h);
    }
};

}  // namespace dom
