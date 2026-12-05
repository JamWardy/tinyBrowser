// The renderer process: the page, its scripts, style, layout and paint,
// talking to the browser process through RendererHost.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>

#include "renderer/renderer.h"

#include <sandbox.h>
#include <unistd.h>

#include "bindings/animation.h"
#include "bindings/dialogs.h"
#include "bindings/drag.h"
#include "bindings/script_host.h"
#include "build/bindings/impl.h"
#include "build/ipc/page.h"
#include "css/cascade.h"
#include "css/style_engine.h"
#include "editing/editor.h"
#include "fonts/font_faces.h"
#include "forms/elements.h"
#include "forms/submit.h"
#include "forms/validation.h"
#include "html/input.h"
#include "html/tree_builder.h"
#include "images/image_element.h"
#include "layout/layout.h"
#include "net/fetch.h"
#include "net/http.h"
#include "net/url.h"
#include "paint/paint.h"
#include "platform/platform.h"
#include "renderer/focus.h"
#include "renderer/select_popup.h"
#include "renderer/validation_bubble.h"
#include "storage/storage.h"
#include "util/utf8.h"

namespace {

using renderer::flat_parent;
using renderer::is_link;

// The element a hit node is or is in.
dom::Element* element_of(const dom::Node* node) {
    if (!node) return nullptr;
    if (auto* e = const_cast<dom::Node*>(node)->as_element()) return e;
    return flat_parent(*node);
}

forms::TextControl* as_text_control(dom::Element* e) {
    if (auto* input = dynamic_cast<forms::InputElement*>(e)) return input->is_text_field() ? input : nullptr;
    return dynamic_cast<forms::TextAreaElement*>(e);
}

// Elements with activation behaviour, as the HTML spec gives them, and
// select, which opens its drop-down.
bool has_activation(const dom::Element& e) {
    if (is_link(e) || e.is_html(U"label") || dynamic_cast<const forms::ButtonElement*>(&e) ||
        dynamic_cast<const forms::SelectElement*>(&e))
        return true;
    auto* input = dynamic_cast<const forms::InputElement*>(&e);
    return input && (input->is_button() || input->type() == forms::InputType::Checkbox ||
                     input->type() == forms::InputType::Radio);
}

dom::Element* activation_target(dom::Element* e) {
    for (; e; e = flat_parent(*e))
        if (has_activation(*e)) return e;
    return nullptr;
}

// An element in a shadow tree, as it's seen from outside: its host.
dom::Element* outside_shadow(dom::Element* e) {
    while (e) {
        dom::Node* root = e;
        while (root->parent()) root = root->parent();
        if (root->type() != dom::Node::Type::ShadowRoot) return e;
        e = static_cast<dom::ShadowRoot*>(root)->host();
    }
    return nullptr;
}

dom::Element* common_ancestor(dom::Element* a, dom::Element* b) {
    std::set<dom::Node*> ancestors;
    for (dom::Node* n = a; n; n = n->parent()) ancestors.insert(n);
    for (dom::Node* n = b; n; n = n->parent())
        if (ancestors.count(n)) return n->as_element();
    return nullptr;
}

bool disabled(const dom::Element& e) { return forms::can_be_disabled(e) && forms::is_disabled(e); }

std::u16string u16(const std::u32string& s) { return bindings::from_dom(s); }

// One window's page: it runs the page, handles its input and draws it.
class RendererImpl : public ipc::Renderer, public bindings::BrowserHooks {
public:
    explicit RendererImpl(std::shared_ptr<ipc::Channel> channel) : host_(std::move(channel)) { blink(); }

    // ---- Loading, as the browser commits each navigation ----

    void CommitNavigation(net::Url url, std::optional<std::string> content_type, std::string body) override {
        std::u32string input;
        try {
            input = html::input_stream(content_type, body);
        } catch (const html::UnsupportedPage& e) {
            input = error_page(e.what());
        }
        load(url, std::move(input));
    }

    void CommitFailedNavigation(net::Url url, std::string message) override { load(url, error_page(message)); }

    // Back or forward within the document: its URL and state, with
    // popstate and hashchange.
    void TraverseSameDocument(net::Url url, int state_id) override {
        if (!doc()) return;
        net::Url old = doc()->url();
        doc()->set_url(url);
        auto saved = script_host_->saved_states.find(state_id);
        script_host_->state = saved == script_host_->saved_states.end() ? js::Value::null() : saved->second;
        bindings::Event* pop = new_event(bindings::kInfo_PopStateEvent, u"popstate", false, false);
        pop->state = script_host_->state;
        bindings::dispatch(*pop, script_host_->window);
        if (old.serialise(true) == url.serialise(true) && old.fragment != url.fragment) {
            bindings::Event* hash = new_event(bindings::kInfo_HashChangeEvent, u"hashchange", false, false);
            hash->old_url = bindings::from_dom(util::utf8_decode(old.serialise()));
            hash->new_url = bindings::from_dom(util::utf8_decode(url.serialise()));
            bindings::dispatch(*hash, script_host_->window);
        }
        end_task();
    }

    // ---- The window ----

    // A frame comes for the size the window has once the resizes waiting
    // are read, not one for each, as Blink resizes at its next frame.
    void Resize(double width, double height) override {
        if (width == width_ && height == height_) return;
        width_ = width;
        height_ = height;
        if (resize_scheduled_) return;
        resize_scheduled_ = true;
        later([this] {
            resize_scheduled_ = false;
            send_frame(false);
        });
    }

    // Date's local time and Intl's defaults: TZ for the C library, read
    // from /usr/share/zoneinfo, which the sandbox allows.
    void SetLocale(std::string locale, std::string time_zone) override {
        setenv("TZ", time_zone.c_str(), 1);
        tzset();
        platform::use_dates(locale, time_zone);
    }

    void ReducedMotion(bool reduce) override {
        if (reduce == reduced_motion_) return;
        reduced_motion_ = reduce;
        send_frame(false);
    }

    void Scrolled(double y) override {
        scroll_y_ = y;
        if (!boxes_) return;
        load_lazy_images();
        if (script_host_) script_host_->update_intersection_observations();
    }

private:
    // Styles are computed again for each layout, as vw and vh depend on
    // the window's size, and the page's state may have changed.
    void layout() {
        display_list_.clear();
        if (!doc()) return;
        build();
        if (keep_caret_in_view()) build();
        if (script_host_) script_host_->update_intersection_observations();
        std::u32string title = doc()->title();
        std::string shown = title.empty() ? doc()->url().serialise() : util::utf8_encode(title);
        if (shown != title_) host_.SetTitle(title_ = shown);
        animate();
        paint();
    }

    // ---- The frame clock ----

