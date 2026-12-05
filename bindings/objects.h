#pragma once

// The objects behind the interfaces that aren't nodes.

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "bindings/support.h"
#include "forms/submit.h"
#include "storage/storage.h"
#include "net/http.h"
#include "net/url.h"

namespace bindings {

class ScriptHost;
class DataTransfer;
class BrowserHooks;

// An event (DOM 2.2), with the fields every event interface tinybrowser
// has needs; `info` says which interface it is.
class Event : public Owned {
public:
    const InterfaceInfo* info = nullptr;
    std::u16string type;
    dom::EventTarget* target = nullptr;
    dom::EventTarget* current_target = nullptr;
    dom::EventTarget* related_target = nullptr;
    std::vector<dom::EventTarget*> path;
    int phase = 0;
    bool bubbles = false, cancelable = false, composed = false;
    bool stop_propagation = false, stop_immediate = false, canceled = false;
    bool in_passive_listener = false, dispatching = false, trusted = false;
    double time_stamp = 0;
    // UI events.
    int32_t detail = 0;
    double client_x = 0, client_y = 0, screen_x = 0, screen_y = 0, page_x = 0, page_y = 0, offset_x = 0, offset_y = 0;
    int32_t button = 0, buttons = 0;
    bool ctrl = false, shift = false, alt = false, meta = false, repeat = false;
    std::u16string key, code, input_type;
    std::optional<std::u16string> data;
    std::u16string old_url, new_url;
    // Submit, popstate, custom and the rest.
    dom::Element* submitter = nullptr;
    FormData* form_data = nullptr;
    js::Value state = js::Value::null();
    js::Value detail_value = js::Value::null();
    js::Value promise, reason;
    DataTransfer* data_transfer = nullptr;  // a DragEvent's
    // An AnimationEvent's animationName or a TransitionEvent's
    // propertyName, and their elapsedTime and pseudoElement.
    std::u16string css_name, pseudo_element;
    double elapsed_time = 0;

