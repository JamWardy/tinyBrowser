#include "bindings/script_host.h"

#include <cmath>
#include <cstdio>

#include "build/bindings/impl.h"
#include "util/utf8.h"
#include "js/parser.h"
#include "net/fetch.h"
#include "platform/platform.h"

namespace bindings {

namespace {

ScriptHost* g_script_host = nullptr;

std::u16string lowered(std::u16string s) {
    for (char16_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

std::u16string trim(const std::u16string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r' || s[a] == '\f')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r' || s[b - 1] == '\f')) b--;
    return s.substr(a, b - a);
}

std::u16string text_content(const dom::Node& node) {
    std::u16string out;
    for (const dom::Node* c : node.children())
        if (c->type() == dom::Node::Type::Text) out += from_dom(static_cast<const dom::Text*>(c)->data);
    return out;
}

}  // namespace

ScriptHost* current_script_host() { return g_script_host; }

ScriptHost::ScriptHost(BrowserHooks& h) : hooks(h) {
    g_script_host = this;
    window.script_host = this;
    js::set_host(this);
    realm = js::create_realm([this](js::Realm*) -> js::Object* {
        // The global object, its prototype set once Window.prototype
        // exists.
        auto* global = js::heap().make<Wrapper>(nullptr, &window, &kInfo_Window);
        window.wrapper = global;
        return global;
    });
    install_interfaces(realm, realm->global_object);
    roots_ = js::heap().add_roots([this](js::Tracer& t) {
        t.mark(realm);
        t.mark(state);
        for (const auto& [id, s] : saved_states) t.mark(s);
        for (const auto& m : microtasks_) t.mark(m);
        for (const auto& [id, timer] : timers_) {
            t.mark(timer.handler);
            for (const auto& a : timer.args) t.mark(a);
        }
        for (js::Object* p : rejected_unhandled_) t.mark(p);
        for (auto& [url, m] : modules_) t.mark(m);
        for (auto& [image, functions] : decodes_) t.mark(functions);
        // An observer observing anything is kept, as its targets are.
        for (IntersectionObserver* o : intersection_observers)
            if (!o->targets.empty()) t.mark(o->wrapper);
        window.trace(t);
        trace_bindings(t);
    });
}

ScriptHost::~ScriptHost() {
    *alive_token_ = false;
    static_cast<Wrapper*>(window.wrapper)->impl = nullptr;
    js::heap().remove_roots(roots_);
    clear_pins();
    if (g_script_host == this) g_script_host = nullptr;
}

// ---- Loading ----

void ScriptHost::document_created(dom::Document& d) {
    document = &d;
    d.window = &window;
    d.image_loader = this;
}

std::unique_ptr<dom::Document> ScriptHost::load(std::u32string input, net::Url url) {
    std::unique_ptr<dom::Document> doc = html::parse(std::move(input), std::move(url), this);
    forms::prepare(*doc);
    finish_parsing();
    return doc;
}

// The end (13.2.7): the deferred scripts, DOMContentLoaded, then load.
void ScriptHost::finish_parsing() {
    ready_state = u"interactive";
    for (size_t i = 0; i < deferred_.size(); i++) run_pending(deferred_[i]);
    deferred_.clear();
    fire(u"DOMContentLoaded", *document, true);
    perform_microtask_checkpoint();
    auto token = alive_token_;
    queue_task([this, token] {
        if (!*token) return;
        ready_state = u"complete";
        Event* e = make_event(&kInfo_Event, u"load", false, false);
        e->trusted = true;
        // load is fired at the window, its target the document.
        dispatch(*e, window);
    });
}

// A script's request (HTML 4.12.1.1): CORS for a module or with a
// crossorigin attribute, whose use-credentials means include; no-cors,
// with credentials, otherwise.
net::Request ScriptHost::script_request(const net::Url& url, bool module, const std::optional<std::u32string>& crossorigin) {
    net::Request request;
    request.url = url;
    request.origin = net::serialise_origin(document->url());
    request.destination = net::Destination::Script;
    request.mode = module || crossorigin ? net::Mode::Cors : net::Mode::NoCors;
    request.credentials = !module && !crossorigin ? net::Credentials::Include
                          : crossorigin && lowered(from_dom(*crossorigin)) == u"use-credentials"
                              ? net::Credentials::Include
                              : net::Credentials::SameOrigin;
    return request;
}

std::optional<std::u16string> ScriptHost::fetch_script(dom::Element& script, net::Url& url, bool module) {
    auto src = script.attribute(U"src");
    auto parsed = net::parse_url(*src, &document->url());
    if (!parsed) return std::nullopt;
    url = *parsed;
    net::Request request = script_request(url, module, script.attribute(U"crossorigin"));
    if (module) module_credentials_[js::to_u16(url.serialise())] = request.credentials;
    try {
        net::Response r = hooks.fetch(request);
        if (r.status < 200 || r.status > 299) {
            std::fprintf(stderr, "GET %s %d\n", url.serialise().c_str(), r.status);
            fire(u"error", script);
            return std::nullopt;
        }
        return utf8_decode(r.body);
    } catch (const net::CorsError& e) {
        std::printf("%s\n", e.what());
        std::fflush(stdout);
        fire(u"error", script);
        return std::nullopt;
    } catch (const net::NetworkError& e) {
        std::fprintf(stderr, "Failed to load %s: %s\n", url.serialise().c_str(), e.what());
        fire(u"error", script);
        return std::nullopt;
    }
}

void ScriptHost::script_end_tag(dom::Element& script) { prepare_script(script, true); }

void ScriptHost::node_inserted(dom::Node& node) {
    std::vector<dom::Node*> stack{&node};
    while (!stack.empty()) {
        dom::Node* n = stack.back();
        stack.pop_back();
        if (dom::Element* e = n->as_element(); e && e->is_html(U"script")) prepare_script(*e, false);
        for (dom::Node* c : n->children()) stack.push_back(c);
    }
}

void ScriptHost::prepare_script(dom::Element& script, bool parser_inserted) {
    if (started_scripts_.count(&script) || !script.is_connected()) return;
    std::u16string type = lowered(trim(from_dom(script.attribute(U"type").value_or(U""))));
    bool module = type == u"module";
    bool classic = type.empty() || type == u"text/javascript" || type == u"application/javascript" ||
                   type == u"text/ecmascript" || type == u"application/ecmascript" || type == u"text/jscript";
    if (!module && !classic) return;
    bool has_src = script.has_attribute(U"src");
    if (!has_src && text_content(script).empty()) return;
    started_scripts_.insert(&script);
    if (classic && script.has_attribute(U"nomodule")) return;
    bool is_async = script.has_attribute(U"async") || (!parser_inserted && !script.has_attribute(U"defer"));
    bool is_defer = script.has_attribute(U"defer") || module;

    PendingScript pending{&script, module, u"", u""};
    if (has_src) {
        net::Url url;
        auto source = fetch_script(script, url, module);
        if (!source) return;
        pending.source = *source;
        pending.url = js::to_u16(url.serialise());
    } else {
        pending.source = text_content(script);
        pending.url = js::to_u16(document->url().serialise());
        // An inline module's imports are fetched with its credentials.
        if (module)
            module_credentials_[pending.url] =
                script_request(document->url(), true, script.attribute(U"crossorigin")).credentials;
    }
    // A parser-inserted classic script runs now, with the parser waiting;
    // deferred and module ones once parsing ends; the rest as tasks.
    if (parser_inserted && !is_async && is_defer && ready_state == u"loading" && (has_src || module)) {
        deferred_.push_back(pending);
        return;
    }
    if (parser_inserted && !is_async && !is_defer) {
        run_pending(pending);
        return;
    }
    if (module && parser_inserted && !is_async && ready_state == u"loading") {
        deferred_.push_back(pending);
        return;
    }
    auto token = alive_token_;
    queue_task([this, pending, token]() mutable {
        if (*token) run_pending(pending);
    });
}

void ScriptHost::run_pending(PendingScript& s) {
    if (s.module) run_module_source(s.source, s.url);
    else run_classic(s.source, s.url);
}

void ScriptHost::run_classic(const std::u16string& source, const std::u16string& url) {
    std::shared_ptr<const js::Program> program;
    try {
        program = js::parse_script(source, url);
    } catch (const js::SyntaxError& e) {
        std::printf("Uncaught SyntaxError: %s\n    at %s:%d:%d\n", e.what(), js::to_utf8(url).c_str(), e.line, e.column);
        std::fflush(stdout);
        return;
    }
    script_depth_++;
    try {
        js::run_script(program);
    } catch (const js::ThrowCompletion& e) {
        report_exception(e.value);
    }
    script_depth_--;
    if (script_depth_ == 0) perform_microtask_checkpoint();
}

void ScriptHost::run_module_source(const std::u16string& source, const std::u16string& url) {
    std::shared_ptr<const js::Program> program;
    try {
        program = js::parse_module(source, url);
    } catch (const js::SyntaxError& e) {
        std::printf("Uncaught SyntaxError: %s\n    at %s:%d:%d\n", e.what(), js::to_utf8(url).c_str(), e.line, e.column);
        std::fflush(stdout);
        return;
    }
    js::ModuleRecord* m = js::make_module(program);
    // An inline module is keyed by its document; an external one by URL.
    if (!modules_.count(url)) modules_[url] = m;
    script_depth_++;
    js::Value promise = js::run_module(m);
    script_depth_--;
    // Errors in evaluating it are reported when its promise rejects.
    js::NativeFunction* on_error = js::make_function(u"", 1, [](js::NativeFunction&, js::Value, js::Args a, js::Object*) -> js::Value {
        if (ScriptHost* p = current_script_host()) p->report_exception(js::arg(a, 0));
        return js::Value();
    });
    js::perform_promise_then(promise.as_object(), js::Value(), js::Value(on_error), nullptr);
    if (script_depth_ == 0) perform_microtask_checkpoint();
}

js::ModuleRecord* ScriptHost::load_module(const std::u16string& referrer_url, const std::u16string& specifier) {
    // Resolving a module specifier (HTML 8.1.5.3): a URL, or a path
    // starting /, ./ or ../, relative to the referrer.
    bool relative = specifier.starts_with(u"/") || specifier.starts_with(u"./") || specifier.starts_with(u"../");
    auto base = net::parse_url(to_dom(referrer_url));
    std::optional<net::Url> url = relative && base ? net::parse_url(to_dom(specifier), &*base) : net::parse_url(to_dom(specifier));
    if (!url)
        js::throw_type_error("Failed to resolve module specifier \"" + js::to_utf8(specifier) +
                             "\". Relative references must start with either \"/\", \"./\", or \"../\".");
    std::u16string key = js::to_u16(url->serialise());
    if (auto it = modules_.find(key); it != modules_.end()) return it->second;
    // An import is fetched as its importer was (HTML's descendant
    // script fetch options).
    net::Request request = script_request(*url, true, std::nullopt);
    if (auto it = module_credentials_.find(referrer_url); it != module_credentials_.end())
        request.credentials = it->second;
    module_credentials_[key] = request.credentials;
    net::Response r;
    try {
        r = hooks.fetch(request);
    } catch (const net::NetworkError& e) {
        if (dynamic_cast<const net::CorsError*>(&e)) {
            std::printf("%s\n", e.what());
            std::fflush(stdout);
        }
        js::throw_type_error("Failed to fetch dynamically imported module: " + url->serialise());
    }
    if (r.status < 200 || r.status > 299) js::throw_type_error("Failed to fetch dynamically imported module: " + url->serialise());
    std::u16string source = utf8_decode(r.body);
    std::shared_ptr<const js::Program> program;
    try {
        program = js::parse_module(source, key);
    } catch (const js::SyntaxError& e) {
        js::throw_syntax_error(std::string(e.what()) + " (" + url->serialise() + ":" + std::to_string(e.line) + ")");
    }
    js::ModuleRecord* m = js::make_module(program);
    modules_[key] = m;
    return m;
}

// ---- The event loop (HTML 8.1.7.3) ----

void ScriptHost::queue_task(std::function<void()> task) {
    tasks_.push_back(std::move(task));
    schedule_drain();
}

void ScriptHost::schedule_drain() {
    if (drain_scheduled_) return;
    drain_scheduled_ = true;
    auto token = alive_token_;
    platform::schedule(0, [this, token] {
        if (!*token) return;
        drain_scheduled_ = false;
        drain_tasks();
    });
}

// One task, then its microtasks and a rendering update; the rest later,
// so input can come between them.
void ScriptHost::drain_tasks() {
    if (tasks_.empty()) return;
    std::function<void()> task = std::move(tasks_.front());
    tasks_.pop_front();
    auto token = alive_token_;
    task();
    if (!*token) return;
    after_task();
    if (!tasks_.empty()) schedule_drain();
}

void ScriptHost::after_task() {
    perform_microtask_checkpoint();
    hooks.rendering_needed();
    if (js::heap().wants_collection()) js::heap().collect();
}

void ScriptHost::enqueue_job(js::Value job) { microtasks_.push_back(job); }

void ScriptHost::perform_microtask_checkpoint() {
    if (performing_checkpoint_) return;
    performing_checkpoint_ = true;
    while (!microtasks_.empty()) {
        js::Value job = microtasks_.front();
        microtasks_.pop_front();
        call_reporting(job, js::Value(), {});
    }
    performing_checkpoint_ = false;
    // Rejections still unhandled are reported, as Chrome does.
    std::vector<js::Object*> rejected = std::move(rejected_unhandled_);
    rejected_unhandled_.clear();
    for (js::Object* p : rejected) {
        auto* promise = static_cast<js::PromiseObject*>(p);
        if (promise->handled) continue;
        js::Value reason = promise->result;
        if (reason.is_object() && reason.as_object()->kind() == js::ObjectKind::Error)
            std::printf("Uncaught (in promise) %s\n", js::to_utf8(js::to_u16string(reason.as_object()->get(u"stack"))).c_str());
        else
            std::printf("Uncaught (in promise) %s\n", js::to_utf8(inspect(reason)).c_str());
        std::fflush(stdout);
    }
}

void ScriptHost::promise_rejected(js::Object* promise, bool handled) {
    if (!handled) rejected_unhandled_.push_back(promise);
}

int ScriptHost::set_timer(js::Value handler, double ms, std::vector<js::Value> args, bool repeat) {
    int id = next_timer_++;
    if (!std::isfinite(ms) || ms < 0) ms = 0;
    int nesting = timer_nesting_ + 1;
    if (nesting > 5 && ms < 4) ms = 4;
    timers_[id] = {handler, std::move(args), ms, repeat, nesting};
    auto token = alive_token_;
    auto schedule_timer = std::make_shared<std::function<void(double)>>();
    *schedule_timer = [this, id, token, schedule_timer](double delay) {
        platform::schedule(delay / 1000, [this, id, token, schedule_timer] {
            if (!*token) return;
            queue_task([this, id, token, schedule_timer] {
                if (!*token) return;
                auto it = timers_.find(id);
                if (it == timers_.end()) return;
                Timer timer = it->second;
                timer_nesting_ = timer.nesting;
                if (js::is_callable(timer.handler)) {
                    call_reporting(timer.handler, js::Value(window.wrapper), timer.args);
                } else {
                    run_classic(js::to_u16string(timer.handler), js::to_u16(document->url().serialise()));
                }
                timer_nesting_ = 0;
                if (!*token) return;
                if (timer.repeat && timers_.count(id)) (*schedule_timer)(std::max(timer.ms, timer.nesting > 5 ? 4.0 : 0.0));
                else timers_.erase(id);
            });
        });
    };
    (*schedule_timer)(ms);
    return id;
}

void ScriptHost::clear_timer(int id) { timers_.erase(id); }

// ---- Errors and the console ----

void ScriptHost::call_reporting(js::Value f, js::Value this_value, js::Args args) {
    script_depth_++;
    try {
        js::call(f, this_value, args);
    } catch (const js::ThrowCompletion& e) {
        report_exception(e.value);
    }
    script_depth_--;
}

void ScriptHost::report_exception(js::Value error) {
    std::u16string text;
    if (error.is_object() && error.as_object()->kind() == js::ObjectKind::Error) {
        js::Value stack = error.as_object()->get(u"stack");
        text = stack.is_string() ? stack.as_string()->text : inspect(error);
    } else {
        text = inspect(error);
    }
    std::printf("Uncaught %s\n", js::to_utf8(text).c_str());
    std::fflush(stdout);
}

std::u16string ScriptHost::inspect(js::Value v, int depth) {
    try {
        if (v.is_string()) return depth ? u"'" + v.as_string()->text + u"'" : v.as_string()->text;
        if (v.is_symbol()) return u"Symbol(" + v.as_symbol()->description.value_or(u"") + u")";
        if (!v.is_object()) return js::to_u16string(v);
        js::Object* o = v.as_object();
        if (o->is_callable()) {
            js::Value name = o->get(u"name");
            return u"ƒ " + (name.is_string() ? name.as_string()->text : u"") + u"()";
        }
        if (o->kind() == js::ObjectKind::Error) return js::to_u16string(o->get(u"stack"));
        if (auto* w = dynamic_cast<Wrapper*>(o)) {
            if (auto* e = dynamic_cast<dom::Element*>(w->impl)) {
                std::u16string out = u"<" + from_dom(e->local_name());
                for (const auto& a : e->attributes()) out += u" " + from_dom(a.local_name) + u"=\"" + from_dom(a.value) + u"\"";
                return out + u">";
            }
            return std::u16string(w->info->name) + u" {}";
        }
        if (depth > 1) return js::is_array(v) ? u"Array" : u"{…}";
        bool array = js::is_array(v);
        std::u16string out = array ? u"[" : u"{";
        bool first = true;
        int count = 0;
        for (const auto& key : o->own_property_keys()) {
            if (key.is_symbol()) continue;
            auto d = o->get_own_property(key);
            if (!d || !d->enumerable.value_or(false)) continue;
            if (++count > 100) {
                out += u", …";
                break;
            }
            if (!first) out += u", ";
            first = false;
            if (!array) out += key.string + u": ";
            out += d->is_accessor() ? u"(...)" : inspect(o->get(key), depth + 1);
        }
        return out + (array ? u"]" : u"}");
    } catch (const js::ThrowCompletion&) {
        return u"?";
    }
}

void ScriptHost::console_print(const char* level, const std::vector<js::Value>& args) {
    std::u16string line;
    size_t start = 0;
    // A format string's %s, %d, %i, %f, %o, %O and %c.
    if (!args.empty() && args[0].is_string()) {
        const std::u16string& f = args[0].as_string()->text;
        size_t next = 1;
        for (size_t i = 0; i < f.size(); i++) {
            if (f[i] == '%' && i + 1 < f.size()) {
                char16_t c = f[i + 1];
                if (c == '%') {
                    line += u'%';
                    i++;
                    continue;
                }
                if (std::u16string(u"sdifoOc").find(c) != std::u16string::npos && next < args.size()) {
                    js::Value a = args[next++];
                    if (c == 's') line += a.is_string() ? a.as_string()->text : inspect(a, 1);
                    else if (c == 'd' || c == 'i') line += js::number_to_string(std::trunc(js::to_number(a)));
                    else if (c == 'f') line += js::number_to_string(js::to_number(a));
                    else if (c == 'o' || c == 'O') line += inspect(a, 1);
                    i++;
                    continue;
                }
            }
            line += f[i];
        }
        start = next;
    }
    for (size_t i = start; i < args.size(); i++) {
        if (!line.empty() || i > 0) line += u" ";
        line += inspect(args[i]);
    }
    std::string prefix = std::string(level) == "log" || std::string(level) == "info" || std::string(level) == "debug" ? "" : std::string(level) == "warn" ? "Warning: " : "Error: ";
    std::printf("%s%s\n", prefix.c_str(), js::to_utf8(line).c_str());
    std::fflush(stdout);
}

}  // namespace bindings