    static double now_ms() {
        static auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    // Moves what animates on to now, and has a tick come when it next
    // changes; whether anything did.
    bool animate() {
        if (!doc()) return false;
        double now = now_ms();
        bool changed = false;
        std::optional<double> next;
        auto soonest = [&](std::optional<double> delay) {
            if (delay && (!next || *delay < *next)) next = delay;
        };
        // Animated images play from when they're first shown.
        forms::each_element(*doc(), [&](dom::Element& e) {
            auto* image = dynamic_cast<images::ImageElement*>(&e);
            const images::Decoded* decoded = image ? image->decoded() : nullptr;
            if (!decoded || decoded->frames.size() < 2) return;
            if (!image->animation_start) image->animation_start = now;
            auto [frame, delay] = images::frame_at(*decoded, now - *image->animation_start);
            if (frame != image->frame) changed = true;
            image->frame = frame;
            soonest(delay);
        });
        // CSS animations and transitions, a frame each 16ms while any
        // changes with time.
        if (style_engine_ && style_engine_->animating()) soonest(16.0);
        if (next) schedule_tick(now + *next);
        return changed;
    }

    void schedule_tick(double at) {
        if (tick_at_ && *tick_at_ <= at) return;
        tick_at_ = at;
        platform::schedule(std::max(0.0, at - now_ms()) / 1000, [this, at] {
            if (tick_at_ != at) return;
            tick_at_.reset();
            if (style_engine_ && style_engine_->animating()) send_frame(false);
            else if (animate()) repaint();
        });
    }

    const css::StyleMap& styles() const { return style_engine_->styles(); }

    double height() const { return boxes_ ? layout::document_height(*boxes_) : 0; }

    // The web fonts, fonts and images a display list uses that the
    // browser hasn't had.
    void collect_resources(const paint::DisplayList& list, std::vector<ipc::WebFont>& web_fonts,
                           std::vector<ipc::Font>& fonts, std::vector<ipc::Image>& images) {
        for (const paint::Command& command : list) {
            if (auto* text = std::get_if<paint::DrawText>(&command); text && sent_fonts_.insert(text->font).second) {
                const platform::FontRequest& request = platform::font_request(text->font);
                if (request.web_font && sent_web_fonts_.insert(*request.web_font).second)
                    web_fonts.push_back({*request.web_font, font_faces_.data_of(*request.web_font)});
                fonts.push_back({text->font, request});
            }
            if (auto* draw = std::get_if<paint::DrawImage>(&command); draw && !sent_images_.count(draw->image))
                if (const platform::DecodedImage* image = images::pixels(draw->image)) {
                    sent_images_.insert(draw->image);
                    images.push_back({draw->image, image->width, image->height, image->pixels});
                }
        }
    }

    // The display list to the browser, with each font it hasn't had.
    // A new document's frame frees the last one's images in the browser,
    // so they're sent again if they're still drawn.
    void send_display_list(bool new_document) {
        if (new_document) sent_images_.clear();
        std::vector<ipc::WebFont> web_fonts;
        std::vector<ipc::Font> fonts;
        std::vector<ipc::Image> images;
        collect_resources(display_list_, web_fonts, fonts, images);
        host_.Frame(display_list_, web_fonts, fonts, images, height(), new_document);
        for (auto& send : after_frame_) send();
        after_frame_.clear();
    }

    // Lays out, paints and sends the page.
    void send_frame(bool new_document) {
        layout();
        send_display_list(new_document);
    }

public:

    // ---- The mouse ----

    // mousedown, and unless it's cancelled, focus and the caret.
    void MouseDown(double x, double y, int clicks, bool shift) override {
        if (!boxes_) return;
        if (popup_) {
            if (auto row = popup_->row_at(x, y)) choose(*row);
            popup_.reset();
            end_task();
            changed();
            return;
        }
        bubble_.reset();
        shift_ = shift;
        clicks_ = clicks;
        activations_++;
        last_activation_ = std::chrono::steady_clock::now();
        dom::Element* hit = element_of(layout::node_at(*boxes_, x, y, scroll_y_, height_));
        down_target_ = outside_shadow(hit);
        // Actively pointed at, while the button is down (HTML 4.16.3).
        doc()->active = down_target_;
        // What a drag from here would drag: the nearest draggable
        // element (HTML 6.11.5).
        drag_candidate_ = nullptr;
        for (dom::Element* e = down_target_; e; e = flat_parent(*e))
            if (bindings::HTMLElement_get_draggable(*e)) {
                drag_candidate_ = e;
                break;
            }
        press_x_ = x;
        press_y_ = y;
        // A cancelled mousedown starts no drag.
        if (down_target_ && !fire_mouse(u"mousedown", *down_target_, x, y, clicks, 1)) {
            drag_candidate_ = nullptr;
            end_task();
            return;
        }
        // Focus goes to the nearest focusable element, or away.
        dom::Element* target = hit;
        while (target && !focusable(*target)) target = flat_parent(*target);
        move_focus(target, false);

        if (forms::TextControl* control = as_text_control(target); control && doc()->focused() == control) {
            if (const layout::BlockBox* editor = editor_box(*control)) {
                size_t offset = layout::offset_at(*editor, x, y);
                if (clicks == 2)
                    editing::select_word(*control, offset);
                else if (clicks >= 3)
                    control->selection = {0, control->text().size()};
                else if (shift)
                    control->selection.focus = offset;
                else
                    control->selection = {offset, offset};
                selecting_ = clicks == 1 ? control : nullptr;
            }
        }
        end_task();
        changed();
    }

    void MouseDragged(double x, double y) override {
        // At Blink's macOS threshold, 3px from the press either way, a
        // drag starts.
        if (drag_candidate_ && !drag_ && (std::fabs(x - press_x_) >= 3 || std::fabs(y - press_y_) >= 3)) {
            dom::Element* source = drag_candidate_;
            drag_candidate_ = nullptr;
            if (start_drag(*source, x, y)) return;
        }
        pointer_moved(x, y, 1);
        if (!selecting_ || !boxes_) return;
        if (const layout::BlockBox* editor = editor_box(*selecting_)) {
            selecting_->selection.focus = layout::offset_at(*editor, x, y);
            changed();
        }
    }

    // mouseup, then click at what the press and release share.
    void MouseUp(double x, double y) override {
        selecting_ = nullptr;
        drag_candidate_ = nullptr;
        dom::Element* down = down_target_;
        down_target_ = nullptr;
        if (!boxes_) return;
        if (doc()->active) {
            doc()->active = nullptr;
            rendering_needed();
        }
        dom::Element* up = outside_shadow(element_of(layout::node_at(*boxes_, x, y, scroll_y_, height_)));
        if (!up) return;
        fire_mouse(u"mouseup", *up, x, y, clicks_, 0);
        if (down && down->is_connected() && up->is_connected())
            if (dom::Element* target = common_ancestor(down, up)) fire_click(*target, x, y, clicks_, true);
        end_task();
    }

    void MouseMoved(double x, double y) override {
        if (!popup_) return pointer_moved(x, y, 0);
        auto row = popup_->row_at(x, y);
        if (row && *row != popup_->highlighted) {
            popup_->highlighted = *row;
            changed();
        }
    }

    // ---- Drag and drop (HTML 6.11) ----

    void DragOver(double x, double y, bool from_page, bool has_files, uint32_t allowed,
                  std::function<void(uint32_t)> reply) override {
        if (!doc() || !boxes_ || popup_) return reply(0);
        if (!drag_ || (!from_page && drag_->source)) {
            drag_ = Drag{};
            drag_->store->has_files = has_files;
        }
        // The source hears drag first; cancelling it ends the drag.
        if (drag_->source && fire_drag(u"drag", *drag_->source, x, y, Mode::Protected, u"none").first) {
            drag_->operation = 0;
            end_task();
            return reply(0);
        }
        dom::Element* immediate = outside_shadow(element_of(layout::node_at(*boxes_, x, y, scroll_y_, height_)));
        if (immediate != drag_->target) {
            dom::Element* previous = drag_->target;
            dom::Element* next = nullptr;
            if (immediate) {
                // dragenter cancelled makes it the target; otherwise the
                // body is, as the spec has it.
                auto [cancelled, effect] = fire_drag(u"dragenter", *immediate, x, y, Mode::Protected, initial_effect());
                dom::Element* body = this->body();
                if (cancelled) next = immediate;
                else if (immediate == body) next = previous;
                else if (body) {
                    fire_drag(u"dragenter", *body, x, y, Mode::Protected, initial_effect());
                    next = body;
                }
            }
            if (previous && previous != next && previous->is_connected())
                fire_drag(u"dragleave", *previous, x, y, Mode::Protected, u"none", next);
            drag_->target = next;
        }
        unsigned operation = 0;
        if (drag_->target) {
            auto [cancelled, effect] = fire_drag(u"dragover", *drag_->target, x, y, Mode::Protected, initial_effect());
            if (cancelled) operation = operation_for(effect) & allowed;
        }
        drag_->operation = operation;
        end_task();
        changed();
        reply(operation);
    }

    void DragExited() override {
        if (!drag_) return;
        if (drag_->target && drag_->target->is_connected())
            fire_drag(u"dragleave", *drag_->target, 0, 0, Mode::Protected, u"none");
        drag_->target = nullptr;
        if (!drag_->source) drag_.reset();
        end_task();
        changed();
    }

    // The drop, at the target if the last dragover took it; then, for
    // the page's own drag, dragend comes with DragSourceEnded.
    void Drop(double x, double y, std::vector<ipc::ChosenFile> files, std::function<void(bool)> reply) override {
        if (!drag_) return reply(false);
        if (!files.empty()) {
            std::vector<bindings::ChosenFile> chosen;
            for (const auto& f : files) chosen.push_back({f.uuid, f.name, f.type, f.size, f.last_modified});
            drag_->store->files = bindings::make_file_list(chosen);
            bindings::wrap(drag_->store->files, &bindings::kInfo_FileList);
            drag_->store->has_files = true;
        }
        bool accepted = false;
        if (drag_->target && drag_->target->is_connected()) {
            if (drag_->operation) {
                auto [cancelled, effect] =
                    fire_drag(u"drop", *drag_->target, x, y, Mode::ReadOnly, effect_name(drag_->operation));
                accepted = cancelled;
                drag_->operation = cancelled ? operation_for(effect) : 0;
            } else {
                fire_drag(u"dragleave", *drag_->target, x, y, Mode::Protected, u"none");
            }
        }
        drag_->target = nullptr;
        if (!drag_->source) drag_.reset();
        end_task();
        changed();
        reply(accepted);
    }

    void DragSourceEnded(uint32_t operation) override {
        if (!drag_ || !drag_->source) return;
        dom::Element* source = drag_->source;
        if (source->is_connected())
            fire_drag(u"dragend", *source, press_x_, press_y_, Mode::Protected, effect_name(operation));
        drag_.reset();
        end_task();
        changed();
    }

    void MouseExited() override {
        if (!doc() || popup_) return;
        set_hovered(nullptr, 0, 0, 0);
        end_task();
    }

private:
    using Mode = bindings::DataTransfer::Mode;
    // NSDragOperation's bits, which DragOver and the rest speak in.
    static constexpr unsigned kCopy = 1, kLink = 2, kMove = 16;

    // A drag over the page, the page's own or one from elsewhere.
    struct Drag {
        std::shared_ptr<bindings::DragDataStore> store = std::make_shared<bindings::DragDataStore>();
        dom::Element* source = nullptr;
        dom::Element* target = nullptr;
        unsigned operation = 0;
    };

    // dropEffect as dragenter and dragover start it, from effectAllowed.
    std::u16string initial_effect() const {
        const std::u16string& a = drag_->store->effect_allowed;
        if (a == u"none") return u"none";
        if (a == u"link" || a == u"linkMove") return u"link";
        if (a == u"move") return u"move";
        return u"copy";
    }

    // The operation a cancelled dragover or drop asks for: its
    // dropEffect, if effectAllowed allows it (section 6.11.5).
    unsigned operation_for(const std::u16string& effect) const {
        const std::u16string& a = drag_->store->effect_allowed;
        auto in = [&](std::initializer_list<const char16_t*> list) {
            for (const char16_t* v : list)
                if (a == v) return true;
            return false;
        };
        if (effect == u"copy" && in({u"uninitialized", u"copy", u"copyLink", u"copyMove", u"all"})) return kCopy;
        if (effect == u"link" && in({u"uninitialized", u"link", u"copyLink", u"linkMove", u"all"})) return kLink;
        if (effect == u"move" && in({u"uninitialized", u"move", u"copyMove", u"linkMove", u"all"})) return kMove;
        return 0;
    }

    static std::u16string effect_name(unsigned operation) {
        if (operation & kMove) return u"move";
        if (operation & kCopy) return u"copy";
        if (operation & kLink) return u"link";
        return u"none";
    }

    // A DragEvent with a DataTransfer on the drag's store in this mode:
    // whether it was cancelled, and its dropEffect after.
    std::pair<bool, std::u16string> fire_drag(const char16_t* type, dom::Element& target, double x, double y, Mode mode,
                                              std::u16string drop_effect, dom::Element* related = nullptr) {
        std::u16string name = type;
        bool cancelable = name != u"dragleave" && name != u"dragend";
        bindings::Event* e = new_event(bindings::kInfo_DragEvent, type, true, cancelable);
        e->trusted = true;
        e->related_target = related;
        e->page_x = x;
        e->page_y = y;
        e->client_x = e->screen_x = x;
        e->client_y = e->screen_y = y - scroll_y_;
        auto* transfer = new bindings::DataTransfer;
        transfer->store = drag_->store;
        transfer->mode = mode;
        transfer->drop_effect = std::move(drop_effect);
        bindings::wrap(transfer, &bindings::kInfo_DataTransfer);
        e->data_transfer = transfer;
        bool go = bindings::dispatch(*e, target);
        return {!go, transfer->drop_effect};
    }

    // dragstart at the source, with its default data, and unless it's
    // cancelled the drag goes to macOS with the element's image; the
    // press then makes no click.
    bool start_drag(dom::Element& source, double x, double y) {
        drag_ = Drag{};
        drag_->source = &source;
        auto absolute = [&](const char32_t* attribute) -> std::u16string {
            auto v = source.attribute(attribute);
            auto url = v ? net::parse_url(*v, &doc()->url()) : std::nullopt;
            return url ? util_u16(url->serialise()) : u"";
        };
        if (source.is_html(U"img")) drag_->store->items.push_back({u"text/uri-list", absolute(U"src")});
        else if (source.is_html(U"a")) drag_->store->items.push_back({u"text/uri-list", absolute(U"href")});
        if (fire_drag(u"dragstart", source, x, y, Mode::ReadWrite, u"none").first) {
            drag_.reset();
            end_task();
            return false;
        }
        selecting_ = nullptr;
        down_target_ = nullptr;
        doc()->active = nullptr;
        build();
        dom::Element* pictured = drag_->store->image ? drag_->store->image : &source;
        const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, *pictured) : nullptr;
        paint::DisplayList image;
        paint::Rect bounds{x, y, 1, 1};
        if (box) {
            image = paint::paint_box(*box);
            bounds = layout::page_rect(*box);
            if (drag_->store->image) {
                bounds.x = x - drag_->store->image_x;
                bounds.y = y - drag_->store->image_y;
            }
        }
        const std::u16string& a = drag_->store->effect_allowed;
        unsigned allowed = a == u"none" ? 0 : a == u"copy" ? kCopy : a == u"link" ? kLink : a == u"move" ? kMove
                         : a == u"copyLink" ? kCopy | kLink : a == u"copyMove" ? kCopy | kMove
                         : a == u"linkMove" ? kLink | kMove : kCopy | kLink | kMove;
        std::vector<ipc::WebFont> web_fonts;
        std::vector<ipc::Font> fonts;
        std::vector<ipc::Image> images;
        collect_resources(image, web_fonts, fonts, images);
        host_.StartDrag(image, web_fonts, fonts, images, bounds, x, y, allowed);
        end_task();
        changed();
        return true;
    }