    void trace(js::Tracer& t) override;
};

Event* make_event(const InterfaceInfo* info, const std::u16string& type, bool bubbles, bool cancelable);

// The DOM's event dispatch (2.9). What a click activates is the
// caller's: the activation target's behaviour, run as the spec's
// dispatch says around the listeners.
struct Activation {
    std::function<void(dom::Element&)> pre;       // legacy-pre-activation behaviour
    std::function<void(dom::Element&)> canceled;  // legacy-canceled-activation behaviour
    std::function<void(dom::Element&)> behaviour;  // activation behaviour
    dom::Element* target = nullptr;
};
bool dispatch(Event& event, dom::EventTarget& target, Activation* activation = nullptr);
// Fires a trusted event of a type at a target (DOM's "fire an event").
bool fire(const std::u16string& type, dom::EventTarget& target, bool bubbles = false, bool cancelable = false);

// The entries a form submits, after its formdata event.
std::vector<forms::Entry> form_entries(forms::FormElement& form, dom::Element* submitter);

// A live list of nodes: computed again each time it's read.
class NodeList : public Owned {
public:
    std::function<std::vector<dom::Node*>()> nodes;
    dom::Node* root = nullptr;
};

class HTMLCollection : public Owned {
public:
    std::function<std::vector<dom::Element*>()> elements;
    forms::SelectElement* select = nullptr;  // an options collection's
};

class DOMTokenList : public Owned {
public:
    dom::Element* element = nullptr;
    std::u32string attribute;
    std::vector<std::u16string> tokens() const;
    void write(const std::vector<std::u16string>& tokens);
};

class DOMStringMap : public Owned {
public:
    dom::Element* element = nullptr;
};

class ValidityState : public Owned {
public:
    forms::Control* control = nullptr;
};

class FormData : public Owned {
public:
    std::vector<std::pair<std::u16string, std::u16string>> entries;
};

class DOMException : public Owned {
public:
    std::u16string name, message;
};

// ---- The window and its parts ----

class Location : public dom::ScriptWrappable {
public:
    ScriptHost* script_host;
    explicit Location(ScriptHost* p) : script_host(p) {}
};

class History : public dom::ScriptWrappable {
public:
    ScriptHost* script_host;
    explicit History(ScriptHost* p) : script_host(p) {}
};

class Navigator : public dom::ScriptWrappable {};

// A Storage object: the page's view of a storage area, found the first
// time a script asks for it.
class Storage : public dom::ScriptWrappable {
public:
    storage::Area* area = nullptr;
    // Which area, for telling the browser of each change.
    bool local = true;
    std::string origin;
    ScriptHost* script_host = nullptr;
};
class Crypto : public dom::ScriptWrappable {};

class Window : public dom::EventTarget {
public:
    ScriptHost* script_host = nullptr;
    std::u16string name;
};

// ---- URL and fetch ----

class URLSearchParams : public Owned {
public:
    std::vector<std::pair<std::u16string, std::u16string>> list;
    class URL* url = nullptr;  // the URL whose query it is
    std::u16string serialise() const;
    void parse(const std::u16string& query);
    void update();  // into the URL's query
};

class URL : public Owned {
public:
    net::Url url;
    URLSearchParams* query = nullptr;
    js::Object* query_wrapper = nullptr;
    void trace(js::Tracer& t) override { t.mark(query_wrapper); }
};

class Headers : public Owned {
public:
    std::vector<std::pair<std::u16string, std::u16string>> list;  // names lowercased
    // Fetch's guard: which headers a script may change.
    enum class Guard { None, Request, RequestNoCors, Response, Immutable } guard = Guard::None;
    // Fetch's "append", with the guard's checks; method names the
    // operation, for its TypeError.
    void append(const std::u16string& name, const std::u16string& value, const char* method = "append");
    // Fetch's "validate" (5.2): throws if the header isn't one or this
    // is immutable; false if the guard leaves it out.
    bool validate(const std::string& name, const std::string& value, const char* method) const;
};

// What a blob is made of, as it's sent to the browser: bytes, or a
// range of a blob it holds already.
struct BlobRange {
    std::string uuid;
    uint64_t offset, length;
};
using BlobItem = std::variant<std::string, BlobRange>;

// A blob: its bytes are in the browser, under its id; this holds its
// size and type, and releases the bytes when it goes.
class Blob : public Owned {
public:
    BrowserHooks* hooks = nullptr;
    std::string uuid;
    uint64_t size = 0;
    std::u16string type;
    ~Blob() override;
};

class File : public Blob {
public:
    std::u16string name;
    double last_modified = 0;
};

// A list of files (File API section 5), each kept by its wrapper.
class FileList : public Owned {
public:
    std::vector<File*> files;
    void trace(js::Tracer& t) override;
};

// A file the browser read for the page, registered there as a blob.
struct ChosenFile {
    std::string uuid;
    std::u16string name, type;
    uint64_t size;
    double last_modified;
};
FileList* make_file_list(const std::vector<ChosenFile>& files);

// A drag's data store (HTML 6.11.2): its text items, by type, in order;
// whether it holds files, and once they're known (at a drop) their
// File objects; the effects its source allows; and the drag image.
struct DragDataStore {
    std::vector<std::pair<std::u16string, std::u16string>> items;
    bool has_files = false;
    FileList* files = nullptr;
    std::u16string effect_allowed = u"uninitialized";
    dom::Element* image = nullptr;
    double image_x = 0, image_y = 0;
};

// A view of a drag data store for one event, in the mode that event
// gives it (section 6.11.2).
class DataTransfer : public Owned {
public:
    enum class Mode { ReadWrite, ReadOnly, Protected };
    std::shared_ptr<DragDataStore> store = std::make_shared<DragDataStore>();
    Mode mode = Mode::ReadWrite;
    std::u16string drop_effect = u"none";
    FileList* empty_files = nullptr;
    void trace(js::Tracer& t) override;
};

// A rectangle given to script (Geometry 1).
class DOMRectReadOnly : public Owned {
public:
    paint::Rect rect{};
};

// An IntersectionObserver (Intersection Observer 2.2). It's kept by
// the script host while it observes anything, as each target's
// registration keeps it.
class IntersectionObserverEntry;
class IntersectionObserver : public Owned {
public:
    struct Margin {
        enum class Unit { Px, Percent } unit;
        double value;
    };
    // A target, and what the last update found for it.
    struct Registration {
        dom::Element* target;
        int previous_threshold_index = -1;
        bool previous_is_intersecting = false;
    };
    ScriptHost* host = nullptr;
    js::Value callback;
    dom::Node* root = nullptr;  // an element or document; none, the implicit root
    std::array<Margin, 4> root_margin{};  // top, right, bottom, left
    std::vector<double> thresholds;
    js::Object* thresholds_array = nullptr;
    std::vector<Registration> targets;
    std::vector<IntersectionObserverEntry*> queued;
    ~IntersectionObserver() override;
    void trace(js::Tracer& t) override;
};

class IntersectionObserverEntry : public Owned {
public:
    double time = 0;
    DOMRectReadOnly *root_bounds = nullptr, *bounding_client_rect = nullptr, *intersection_rect = nullptr;
    bool is_intersecting = false;
    double intersection_ratio = 0;
    dom::Element* target = nullptr;
    void trace(js::Tracer& t) override;
};

// A new blob of these parts, registered with the browser.
Blob* make_blob(std::vector<BlobItem> items, uint64_t size, std::u16string type, Blob* blob = nullptr);

class Response : public Owned {
public:
    std::u16string type = u"basic";
    int status = 0;
    std::u16string status_text, url;
    bool redirected = false, body_used = false;
    std::string body;
    Headers* headers = nullptr;
    js::Object* headers_wrapper = nullptr;
    void trace(js::Tracer& t) override { t.mark(headers_wrapper); }
};

}  // namespace bindings
