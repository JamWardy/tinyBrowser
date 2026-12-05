#pragma once

// A document's scripts: its realm and Window, running its scripts as
// the HTML spec says, and the event loop they run in.

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>

#include "bindings/objects.h"
#include "html/tree_builder.h"
#include "images/image_element.h"
#include "net/http.h"

namespace bindings {

// What a page asks of the browser it's in.
class BrowserHooks {
public:
    virtual ~BrowserHooks() = default;
    // Loads a new document, the way following a link does.
    virtual void navigate(net::Request request, bool replace) = 0;
    // A same-document history entry: pushState, replaceState, a
    // fragment.
    virtual void add_history_entry(const net::Url& url, bool replace) = 0;
    virtual void history_go(int delta) = 0;
    virtual size_t history_length() = 0;
    // A task changed something: style, layout and paint again.
    virtual void rendering_needed() = 0;
    // An element's content box as laid out now, laying out first if
    // anything changed; none if it isn't rendered.
    virtual std::optional<paint::Rect> content_box(const dom::Element& element) = 0;
    // An element's border box in the viewport, and what's left of it
    // inside the boxes that clip it on its containing block chain below
    // `root` (all of them for none), edges included; none if it isn't
    // rendered, it's wholly clipped, or root isn't on that chain.
    struct ClippedBox {
        paint::Rect box;
        std::optional<paint::Rect> clipped;
    };
    virtual std::optional<ClippedBox> clipped_box(const dom::Element& element, const dom::Element* root) = 0;
    // An element's padding box in the viewport if it clips what's in it,
    // else its border box: an IntersectionObserver root's rectangle.
    virtual std::optional<paint::Rect> clip_rect(const dom::Element& element) = 0;
    virtual double viewport_width() = 0;
    virtual double viewport_height() = 0;
    virtual double scroll_y() = 0;
    virtual void scroll_to(double y) = 0;
    virtual void alert(const std::u16string& message) = 0;
    virtual bool confirm(const std::u16string& message) = 0;
    // What elements' methods do that the browser's own handling does:
    // focus, a click with its activation, submitting and resetting a
    // form, and showing a control's validation message.
    virtual void focus(dom::Element* element) = 0;
    // The first focusable element among an element's flat tree
    // descendants, preferring one with autofocus: its focus delegate.
    virtual dom::Element* focus_delegate(dom::Element& element) = 0;
    virtual void click(dom::Element& element) = 0;
    virtual void submit_form(forms::FormElement& form, dom::Element* submitter, bool from_submit_method) = 0;
    virtual void reset_form(forms::FormElement& form) = 0;
    virtual void report_validity(forms::Control& control) = 0;
    // Fetch, in the browser: throws net::NetworkError or net::CorsError.
    virtual net::Response fetch(const net::Request& request) = 0;
    // Blobs, kept in the browser by the ids the page makes.
    virtual void register_blob(const std::string& uuid, const std::string& type, const std::vector<BlobItem>& items) = 0;
    virtual void release_blob(const std::string& uuid) = 0;
    virtual std::string read_blob(const std::string& uuid) = 0;
    virtual void register_blob_url(const net::Url& url, const std::string& uuid) = 0;
    virtual void revoke_blob_url(const net::Url& url) = 0;
    // A copy of an origin's localStorage or sessionStorage area, read
    // from the browser the first time; each change is sent back.
    virtual storage::Area& storage_area(bool local, const std::string& origin) = 0;
    virtual void storage_put(bool local, const std::string& origin, const std::u16string& key, const std::u16string& value) = 0;
    virtual void storage_delete(bool local, const std::string& origin, const std::u16string& key) = 0;
    virtual void storage_clear(bool local, const std::string& origin) = 0;
};

class ScriptHost : public js::Host, public html::ParseHooks, public images::Loader {
public:
    explicit ScriptHost(BrowserHooks& hooks);
    ~ScriptHost() override;

    BrowserHooks& hooks;
    js::Realm* realm = nullptr;
    dom::Document* document = nullptr;
    Window window;
    Location location{this};
    History history{this};
    Navigator navigator;
    Crypto crypto;
    Storage local_storage, session_storage;
    // The current history entry's state, and each same-document entry's
    // by the browser's id for it.
    js::Value state = js::Value::null();
    std::map<int, js::Value> saved_states;
    std::u16string ready_state = u"loading";