    static std::u16string util_u16(const std::string& ascii) { return std::u16string(ascii.begin(), ascii.end()); }

    // A file input's picker, given transient activation (5 seconds, as
    // Chrome's): the files chosen become its selection.
    void show_file_picker(forms::InputElement& input) {
        if (disabled(input)) return;
        if (activations_ == 0 || std::chrono::steady_clock::now() - last_activation_ > std::chrono::seconds(5)) return;
        std::vector<std::u16string> accept;
        std::u16string token;
        for (char32_t c : input.attribute(U"accept").value_or(U"") + U",") {
            if (c == ',') {
                if (!token.empty()) accept.push_back(token);
                token.clear();
            } else if (c != ' ') {
                token += static_cast<char16_t>(c);
            }
        }
        dom::Document* document = doc();
        forms::InputElement* target = &input;
        host_.ChooseFiles(input.has_attribute(U"multiple"), accept,
                          [this, document, target](std::vector<ipc::ChosenFile> files) {
                              if (doc() != document || !target->is_connected() ||
                                  target->type() != forms::InputType::File || files.empty())
                                  return;
                              std::vector<bindings::ChosenFile> chosen;
                              for (const auto& f : files) chosen.push_back({f.uuid, f.name, f.type, f.size, f.last_modified});
                              bindings::select_files(*target, chosen);
                              end_task();
                              changed();
                          });
    }

    // ---- The pointer ----

    // The element under the pointer is designated (:hover), and gets
    // mousemove, after the boundary events if that changed; the cursor
    // and tooltip follow it.
    void pointer_moved(double x, double y, int buttons) {
        if (!boxes_ || !doc()) return;
        const dom::Node* node = layout::node_at(*boxes_, x, y, scroll_y_, height_);
        dom::Element* target = outside_shadow(element_of(node));
        set_hovered(target, x, y, buttons);
        if (target && target->is_connected()) fire_mouse(u"mousemove", *target, x, y, 0, buttons);
        update_cursor(node);
        end_task();
    }

    // The boundary events, in Chrome's order (Pointer Events' mouse
    // event order): mouseout at the old element, mouseleave at it and
    // each ancestor the new one isn't in, innermost first, then
    // mouseover at the new one, and mouseenter at each ancestor the old
    // one wasn't in, outermost first.
    void set_hovered(dom::Element* target, double x, double y, int buttons) {
        dom::Element* old = doc()->hovered;
        if (old && !old->is_connected()) old = nullptr;
        if (old == target) return;
        doc()->hovered = target;
        auto chain = [](dom::Element* e) {
            std::vector<dom::Element*> out;
            for (; e; e = flat_parent(*e)) out.push_back(e);
            return out;
        };
        std::vector<dom::Element*> from = chain(old), to = chain(target);
        auto in = [](const std::vector<dom::Element*>& list, dom::Element* e) {
            return std::find(list.begin(), list.end(), e) != list.end();
        };
        if (old) {
            fire_boundary(u"mouseout", *old, target, x, y, buttons, true);
            for (dom::Element* e : from)
                if (!in(to, e) && e->is_connected()) fire_boundary(u"mouseleave", *e, target, x, y, buttons, false);
        }
        if (target && target->is_connected()) {
            fire_boundary(u"mouseover", *target, old, x, y, buttons, true);
            for (auto it = to.rbegin(); it != to.rend(); ++it)
                if (!in(from, *it) && (*it)->is_connected())
                    fire_boundary(u"mouseenter", **it, old, x, y, buttons, false);
        }
        update_tooltip(target);
        rendering_needed();
    }

    // mouseover and mouseout bubble and can be cancelled; mouseenter and
    // mouseleave do neither.
    void fire_boundary(const char16_t* type, dom::Element& target, dom::Element* related, double x, double y,
                       int buttons, bool bubbles) {
        bindings::Event* e = new_event(bindings::kInfo_MouseEvent, type, bubbles, bubbles);
        e->trusted = true;
        e->buttons = buttons;
        e->related_target = related;
        e->page_x = x;
        e->page_y = y;
        e->client_x = e->screen_x = x;
        e->client_y = e->screen_y = y - scroll_y_;
        bindings::dispatch(*e, target);
    }

