// IntersectionObserver (Intersection Observer, W3C), and the
// DOMRectReadOnly its entries hold (Geometry 1).

#include <algorithm>
#include <cmath>

#include "bindings/script_host.h"
#include "build/bindings/impl.h"

namespace bindings {

namespace {

using Margin = IntersectionObserver::Margin;

// "Parse a margin", with Blink's errors: up to four absolute lengths,
// floored to whole pixels as Blink does, or percentages.
std::array<Margin, 4> parse_margin(const std::u16string& text) {
    auto fail = [](const char16_t* message) { throw_dom_exception(u"SyntaxError", message); };
    std::vector<Margin> values;
    size_t i = 0;
    auto space = [&](char16_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; };
    while (true) {
        while (i < text.size() && space(text[i])) i++;
        if (i == text.size()) break;
        size_t end = i;
        while (end < text.size() && !space(text[end])) end++;
        std::string token(text.begin() + i, text.begin() + end);
        i = end;
        if (values.size() == 4) fail(u"Extra text found at the end of rootMargin.");
        char* rest = nullptr;
        double v = std::strtod(token.c_str(), &rest);
        std::string unit = rest;
        std::transform(unit.begin(), unit.end(), unit.begin(), [](unsigned char c) { return std::tolower(c); });
        static const std::pair<const char*, double> kAbsolute[] = {
            {"px", 1}, {"cm", 96 / 2.54}, {"mm", 96 / 25.4}, {"q", 96 / 101.6}, {"in", 96}, {"pt", 96.0 / 72}, {"pc", 16}};
        if (rest == token.c_str() || !std::isfinite(v)) fail(u"rootMargin must be specified in absolute length units or percent.");
        if (unit == "%") {
            values.push_back({Margin::Unit::Percent, v});
            continue;
        }
        auto u = std::find_if(std::begin(kAbsolute), std::end(kAbsolute), [&](const auto& a) { return unit == a.first; });
        if (u == std::end(kAbsolute)) fail(u"rootMargin must be specified in absolute length units or percent.");
        values.push_back({Margin::Unit::Px, std::floor(v * u->second)});
    }
    if (values.empty()) values.push_back({Margin::Unit::Px, 0});
    // As margin's: top, then right, bottom and left from those given.
    if (values.size() == 1) values.push_back(values[0]);
    if (values.size() == 2) values.push_back(values[0]);
    if (values.size() == 3) values.push_back(values[1]);
    return {values[0], values[1], values[2], values[3]};
}

DOMRectReadOnly* make_rect(paint::Rect r) {
    auto* rect = new DOMRectReadOnly;
    rect->rect = r;
    wrap(rect, &kInfo_DOMRectReadOnly);
    return rect;
}

std::optional<paint::Rect> intersect(paint::Rect a, paint::Rect b) {
    double left = std::max(a.x, b.x), top = std::max(a.y, b.y);
    double right = std::min(a.x + a.width, b.x + b.width), bottom = std::min(a.y + a.height, b.y + b.height);
    // Edge-adjacent rectangles intersect, with no area.
    if (right < left || bottom < top) return std::nullopt;
    return paint::Rect{left, top, right - left, bottom - top};
}

// "Notify intersection observers", queued once for all of them.
void queue_notify(ScriptHost& host) {
    if (host.intersection_task_queued) return;
    host.intersection_task_queued = true;
    host.queue_task([&host] {
        host.intersection_task_queued = false;
        for (IntersectionObserver* o : std::vector(host.intersection_observers)) {
            if (o->queued.empty()) continue;
            js::Value entries =
                to_array(o->queued, [](IntersectionObserverEntry* e) { return wrap_value(e, &kInfo_IntersectionObserverEntry); });
            o->queued.clear();
            js::Value args[] = {entries, js::Value(o->wrapper)};
            host.call_reporting(o->callback, js::Value(o->wrapper), args);
        }
    });
}

}  // namespace

IntersectionObserver::~IntersectionObserver() {
    if (host) std::erase(host->intersection_observers, this);
}

void IntersectionObserver::trace(js::Tracer& t) {
    t.mark(callback);
    if (root && root->wrapper) t.mark(root->wrapper);
    if (thresholds_array) t.mark(thresholds_array);
    for (IntersectionObserverEntry* e : queued)
        if (e->wrapper) t.mark(e->wrapper);
}

void IntersectionObserverEntry::trace(js::Tracer& t) {
    for (DOMRectReadOnly* r : {root_bounds, bounding_client_rect, intersection_rect})
        if (r && r->wrapper) t.mark(r->wrapper);
}

// The steps run after layout in each update of the rendering (3.2.10).
void ScriptHost::update_intersection_observations() {
    double time = high_res_now();
    paint::Rect viewport{0, 0, hooks.viewport_width(), hooks.viewport_height()};
    for (IntersectionObserver* o : std::vector(intersection_observers)) {
        if (o->targets.empty()) continue;
        auto* root_element = dynamic_cast<dom::Element*>(o->root);
        // Only observers whose root is in the document.
        if (root_element && !root_element->is_connected()) continue;
        std::optional<paint::Rect> root_rect = root_element ? hooks.clip_rect(*root_element) : viewport;
        // rootMargin grows it; percentages of its height for top and
        // bottom, its width for left and right, as Blink does.
        if (root_rect) {
            auto px = [&](const Margin& m, double basis) {
                return m.unit == Margin::Unit::Px ? m.value : std::trunc(basis * m.value / 100);
            };
            double top = px(o->root_margin[0], root_rect->height), right = px(o->root_margin[1], root_rect->width);
            double bottom = px(o->root_margin[2], root_rect->height), left = px(o->root_margin[3], root_rect->width);
            root_rect = paint::Rect{root_rect->x - left, root_rect->y - top, root_rect->width + left + right,
                                    root_rect->height + top + bottom};
        }
        for (auto& r : o->targets) {
            paint::Rect target_rect{}, intersection_rect{};
            bool is_intersecting = false;
            std::optional<BrowserHooks::ClippedBox> box;
            if (root_rect && r.target->is_connected()) box = hooks.clipped_box(*r.target, root_element);
            if (box) {
                target_rect = box->box;
                if (auto i = box->clipped ? intersect(*box->clipped, *root_rect) : std::nullopt) {
                    intersection_rect = *i;
                    is_intersecting = true;
                }
            }
            double target_area = target_rect.width * target_rect.height;
            double ratio = target_area > 0 ? intersection_rect.width * intersection_rect.height / target_area
                                           : (is_intersecting ? 1 : 0);
            int threshold_index = is_intersecting ? static_cast<int>(std::upper_bound(o->thresholds.begin(), o->thresholds.end(), ratio) -
                                                                     o->thresholds.begin())
                                                  : 0;
            if (threshold_index != r.previous_threshold_index || is_intersecting != r.previous_is_intersecting) {
                auto* e = new IntersectionObserverEntry;
                wrap(e, &kInfo_IntersectionObserverEntry);
                o->queued.push_back(e);
                e->time = time;
                e->root_bounds = root_rect ? make_rect(*root_rect) : make_rect({});
                e->bounding_client_rect = make_rect(target_rect);
                e->intersection_rect = make_rect(intersection_rect);
                e->is_intersecting = is_intersecting;
                e->intersection_ratio = ratio;
                e->target = r.target;
                queue_notify(*this);
            }
            r.previous_threshold_index = threshold_index;
            r.previous_is_intersecting = is_intersecting;
        }
    }
}

// ---- DOMRectReadOnly ----

double DOMRectReadOnly_get_x(DOMRectReadOnly& self) { return self.rect.x; }
double DOMRectReadOnly_get_y(DOMRectReadOnly& self) { return self.rect.y; }
double DOMRectReadOnly_get_width(DOMRectReadOnly& self) { return self.rect.width; }
double DOMRectReadOnly_get_height(DOMRectReadOnly& self) { return self.rect.height; }
double DOMRectReadOnly_get_top(DOMRectReadOnly& self) { return std::min(self.rect.y, self.rect.y + self.rect.height); }
double DOMRectReadOnly_get_right(DOMRectReadOnly& self) { return std::max(self.rect.x, self.rect.x + self.rect.width); }
double DOMRectReadOnly_get_bottom(DOMRectReadOnly& self) { return std::max(self.rect.y, self.rect.y + self.rect.height); }
double DOMRectReadOnly_get_left(DOMRectReadOnly& self) { return std::min(self.rect.x, self.rect.x + self.rect.width); }

js::Object* DOMRectReadOnly_toJSON(DOMRectReadOnly& self) {
    js::Object* o = js::make_object();
    std::pair<const char16_t*, double> fields[] = {
        {u"x", self.rect.x},
        {u"y", self.rect.y},
        {u"width", self.rect.width},
        {u"height", self.rect.height},
        {u"top", DOMRectReadOnly_get_top(self)},
        {u"right", DOMRectReadOnly_get_right(self)},
        {u"bottom", DOMRectReadOnly_get_bottom(self)},
        {u"left", DOMRectReadOnly_get_left(self)}};
    for (auto [name, value] : fields) js::create_data_property(o, js::PropertyKey(name), js::Value(value));
    return o;
}

// ---- IntersectionObserver ----

IntersectionObserver* IntersectionObserver_construct(js::Value callback, const dict::IntersectionObserverInit& options) {
    const char* where = "Failed to construct 'IntersectionObserver'";
    auto* o = new IntersectionObserver;
    std::unique_ptr<IntersectionObserver> pending(o);
    o->callback = callback;
    if (!options.root.is_nullish()) {
        dom::ScriptWrappable* root = unwrap(options.root, &kInfo_Element);
        if (!root) root = unwrap(options.root, &kInfo_Document);
        if (!root)
            js::throw_type_error("Failed to construct 'IntersectionObserver': Failed to read the 'root' property from "
                                 "'IntersectionObserverInit': The provided value is not of type '(Document or Element)'.");
        o->root = static_cast<dom::Node*>(root);
    }
    o->root_margin = parse_margin(options.rootMargin);
    if (options.threshold.is_object())
        o->thresholds = to_sequence<double>(options.threshold, [&](js::Value v) { return to_restricted_double(v, where, 2); }, where, 2);
    else if (!options.threshold.is_undefined())
        o->thresholds = {to_restricted_double(options.threshold, where, 2)};
    for (double t : o->thresholds)
        if (t < 0 || t > 1) js::throw_range_error("Failed to construct 'IntersectionObserver': Threshold values must be numbers between 0 and 1");
    std::sort(o->thresholds.begin(), o->thresholds.end());
    if (o->thresholds.empty()) o->thresholds.push_back(0);
    o->host = current_script_host();
    o->host->intersection_observers.push_back(o);
    return pending.release();
}

js::Value IntersectionObserver_get_root(IntersectionObserver& self) {
    return self.root ? wrap_node(self.root) : js::Value::null();
}

std::u16string IntersectionObserver_get_rootMargin(IntersectionObserver& self) {
    std::u16string out;
    for (const Margin& m : self.root_margin) {
        if (!out.empty()) out += u" ";
        out += js::to_u16string(js::Value(m.value)) + (m.unit == Margin::Unit::Px ? u"px" : u"%");
    }
    return out;
}

js::Value IntersectionObserver_get_thresholds(IntersectionObserver& self) {
    if (!self.thresholds_array) {
        std::vector<js::Value> values;
        for (double t : self.thresholds) values.push_back(js::Value(t));
        self.thresholds_array = js::make_array(values);
        js::set_integrity_level(self.thresholds_array, true);
    }
    return js::Value(self.thresholds_array);
}

// Its first update always queues an entry, as the previous threshold
// index starts at -1.
void IntersectionObserver_observe(IntersectionObserver& self, dom::Element* target) {
    for (const auto& r : self.targets)
        if (r.target == target) return;
    self.targets.push_back({target});
    self.host->hooks.rendering_needed();
}

void IntersectionObserver_unobserve(IntersectionObserver& self, dom::Element* target) {
    std::erase_if(self.targets, [&](const auto& r) { return r.target == target; });
}

void IntersectionObserver_disconnect(IntersectionObserver& self) { self.targets.clear(); }

std::vector<IntersectionObserverEntry*> IntersectionObserver_takeRecords(IntersectionObserver& self) {
    return std::exchange(self.queued, {});
}

// ---- IntersectionObserverEntry ----

double IntersectionObserverEntry_get_time(IntersectionObserverEntry& self) { return self.time; }
DOMRectReadOnly* IntersectionObserverEntry_get_rootBounds(IntersectionObserverEntry& self) { return self.root_bounds; }
DOMRectReadOnly* IntersectionObserverEntry_get_boundingClientRect(IntersectionObserverEntry& self) {
    return self.bounding_client_rect;
}
DOMRectReadOnly* IntersectionObserverEntry_get_intersectionRect(IntersectionObserverEntry& self) {
    return self.intersection_rect;
}
bool IntersectionObserverEntry_get_isIntersecting(IntersectionObserverEntry& self) { return self.is_intersecting; }
double IntersectionObserverEntry_get_intersectionRatio(IntersectionObserverEntry& self) {
    return self.intersection_ratio;
}
dom::Element* IntersectionObserverEntry_get_target(IntersectionObserverEntry& self) { return self.target; }

}  // namespace bindings