    // Parses and runs the page: its scripts as they come, then the
    // deferred ones, DOMContentLoaded, and load as a task.
    std::unique_ptr<dom::Document> load(std::u32string input, net::Url url);

    // ---- The event loop ----
    void queue_task(std::function<void()> task);
    int set_timer(js::Value handler, double ms, std::vector<js::Value> args, bool repeat);
    void clear_timer(int id);
    void perform_microtask_checkpoint();
    // Done after a task the browser itself ran, such as a click's.
    void after_task();

    // Around script run from outside any other, such as an event
    // listener: once none is left running, HTML's "clean up after running
    // script" performs a microtask checkpoint.
    void enter_script() { script_depth_++; }
    void leave_script() {
        if (--script_depth_ == 0) perform_microtask_checkpoint();
    }

    // Runs a callback a script gave, reporting what it throws.
    void call_reporting(js::Value f, js::Value this_value, js::Args args);
    void report_exception(js::Value error);
    void console_print(const char* level, const std::vector<js::Value>& args);
    std::u16string inspect(js::Value v, int depth = 0);

    // A script element connected by a script, rather than the parser.
    void node_inserted(dom::Node& node);

    // js::Host
    void enqueue_job(js::Value job) override;
    js::ModuleRecord* load_module(const std::u16string& referrer_url, const std::u16string& specifier) override;
    void promise_rejected(js::Object* promise, bool handled) override;
    // html::ParseHooks
    void document_created(dom::Document& document) override;
    // images::Loader (bindings/images.cpp)
    void update_image_data(images::ImageElement& image) override;
    // loading="lazy": the rest of "update the image data", once the image
    // is near the viewport (HTML's lazy load resumption steps).
    void resume_lazy_load(images::ImageElement& image);
    // decode()'s promise, settled now in a task if nothing's pending.
    void wait_for_decode(images::ImageElement& image, js::ArrayObject* functions);
    void script_end_tag(dom::Element& script) override;

    // IntersectionObserver (bindings/intersection.cpp): those made, and
    // the update the rendering steps run after layout.
    std::vector<IntersectionObserver*> intersection_observers;
    bool intersection_task_queued = false;
    void update_intersection_observations();

private:
    struct PendingScript {
        dom::Element* element;
        bool module;
        std::u16string source;
        std::u16string url;
    };
    // The HTML spec's "prepare the script element" (4.12.1.1).
    void prepare_script(dom::Element& script, bool parser_inserted);
    void run_classic(const std::u16string& source, const std::u16string& url);
    void run_module_source(const std::u16string& source, const std::u16string& url);
    net::Request script_request(const net::Url& url, bool module, const std::optional<std::u32string>& crossorigin);
    std::optional<std::u16string> fetch_script(dom::Element& script, net::Url& url, bool module);
    void run_pending(PendingScript& s);
    void fetch_image(images::ImageElement& image, net::Url url);
    void settle_decodes(images::ImageElement& image);
    void drain_tasks();
    void schedule_drain();
    void finish_parsing();

    int roots_ = -1;
    std::shared_ptr<bool> alive_token_ = std::make_shared<bool>(true);
    int script_depth_ = 0;
    std::deque<js::Value> microtasks_;
    std::deque<std::function<void()>> tasks_;
    bool drain_scheduled_ = false;
    struct Timer {
        js::Value handler;
        std::vector<js::Value> args;
        double ms;
        bool repeat;
        int nesting;
    };
    std::map<int, Timer> timers_;
    int next_timer_ = 1;
    int timer_nesting_ = 0;
    std::vector<js::Object*> rejected_unhandled_;
    std::map<std::u16string, js::ModuleRecord*> modules_;
    // Each module's credentials mode, by URL, for fetching its imports.
    std::map<std::u16string, net::Credentials> module_credentials_;
    std::vector<PendingScript> deferred_;
    std::set<dom::Element*> started_scripts_;
    bool performing_checkpoint_ = false;
    // decode() promises waiting on their image's fetch, as their resolve
    // and reject functions.
    std::multimap<images::ImageElement*, js::ArrayObject*> decodes_;
};

ScriptHost* current_script_host();

}  // namespace bindings