    // cursor at what the pointer is over (CSS Basic User Interface 4
    // section 5.1.1): auto is text over text or a text control, and the
    // arrow otherwise.
    void update_cursor(const dom::Node* node) {
        css::MouseCursor cursor = css::MouseCursor::Default;
        if (const dom::Element* e = element_of(node)) {
            auto it = styles().find(e);
            cursor = it == styles().end() ? css::MouseCursor::Auto : it->second->cursor;
            if (cursor == css::MouseCursor::Auto) {
                dom::Element* control = outside_shadow(const_cast<dom::Element*>(e));
                bool text = node->type() == dom::Node::Type::Text || as_text_control(control);
                cursor = text ? css::MouseCursor::Text : css::MouseCursor::Default;
            }
        }
        if (cursor == cursor_) return;
        cursor_ = cursor;
        host_.SetCursor(cursor);
    }

    // The nearest title attribute's text, an empty one meaning none
    // (HTML 3.2.6.1); for an SVG element, its first title child's text
    // (SVG 2 section 5.7).
    void update_tooltip(dom::Element* target) {
        std::u16string text;
        bool found = false;
        for (dom::Element* e = target; e && !found; e = flat_parent(*e)) {
            if (e->ns() == dom::Namespace::Html) {
                if (auto title = e->attribute(U"title")) {
                    text = u16(*title);
                    found = true;
                }
            } else if (e->ns() == dom::Namespace::Svg) {
                for (dom::Node* c : e->children())
                    if (dom::Element* t = c->as_element(); t && t->ns() == dom::Namespace::Svg && t->local_name() == U"title") {
                        std::u32string s;
                        for (dom::Node* n : t->children())
                            if (n->type() == dom::Node::Type::Text) s += static_cast<dom::Text*>(n)->data;
                        text = u16(s);
                        found = true;
                        break;
                    }
            }
        }
        if (text == tooltip_) return;
        tooltip_ = text;
        host_.SetTooltip(text);
    }

public:

    // The wheel scrolls a textarea under the pointer, until it reaches
    // an end.
    void Wheel(double x, double y, double dy, std::function<void(bool)> reply) override {
        if (!boxes_ || popup_) return reply(false);
        for (dom::Element* e = element_of(layout::node_at(*boxes_, x, y, scroll_y_, height_)); e; e = flat_parent(*e)) {
            auto* textarea = dynamic_cast<forms::TextAreaElement*>(e);
            if (!textarea) continue;
            double before = textarea->scroll_y;
            textarea->scroll_y = std::clamp(before - dy, 0.0, max_scroll_y(*textarea));
            if (textarea->scroll_y == before) return reply(false);
            textarea->scroll_changed();
            changed();
            return reply(true);
        }
        reply(false);
    }

    // ---- Typing ----

    // keydown or keyup at the focused element, or the body.
    void KeyEvent(bool down, platform::WindowClient::Key key, std::function<void(bool)> reply) override {
        if (!doc() || popup_) return reply(true);
        dom::Element* target = doc()->focused();
        if (!target) target = body();
        if (!target) return reply(true);
        // A key down is a user activation, but for Escape (HTML 6.4.3).
        bool escape = key.key == u"Escape";
        if (down && !escape) {
            activations_++;
            last_activation_ = std::chrono::steady_clock::now();
        }
        bindings::Event* e = new_event(bindings::kInfo_KeyboardEvent, down ? u"keydown" : u"keyup", true, true);
        e->key = key.key;
        e->code = key.code;
        e->shift = key.shift;
        e->ctrl = key.control;
        e->alt = key.alt;
        e->meta = key.meta;
        e->repeat = key.repeat;
        bool go = bindings::dispatch(*e, *target);
        // Escape not cancelled is a close request (HTML 6.10). The page
        // may keep its dialog open only once per activation.
        if (down && escape && go) {
            bool can_prevent = activations_ != history_action_consumed_;
            auto result = bindings::close_request(*doc(), can_prevent);
            if (result == bindings::CloseRequest::Cancelled) history_action_consumed_ = activations_;
            if (result == bindings::CloseRequest::Closed) rendering_needed();
        }
        end_task();
        reply(go);
    }

    void InsertText(std::u32string text) override {
        if (!doc() || popup_) return;
        bubble_.reset();
        dom::Element* focused = doc()->focused();
        if (forms::TextControl* control = as_text_control(focused)) {
            edit(*control, u"insertText", u16(text), [&] { editing::insert_text(*control, text); });
        } else if (text == U" " && focused) {
            // Space activates a button, checkbox or radio, and opens a
            // select.
            if (auto* select = dynamic_cast<forms::SelectElement*>(focused)) open_popup(*select);
            else if (has_activation(*focused) && !is_link(*focused) && !focused->is_html(U"label"))
                fire_click(*focused, 0, 0, 0, true);
        }
        end_task();
        changed();
    }

    void Command(std::string name) override {
        if (!doc()) return;
        bubble_.reset();
        run_command(name);
        end_task();
        changed();
    }

private:
    // Every half second, while a text control has focus, the caret
    // blinks.
    void blink() {
        platform::schedule(0.5, [this] {
            blink();
            if (!doc() || !as_text_control(doc()->focused()) || !boxes_) return;
            caret_on_ = !caret_on_;
            repaint();
        });
    }

public:

    // ---- bindings::BrowserHooks ----

    // A navigation starts once the task asking for it is done; a later
    // one in the same task wins.
    void navigate(net::Request request, bool replace) override {
        int id = ++navigation_;
        later([this, id, request, replace] {
            if (id == navigation_) host_.Navigate(request, replace);
        });
    }

    void add_history_entry(const net::Url& url, bool replace) override {
        script_host_->saved_states[host_.AddHistoryEntry(url, replace)] = script_host_->state;
    }

    void history_go(int delta) override { host_.HistoryGo(delta); }

    size_t history_length() override { return static_cast<size_t>(host_.HistoryLength()); }

    // Coalesced: one update for everything a task changed.
    void rendering_needed() override {
        if (render_scheduled_) return;
        render_scheduled_ = true;
        platform::schedule(0, [this] {
            render_scheduled_ = false;
            changed();
        });
    }

    std::optional<paint::Rect> content_box(const dom::Element& element) override {
        build();
        const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, element) : nullptr;
        if (!box) return std::nullopt;
        using namespace css;
        double left = box->border[kLeft] + box->padding[kLeft], top = box->border[kTop] + box->padding[kTop];
        paint::Rect at = layout::page_rect(*box);
        return paint::Rect{at.x + left, at.y + top, box->content_width(),
                           box->height - top - box->border[kBottom] - box->padding[kBottom]};
    }
    std::optional<ClippedBox> clipped_box(const dom::Element& element, const dom::Element* root) override {
        const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, element) : nullptr;
        if (!box) return std::nullopt;
        const layout::BlockBox* root_box = root ? layout::box_for(*boxes_, *root) : nullptr;
        if (root && !root_box) return std::nullopt;
        // Up the containing block chain to root, or to the viewport; a
        // fixed box's chain ends there, and it doesn't scroll.
        bool fixed = false, reached_root = !root;
        std::optional<paint::Rect> clipped = layout::page_rect(*box);
        for (const layout::BlockBox* b = box;;) {
            if (b->style->position == css::Position::Fixed && !layout::containing_box(*b)) fixed = true;
            b = layout::containing_box(*b);
            if (!b) break;
            if (b == root_box) {
                reached_root = true;
                break;
            }
            // The root box's overflow is the viewport's.
            if (b->parent && layout::clips(*b) && clipped) clipped = intersect(*clipped, padding_rect(*b));
        }
        if (!reached_root) return std::nullopt;
        double dy = fixed ? 0 : -scroll_y_;
        auto shift = [dy](paint::Rect r) { return paint::Rect{r.x, r.y + dy, r.width, r.height}; };
        ClippedBox out{shift(layout::page_rect(*box)), std::nullopt};
        if (clipped) out.clipped = shift(*clipped);
        return out;
    }
    std::optional<paint::Rect> clip_rect(const dom::Element& element) override {
        const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, element) : nullptr;
        if (!box) return std::nullopt;
        auto geometry = clipped_box(element, nullptr);
        double dy = geometry->box.y - layout::page_rect(*box).y;
        paint::Rect r = layout::clips(*box) ? padding_rect(*box) : layout::page_rect(*box);
        return paint::Rect{r.x, r.y + dy, r.width, r.height};
    }
    static paint::Rect padding_rect(const layout::BlockBox& b) {
        using namespace css;
        paint::Rect r = layout::page_rect(b);
        return {r.x + b.border[kLeft], r.y + b.border[kTop], r.width - b.border[kLeft] - b.border[kRight],
                r.height - b.border[kTop] - b.border[kBottom]};
    }
    // Edges touching count.
    static std::optional<paint::Rect> intersect(paint::Rect a, paint::Rect b) {
        double left = std::max(a.x, b.x), top = std::max(a.y, b.y);
        double right = std::min(a.x + a.width, b.x + b.width), bottom = std::min(a.y + a.height, b.y + b.height);
        if (right < left || bottom < top) return std::nullopt;
        return paint::Rect{left, top, right - left, bottom - top};
    }
    double viewport_width() override { return width_; }
    double viewport_height() override { return height_; }
    double scroll_y() override { return scroll_y_; }
    // Kept here at once, as the browser will clamp it, for scrollY to
    // read before the browser's Scrolled comes back.
    void scroll_to(double y) override {
        build();
        scroll_y_ = std::clamp(y, 0.0, std::max(0.0, height() - height_));
        after_frame_.push_back([this, y = scroll_y_] { host_.ScrollTo(y); });
        rendering_needed();
    }

    void alert(const std::u16string& message) override {
        host_.RunModalAlertDialog(js::to_utf8(message));
    }

    bool confirm(const std::u16string& message) override {
        return host_.RunModalConfirmDialog(js::to_utf8(message));
    }

    net::Response fetch(const net::Request& request) override {
        ipc::FetchResult result = host_.Fetch(request);
        if (auto* cors = std::get_if<ipc::CorsError>(&result)) throw net::CorsError(cors->message);
        if (auto* error = std::get_if<ipc::NetworkError>(&result)) throw net::NetworkError(error->message);
        return std::move(std::get<net::Response>(result));
    }

    void register_blob(const std::string& uuid, const std::string& type, const std::vector<bindings::BlobItem>& items) override {
        std::vector<ipc::BlobItem> sent;
        for (const bindings::BlobItem& item : items) {
            if (auto* bytes = std::get_if<std::string>(&item)) sent.push_back(ipc::BlobBytes{*bytes});
            else {
                const auto& r = std::get<bindings::BlobRange>(item);
                sent.push_back(ipc::BlobRange{r.uuid, r.offset, r.length});
            }
        }
        host_.RegisterBlob(uuid, type, sent);
    }
    void release_blob(const std::string& uuid) override { host_.ReleaseBlob(uuid); }
    std::string read_blob(const std::string& uuid) override { return host_.ReadBlob(uuid); }
    void register_blob_url(const net::Url& url, const std::string& uuid) override { host_.RegisterBlobURL(url, uuid); }
    void revoke_blob_url(const net::Url& url) override { host_.RevokeBlobURL(url); }

    storage::Area& storage_area(bool local, const std::string& origin) override {
        auto [it, added] = storage_.try_emplace({local, origin});
        if (added)
            for (const ipc::StorageItem& item : host_.StorageGetAll(local, origin)) it->second.set(item.key, item.value);
        return it->second;
    }
    void storage_put(bool local, const std::string& origin, const std::u16string& key, const std::u16string& value) override {
        host_.StoragePut(local, origin, key, value);
    }
    void storage_delete(bool local, const std::string& origin, const std::u16string& key) override {
        host_.StorageDelete(local, origin, key);
    }
    void storage_clear(bool local, const std::string& origin) override { host_.StorageClear(local, origin); }

    // The HTML spec's focusing steps: nothing if it can't be focused.
    dom::Element* focus_delegate(dom::Element& element) override {
        build();
        dom::Element* first = nullptr;
        dom::Element* autofocus = nullptr;
        std::function<void(dom::Node&)> visit = [&](dom::Node& n) {
            for (dom::Node* c : n.children()) {
                if (dom::Element* e = c->as_element(); e && focusable(*e)) {
                    if (!first) first = e;
                    if (!autofocus && e->has_attribute(U"autofocus")) autofocus = e;
                }
                visit(*c);
            }
        };
        visit(element);
        return autofocus ? autofocus : first;
    }

    void focus(dom::Element* element) override {
        if (element) {
            build();
            if (!focusable(*element)) return;
        }
        move_focus(element, false);
        rendering_needed();
    }

    // click(): a synthetic click, not trusted, unless one is already in
    // progress for this element.
    void click(dom::Element& element) override {
        if (clicking_.count(&element)) return;
        clicking_.insert(&element);
        fire_click(element, 0, 0, 0, false);
        clicking_.erase(&element);
    }

    // The HTML spec's form submission algorithm (4.10.22.3), as far as
    // the request it makes.
    void submit_form(forms::FormElement& form, dom::Element* submitter, bool from_submit_method) override {
        if (!form.is_connected()) return;
        if (!from_submit_method) {
            bool no_validate = form.has_attribute(U"novalidate") ||
                               (submitter && forms::is_submit_button(*submitter) && submitter->has_attribute(U"formnovalidate"));
            if (!no_validate && !interactively_validate(form)) return;
            bindings::Event* e = new_event(bindings::kInfo_SubmitEvent, u"submit", true, true);
            e->submitter = submitter;
            if (!bindings::dispatch(*e, form)) return;
        }
        std::vector<forms::Entry> entries = bindings::form_entries(form, submitter);
        if (auto request = forms::submission_request(form, submitter, std::move(entries))) navigate(*request, false);
    }

    void reset_form(forms::FormElement& form) override {
        if (bindings::fire(u"reset", form, true, true)) forms::reset_form(form);
        rendering_needed();
    }

    // Reporting the problem: focus, and the bubble under the control.
    void report_validity(forms::Control& control) override {
        move_focus(&control, true);
        bubble_ = renderer::ValidationBubble{&control, forms::validation_message(control)};
        reveal(control);
    }

private:
    // ---- Loading ----

    dom::Document* doc() const { return script_host_ ? script_host_->document : nullptr; }

    // Runs a task once the one running is done.
    void later(std::function<void()> task) { platform::schedule(0, std::move(task)); }

    // Web fonts are fetched in a task of their own, as CSS Fonts 4
    // fetches them: CORS, for a font. One loaded or failing, or reaching
    // a new period, lays the page out again.
    void set_up_fonts() {
        fonts::set_current(&font_faces_);
        font_faces_.fetch = [this](std::vector<std::string> urls, std::function<void(std::optional<std::string>)> done) {
            later([this, urls, done] {
                if (!doc()) return;
                for (const std::string& u : urls) {
                    auto url = net::parse_url(util::utf8_decode(u));
                    if (!url) continue;
                    net::Request request;
                    request.url = *url;
                    request.origin = net::serialise_origin(doc()->url());
                    request.destination = net::Destination::Font;
                    request.mode = net::Mode::Cors;
                    request.credentials = net::Credentials::SameOrigin;
                    try {
                        net::Response response = fetch(request);
                        if (response.status >= 200 && response.status <= 299) return done(std::move(response.body));
                    } catch (const net::NetworkError&) {
                    }
                }
                done(std::nullopt);
            });
        };
        font_faces_.changed = [this] {
            boxes_.reset();
            rendering_needed();
        };
    }

    void load(const net::Url& url, std::u32string input) {
        generation_++;
        popup_.reset();
        bubble_.reset();
        down_target_ = nullptr;
        selecting_ = nullptr;
        change_base_.reset();
        clicking_.clear();
        boxes_.reset();
        style_engine_.reset();
        font_faces_ = fonts::FontFaces();
        generated_.clear();
        set_up_fonts();
        display_list_.clear();
        // The page before its document: it unlinks the nodes' wrappers.
        script_host_.reset();
        document_.reset();
        linked_sheets_.clear();
        inline_sheets_.clear();
        after_frame_.clear();
        script_host_ = std::make_unique<bindings::ScriptHost>(*this);
        document_ = script_host_->load(std::move(input), url);
        if (!style_engine_) style_engine_ = std::make_unique<css::StyleEngine>(*document_);
        scroll_y_ = 0;
        send_frame(true);
        int generation = generation_;
        later([this, generation] {
            if (generation != generation_ || !doc()) return;
            autofocus();
            end_task();
            changed();
        });
    }

    // After a task the browser ran: microtasks, and nothing left
    // pointing at what its scripts took out of the document.
    void end_task() {
        if (!script_host_) return;
        script_host_->after_task();
        if (dom::Element* f = doc()->focused(); f && !f->is_connected()) doc()->set_focus(nullptr, false);
        if (popup_ && !popup_->select->is_connected()) popup_.reset();
        if (bubble_ && !bubble_->control->is_connected()) bubble_.reset();
        if (selecting_ && !selecting_->is_connected()) selecting_ = nullptr;
        if (change_base_ && !change_base_->first->is_connected()) change_base_.reset();
    }

    dom::Element* body() const {
        dom::Element* root = doc()->document_element();
        if (!root) return nullptr;
        for (dom::Node* child : root->children())
            if (dom::Element* e = child->as_element(); e && e->is_html(U"body")) return e;
        return root;
    }

    // ---- Events ----

    bindings::Event* new_event(const bindings::InterfaceInfo& info, const char16_t* type, bool bubbles, bool cancelable) {
        bindings::Event* e = bindings::make_event(&info, type, bubbles, cancelable);
        e->trusted = true;
        // UI events cross shadow boundaries; plain events such as change
        // don't.
        e->composed = &info != &bindings::kInfo_Event;
        return e;
    }

    bool fire_mouse(const char16_t* type, dom::Element& target, double x, double y, int detail, int buttons,
                    bindings::Activation* activation = nullptr, bool trusted = true) {
        bindings::Event* e = new_event(bindings::kInfo_MouseEvent, type, true, true);
        e->trusted = trusted;
        e->detail = detail;
        e->buttons = buttons;
        e->shift = shift_;
        e->page_x = x;
        e->page_y = y;
        e->client_x = e->screen_x = x;
        e->client_y = e->screen_y = y - scroll_y_;
        if (const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, target) : nullptr) {
            paint::Rect at = layout::page_rect(*box);
            e->offset_x = x - at.x - box->border[css::kLeft];
            e->offset_y = y - at.y - box->border[css::kTop];
        }
        return bindings::dispatch(*e, target, activation);
    }

    // A click, with the activation behaviour of what it activates run
    // around its dispatch. A disabled control gets none.
    void fire_click(dom::Element& target, double x, double y, int detail, bool trusted) {
        dom::Element* activated = activation_target(&target);
        if (disabled(target) || (activated && disabled(*activated))) return;
        bindings::Activation activation = activation_for(activated);
        fire_mouse(u"click", target, x, y, detail, 0, &activation, trusted);
    }

    // The HTML spec's activation behaviours, and their legacy pre- and
    // canceled-activation steps for checkboxes and radios.
    bindings::Activation activation_for(dom::Element* e) {
        bindings::Activation a;
        a.target = e;
        if (!e) return a;
        if (is_link(*e)) {
            a.behaviour = [this](dom::Element& link) {
                if (auto href = link.attribute(U"href"))
                    if (auto url = net::parse_url(*href, &doc()->url())) {
                        net::Request request;
                        request.url = *url;
                        request.origin = net::serialise_origin(doc()->url());
                        navigate(request, false);
                    }
            };
        } else if (auto* select = dynamic_cast<forms::SelectElement*>(e)) {
            a.behaviour = [this, select](dom::Element&) {
                move_focus(select, false);
                open_popup(*select);
            };
        } else if (e->is_html(U"label")) {
            a.behaviour = [this](dom::Element& label) {
                dom::Element* control = forms::labeled_control(label);
                if (!control) return;
                if (focusable(*control)) move_focus(control, false);
                click(*control);
            };
        } else if (auto* input = dynamic_cast<forms::InputElement*>(e); input && input->type() == forms::InputType::File) {
            a.behaviour = [this, input](dom::Element&) { show_file_picker(*input); };
        } else if (auto* input = dynamic_cast<forms::InputElement*>(e)) {
            auto type = input->type();
            if (type == forms::InputType::Checkbox || type == forms::InputType::Radio) {
                // What was checked before, to put back if it's cancelled.
                auto before = std::make_shared<std::vector<std::pair<forms::InputElement*, bool>>>();
                a.pre = [input, before](dom::Element&) {
                    for (forms::InputElement* r : input->radio_group()) before->push_back({r, r->checked()});
                    input->set_checked(input->type() == forms::InputType::Checkbox ? !input->checked() : true);
                };
                a.canceled = [before](dom::Element&) {
                    for (auto [r, checked] : *before) r->set_checked(checked);
                };
                a.behaviour = [this, input, before](dom::Element&) {
                    input->user_validity = true;
                    bool was = false;
                    for (auto [r, checked] : *before)
                        if (r == input) was = checked;
                    if (input->is_connected() && was != input->checked()) fire_input_and_change(*input);
                };
            } else if (type == forms::InputType::Submit || type == forms::InputType::Reset) {
                a.behaviour = [this, input](dom::Element&) { submit_or_reset(input->form_owner(), input); };
            }
        } else if (auto* button = dynamic_cast<forms::ButtonElement*>(e)) {
            a.behaviour = [this, button](dom::Element&) {
                if (button->type() != forms::ButtonElement::Type::Button) submit_or_reset(button->form_owner(), button);
            };
        }
        return a;
    }

    void submit_or_reset(forms::FormElement* form, dom::Element* button) {
        if (!form) return;
        if (forms::is_submit_button(*button)) submit_form(*form, button, false);
        else reset_form(*form);
    }

    void fire_input_and_change(dom::Element& e) {
        bindings::Event* input = new_event(bindings::kInfo_Event, u"input", true, false);
        input->composed = true;
        bindings::dispatch(*input, e);
        bindings::fire(u"change", e, true);
    }

    // An edit to a text control: beforeinput, which can cancel it, the
    // edit, and input if the text changed.
    void edit(forms::TextControl& control, const char16_t* input_type, std::optional<std::u16string> data,
              const std::function<void()>& change) {
        bindings::Event* before = new_event(bindings::kInfo_InputEvent, u"beforeinput", true, true);
        before->input_type = input_type;
        before->data = data;
        if (!bindings::dispatch(*before, control) || doc()->focused() != &control) return;
        std::u32string old = control.text();
        change();
        if (control.text() == old) return;
        bindings::Event* input = new_event(bindings::kInfo_InputEvent, u"input", true, false);
        input->input_type = input_type;
        input->data = data;
        bindings::dispatch(*input, control);
    }

    // change, when a text control's value differs from when it was
    // focused or last fired change.
    void commit_change(dom::Element* element) {
        if (!change_base_ || change_base_->first != element) return;
        auto* control = as_text_control(element);
        if (!control || control->value() == change_base_->second) return;
        change_base_->second = control->value();
        bindings::fire(u"change", *control, true);
    }

    // The page's style sheets in tree order: each <style>'s text, and
    // each <link rel=stylesheet>, fetched once and waited for. One that
    // fails to load is skipped. Each is parsed once: a <style>'s by its
    // text, as Blink's StyleEngine caches them, a link's by its URL.
    std::vector<const css::StyleSheet*> load_style_sheets(const dom::Document& document) {
        std::vector<const css::StyleSheet*> sheets;
        std::vector<const dom::Node*> stack{&document};
        while (!stack.empty()) {
            const dom::Node* node = stack.back();
            stack.pop_back();
            for (auto it = node->children().rbegin(); it != node->children().rend(); ++it) stack.push_back(*it);
            const dom::Element* e = node->as_element();
            if (!e) continue;
            if (e->is_html(U"style")) {
                std::u32string text;
                for (const dom::Node* child : e->children())
                    if (child->type() == dom::Node::Type::Text) text += static_cast<const dom::Text*>(child)->data;
                auto [cached, added] = inline_sheets_.try_emplace(text);
                if (added) {
                    cached->second = css::make_style_sheet(text, css::Origin::Author);
                    cached->second.base_url = document.url().serialise();
                }
                sheets.push_back(&cached->second);
            } else if (e->is_html(U"link") && has_token(e->attribute(U"rel").value_or(U""), U"stylesheet")) {
                auto href = e->attribute(U"href");
                auto url = href ? net::parse_url(*href, &document.url()) : std::nullopt;
                if (!url) continue;
                auto [cached, added] = linked_sheets_.try_emplace(url->serialise());
                if (added) {
                    // As HTML fetches a style sheet: no-cors, with credentials.
                    net::Request request;
                    request.url = *url;
                    request.origin = net::serialise_origin(document.url());
                    request.destination = net::Destination::Style;
                    request.mode = net::Mode::NoCors;
                    request.credentials = net::Credentials::Include;
                    try {
                        net::Response response = fetch(request);
                        if (response.status >= 200 && response.status <= 299) {
                            std::string_view body = response.body;
                            if (body.starts_with("\xEF\xBB\xBF")) body.remove_prefix(3);
                            cached->second = css::make_style_sheet(util::utf8_decode(body), css::Origin::Author);
                            cached->second->base_url = response.url.serialise();
                        }
                    } catch (const net::NetworkError&) {
                    }
                }
                if (cached->second) sheets.push_back(&*cached->second);
            }
        }
        return sheets;
    }

    // Whether a space-separated attribute value has a token, ignoring
    // ASCII case, as rel's are compared.
    static bool has_token(const std::u32string& value, std::u32string_view token) {
        size_t start = 0;
        while (start < value.size()) {
            size_t end = value.find_first_of(U" \t\n\f\r", start);
            if (end == std::u32string::npos) end = value.size();
            std::u32string_view word(value.data() + start, end - start);
            if (word.size() == token.size() &&
                std::equal(word.begin(), word.end(), token.begin(), [](char32_t a, char32_t b) {
                    auto lower = [](char32_t c) { return c >= 'A' && c <= 'Z' ? c + 0x20 : c; };
                    return lower(a) == lower(b);
                }))
                return true;
            start = end + 1;
        }
        return false;
    }

    // As Chrome shows an error page in the tab, here the error is the page.
    static std::u32string error_page(const std::string& message) {
        std::u32string escaped;
        for (char32_t c : util::utf8_decode(message)) {
            if (c == '&')
                escaped += U"&amp;";
            else if (c == '<')
                escaped += U"&lt;";
            else
                escaped += c;
        }
        return U"<!doctype html><title>Can't load the page</title><p>tinybrowser: " + escaped;
    }

    // ---- Style, layout and paint ----

    void build() {
        if (!doc()) return;
        // Made here when a script needs style while the page is parsed.
        if (!style_engine_) style_engine_ = std::make_unique<css::StyleEngine>(*doc());
        auto sheets = load_style_sheets(*doc());
        font_faces_.update(sheets);
        style_engine_->set_time(now_ms());
        style_engine_->update(sheets, css::MediaValues{width_, height_, reduced_motion_});
        // Their events, fired in a task.
        for (const css::AnimationEvent& e : style_engine_->take_animation_events())
            if (script_host_) script_host_->queue_task([e] { bindings::fire_animation_event(e); });
        boxes_ = layout::build_box_tree(*doc(), styles(), style_engine_->pseudo_styles(), std::move(boxes_), generated_);
        if (boxes_) layout::layout_tree(*boxes_, width_, height_);
        load_lazy_images();
    }

    // loading="lazy" images whose boxes come within Blink's margin of
    // the viewport load, as the spec's lazy load intersection observer
    // finds them. The margin is Blink's for an unknown connection.
    void load_lazy_images() {
        constexpr double kLazyLoadingMargin = 3000;
        std::vector<images::ImageElement*> near;
        forms::each_element(*doc(), [&](dom::Element& e) {
            auto* image = dynamic_cast<images::ImageElement*>(&e);
            if (!image || image->pending != images::ImageElement::Pending::Lazy) return;
            const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, *image) : nullptr;
            if (!box) return;
            paint::Rect at = layout::page_rect(*box);
            if (at.y + at.height >= scroll_y_ - kLazyLoadingMargin && at.y <= scroll_y_ + height_ + kLazyLoadingMargin)
                near.push_back(image);
        });
        for (images::ImageElement* image : near) script_host_->resume_lazy_load(*image);
    }

    void paint() {
        display_list_.clear();
        if (!boxes_) return;
        std::optional<paint::EditingPaint> editing;
        if (forms::TextControl* control = as_text_control(doc()->focused()))
            if (const layout::BlockBox* editor = editor_box(*control))
                editing = paint::EditingPaint{editor, control->selection.start(), control->selection.end(), caret_on_};
        display_list_ = paint::paint_tree(*boxes_, width_, height_, editing ? &*editing : nullptr);
        paint_popup();
        paint_bubble();
    }

    // The caret's blink: the same layout, painted again.
    void repaint() {
        paint();
        send_display_list(false);
    }

    // After a change: lay out again, with the caret on.
    void changed() {
        caret_on_ = true;
        send_frame(false);
    }

    const layout::BlockBox* editor_box(const forms::TextControl& control) const {
        if (!boxes_ || !control.inner_editor()) return nullptr;
        return layout::box_for(*boxes_, *control.inner_editor());
    }

    // The most a textarea's text can scroll: its height past the
    // textarea's padding box.
    double max_scroll_y(const forms::TextAreaElement& textarea) const {
        const layout::BlockBox* editor = editor_box(textarea);
        const layout::BlockBox* host = boxes_ ? layout::box_for(*boxes_, textarea) : nullptr;
        if (!editor || !host) return 0;
        double visible = host->height - host->border[css::kTop] - host->border[css::kBottom];
        return std::max(0.0, editor->height + host->padding[css::kTop] + host->padding[css::kBottom] - visible);
    }

    // Scrolls the focused text control so its caret is in view: true if
    // it scrolled.
    bool keep_caret_in_view() {
        forms::TextControl* control = as_text_control(doc()->focused());
        if (!control) return false;
        size_t length = control->text().size();
        control->selection.anchor = std::min(control->selection.anchor, length);
        control->selection.focus = std::min(control->selection.focus, length);
        const layout::BlockBox* editor = editor_box(*control);
        if (!editor) return false;
        layout::CaretRect caret = layout::caret_rect(*editor, control->selection.focus);
        double before_x = control->scroll_x, before_y = control->scroll_y;
        if (control->single_line()) {
            paint::Rect at = layout::page_rect(*editor);
            double left = at.x, right = at.x + at.width;
            if (caret.x < left) control->scroll_x -= left - caret.x;
            else if (caret.x + 1 > right) control->scroll_x += caret.x + 1 - right;
            // Never scrolled past the text's end.
            double text_right = left;
            for (const auto& line : editor->lines)
                for (const auto& f : line.fragments) text_right = std::max(text_right, at.x + f.x + f.width);
            double most = std::max(0.0, text_right + control->scroll_x + 1 - right);
            control->scroll_x = std::clamp(control->scroll_x, 0.0, most);
        } else if (const layout::BlockBox* host = layout::box_for(*boxes_, *control)) {
            paint::Rect at = layout::page_rect(*host);
            double top = at.y + host->border[css::kTop] + host->padding[css::kTop];
            double bottom = at.y + host->height - host->border[css::kBottom] - host->padding[css::kBottom];
            if (caret.y < top) control->scroll_y -= top - caret.y;
            else if (caret.y + caret.height > bottom) control->scroll_y += caret.y + caret.height - bottom;
            control->scroll_y =
                std::clamp(control->scroll_y, 0.0, max_scroll_y(*static_cast<forms::TextAreaElement*>(control)));
        }
        bool scrolled = control->scroll_x != before_x || control->scroll_y != before_y;
        if (scrolled) control->scroll_changed();
        return scrolled;
    }

    // ---- Focus ----

    bool focusable(const dom::Element& e) const { return renderer::focusable(e, styles()); }

    // The focus update steps: change and blur where it was, then focus
    // where it goes; a blur listener that moves focus wins.
    void move_focus(dom::Element* element, bool from_keyboard) {
        dom::Element* old = doc()->focused();
        caret_on_ = true;
        if (old == element) return;
        if (old) {
            // Leaving a control after editing it is when its user validity
            // starts to count.
            if (auto* control = as_text_control(old); control && control->edited_by_user()) control->user_validity = true;
            commit_change(old);
            change_base_.reset();
            doc()->set_focus(nullptr, false);
            bindings::Event* blur = new_event(bindings::kInfo_FocusEvent, u"blur", false, false);
            blur->related_target = element;
            bindings::dispatch(*blur, *old);
            bindings::Event* out = new_event(bindings::kInfo_FocusEvent, u"focusout", true, false);
            out->related_target = element;
            bindings::dispatch(*out, *old);
            if (doc()->focused()) return;
        }
        if (!element || !element->is_connected()) return;
        // :focus-visible: always for what takes typing, else only from
        // the keyboard.
        doc()->set_focus(element, from_keyboard || as_text_control(element));
        if (auto* control = as_text_control(element)) change_base_ = {element, control->value()};
        bindings::Event* focus = new_event(bindings::kInfo_FocusEvent, u"focus", false, false);
        focus->related_target = old;
        bindings::dispatch(*focus, *element);
        bindings::Event* in = new_event(bindings::kInfo_FocusEvent, u"focusin", true, false);
        in->related_target = old;
        bindings::dispatch(*in, *element);
    }

    void tab(bool backward) {
        dom::Element* element = renderer::tab_target(*doc(), styles(), backward);
        if (!element) return;
        move_focus(element, true);
        if (doc()->focused() != element) return;
        // Tabbing into a text control selects its text, as macOS fields do.
        if (forms::TextControl* control = as_text_control(element))
            control->selection = {0, control->text().size()};
        reveal(*element);
    }

    void autofocus() {
        if (dom::Element* found = renderer::autofocus_target(*doc(), styles())) move_focus(found, true);
    }

    void reveal(const dom::Element& element) {
        build();
        if (const layout::BlockBox* box = boxes_ ? layout::box_for(*boxes_, element) : nullptr) {
            paint::Rect at = layout::page_rect(*box);
            double top = at.y - 8, bottom = at.y + at.height + 48;
            after_frame_.push_back([this, top, bottom] { host_.ScrollIntoView(top, bottom); });
        }
        rendering_needed();
    }

    // ---- Commands ----

    void run_command(const std::string& name) {
        if (popup_) {
            popup_command(name);
            return;
        }
        if (name == "insertTab:" || name == "insertBacktab:") {
            tab(name == "insertBacktab:");
            return;
        }
        if (name == "cancelOperation:") return;
        dom::Element* focused = doc()->focused();
        if (forms::TextControl* control = as_text_control(focused)) {
            text_command(*control, name);
            return;
        }
        if (auto* select = dynamic_cast<forms::SelectElement*>(focused)) {
            if (name == "moveUp:" || name == "moveDown:") step_select(*select, name == "moveUp:" ? -1 : 1);
            else if (name == "insertNewline:") open_popup(*select);
            return;
        }
        // Enter clicks a button or follows a link.
        if (name == "insertNewline:" && focused) {
            auto* input = dynamic_cast<forms::InputElement*>(focused);
            if (is_link(*focused) || dynamic_cast<forms::ButtonElement*>(focused) || (input && input->is_button()))
                fire_click(*focused, 0, 0, 0, true);
        }
    }

    // A form's interactive validation: invalid at each control that
    // fails, and the first whose event isn't cancelled reported. False
    // if any failed.
    bool interactively_validate(forms::FormElement& form) {
        std::vector<forms::Control*> invalid;
        for (forms::Control* control : forms::listed_elements(form)) {
            control->user_validity = true;
            if (forms::is_candidate(*control) && !forms::validity(*control).valid()) invalid.push_back(control);
        }
        forms::Control* reported = nullptr;
        for (forms::Control* control : invalid)
            if (bindings::fire(u"invalid", *control, false, true) && !reported) reported = control;
        if (reported && reported->is_connected()) report_validity(*reported);
        return invalid.empty();
    }

    // Enter in a field: change, then a click on the form's default
    // button, or with no submit button, submitting it if it has at most
    // one field that blocks implicit submission.
    void implicit_submit(forms::Control& field) {
        commit_change(&field);
        forms::FormElement* form = field.form_owner();
        if (!form) return;
        int blocking = 0;
        for (forms::Control* control : forms::listed_elements(*form)) {
            if (forms::is_submit_button(*control)) {
                fire_click(*control, 0, 0, 0, true);
                return;
            }
            if (auto* input = dynamic_cast<forms::InputElement*>(control); input && input->is_text_field()) blocking++;
        }
        if (blocking <= 1) submit_form(*form, nullptr, false);
    }

    // ---- Typing in a text control ----

    // The input event's inputType for an editing command, as Blink's
    // InputTypeFromCommandType gives it; null for one that doesn't edit.
    static const char16_t* input_type_of(const std::string& name, bool range) {
        if (name == "deleteBackward:" || name == "deleteBackwardByDecomposingPreviousCharacter:")
            return u"deleteContentBackward";
        if (name == "deleteForward:") return u"deleteContentForward";
        if (name == "deleteWordBackward:") return range ? u"deleteContentBackward" : u"deleteWordBackward";
        if (name == "deleteWordForward:") return range ? u"deleteContentForward" : u"deleteWordForward";
        if (name == "deleteToBeginningOfLine:") return range ? u"deleteContentBackward" : u"deleteSoftLineBackward";
        if (name == "deleteToEndOfLine:") return range ? u"deleteContentForward" : u"deleteSoftLineForward";
        if (name == "deleteToBeginningOfParagraph:") return u"deleteHardLineBackward";
        if (name == "deleteToEndOfParagraph:") return u"deleteHardLineForward";
        if (name == "insertNewline:" || name == "insertLineBreak:" || name == "insertNewlineIgnoringFieldEditor:")
            return u"insertLineBreak";
        return nullptr;
    }

    void text_command(forms::TextControl& control, const std::string& name) {
        auto* input = dynamic_cast<forms::InputElement*>(&control);
        bool password = input && input->type() == forms::InputType::Password;
        if (name == "copy:" || name == "cut:") {
            if (password || control.selection.collapsed()) return;
            host_.SetClipboardText(editing::selected_text(control));
            if (name == "cut:") edit(control, u"deleteByCut", std::nullopt, [&] { editing::insert_text(control, U""); });
        } else if (name == "paste:") {
            std::u32string text = host_.ClipboardText();
            edit(control, u"insertFromPaste", u16(text), [&] { editing::insert_text(control, text); });
        } else if (control.single_line() && (name == "insertNewline:" || name == "insertLineBreak:")) {
            implicit_submit(control);
        } else {
            editing::Geometry geometry{
                [&](size_t offset, double& x, double& y, double& height) {
                    const layout::BlockBox* editor = editor_box(control);
                    layout::CaretRect r = editor ? layout::caret_rect(*editor, offset) : layout::CaretRect{0, 0, 0};
                    x = r.x;
                    y = r.y;
                    height = r.height;
                },
                [&](double x, double y) -> size_t {
                    const layout::BlockBox* editor = editor_box(control);
                    return editor ? layout::offset_at(*editor, x, y) : 0;
                }};
            if (const char16_t* type = input_type_of(name, !control.selection.collapsed()))
                edit(control, type, std::nullopt, [&] { editing::run_command(control, name, geometry); });
            else
                editing::run_command(control, name, geometry);
        }
    }

    // ---- The select drop-down and the validation bubble ----

    void open_popup(forms::SelectElement& select) {
        if (auto popup = renderer::SelectPopup::open(select)) popup_ = std::move(popup);
    }

    void choose(size_t row) {
        if (popup_->choose(row)) fire_input_and_change(*popup_->select);
    }

    void popup_command(const std::string& name) {
        if (name == "moveUp:" || name == "moveDown:") {
            popup_->step_highlight(name == "moveUp:" ? -1 : 1);
        } else if (name == "insertNewline:") {
            if (popup_->rows[popup_->highlighted].option) choose(popup_->highlighted);
            popup_.reset();
        } else if (name == "cancelOperation:") {
            popup_.reset();
        }
    }

    void step_select(forms::SelectElement& select, int direction) {
        if (renderer::step_select(select, direction)) fire_input_and_change(select);
    }

    void paint_popup() {
        if (!popup_) return;
        const layout::BlockBox* box = layout::box_for(*boxes_, *popup_->select);
        if (!box) {
            popup_.reset();
            return;
        }
        popup_->paint(*box, scroll_y_, height_, display_list_);
    }

    void paint_bubble() {
        if (!bubble_) return;
        if (const layout::BlockBox* box = layout::box_for(*boxes_, *bubble_->control)) bubble_->paint(*box, display_list_);
    }

    ipc::RendererHostRemote host_;
    int navigation_ = 0;  // the latest navigation asked for
    int generation_ = 0;  // which load: tasks for an older one do nothing
    std::unique_ptr<bindings::ScriptHost> script_host_;
    std::unique_ptr<dom::Document> document_;
    std::map<std::string, std::optional<css::StyleSheet>> linked_sheets_;  // by URL
    std::map<std::u32string, css::StyleSheet> inline_sheets_;            // by text
    bool render_scheduled_ = false;
    std::string title_;
    std::unique_ptr<css::StyleEngine> style_engine_;
    std::unique_ptr<layout::BlockBox> boxes_;
    paint::DisplayList display_list_;
    double width_ = 0, height_ = 0;
    double scroll_y_ = 0;  // the window's, as it last said
    bool reduced_motion_ = false;
    bool resize_scheduled_ = false;
    css::MouseCursor cursor_ = css::MouseCursor::Default;
    std::u16string tooltip_;
    // User activations so far, and how many there had been when the page
    // last used its history-action activation (HTML 6.4.3).
    int activations_ = 0;
    std::chrono::steady_clock::time_point last_activation_;
    std::optional<Drag> drag_;
    dom::Element* drag_candidate_ = nullptr;
    double press_x_ = 0, press_y_ = 0;
    int history_action_consumed_ = 0;
    std::set<paint::FontId> sent_fonts_;
    std::set<int> sent_web_fonts_;
    fonts::FontFaces font_faces_;
    layout::GeneratedTexts generated_;
    std::set<paint::ImageId> sent_images_;
    // Scrolls wait to go after the next frame, as the browser clamps them
    // to the last frame's height.
    std::vector<std::function<void()>> after_frame_;
    bool caret_on_ = true;
    std::optional<double> tick_at_;  // when the frame clock next ticks
    dom::Element* down_target_ = nullptr;      // what the mouse went down on
    int clicks_ = 0;
    bool shift_ = false;
    forms::TextControl* selecting_ = nullptr;  // being drag-selected in
    // The focused text control and its value when focused or when it
    // last fired change.
    std::optional<std::pair<dom::Element*, std::u32string>> change_base_;
    std::set<dom::Element*> clicking_;  // click() in progress
    // Copies of the browser's storage areas: local or session, and origin.
    std::map<std::pair<bool, std::string>, storage::Area> storage_;
    std::optional<renderer::SelectPopup> popup_;
    std::optional<renderer::ValidationBubble> bubble_;
};

}  // namespace

namespace renderer {

namespace {

constexpr const char* kSandboxProfile =
#include "build/renderer/renderer_sb.inc"
    ;

// From here on the process can't open files, sockets or windows; what's
// already open, such as fd 3 and the terminal, still works.
void enter_sandbox() {
    std::string profile = kSandboxProfile;
    const char* home = std::getenv("HOME");
    std::string param = "(param \"HOME\")";
    if (size_t at = profile.find(param); at != std::string::npos)
        profile.replace(at, param.size(), "\"" + std::string(home ? home : "/var/empty") + "\"");
    char* error = nullptr;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (sandbox_init(profile.c_str(), 0, &error) != 0) {
        std::fprintf(stderr, "tinybrowser: the renderer's sandbox failed: %s\n", error ? error : "");
        _exit(1);
    }
#pragma clang diagnostic pop
}

}  // namespace

[[noreturn]] void run(bool print_bytecode) {
    enter_sandbox();
    js::g_print_bytecode = print_bytecode;
    // The browser gave its end of the socket as fd 3.
    std::shared_ptr<ipc::Channel> channel = ipc::Channel::open(3);
    // The browser closed it, or is gone: there's no page left to show.
    channel->set_closed_handler([](bool) { _exit(0); });
    static RendererImpl renderer(channel);
    ipc::bind(*channel, renderer);
    dispatch_main();
}

}  // namespace renderer
