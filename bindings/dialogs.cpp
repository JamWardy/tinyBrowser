// The dialog element's methods (HTML 4.11.4), and the close requests
// that reach a modal one (HTML 6.10). The toggle events and popovers
// aren't here.

#include "bindings/dialogs.h"

#include "bindings/script_host.h"
#include "build/bindings/impl.h"

namespace bindings {

namespace {

BrowserHooks& hooks() { return current_script_host()->hooks; }

// The dialog focusing steps: the dialog if it has autofocus, else its
// focus delegate, else itself, if it can take focus.
void focus_dialog(dialog::DialogElement& d) {
    dom::Element* control = d.has_attribute(U"autofocus") ? &d : hooks().focus_delegate(d);
    hooks().focus(control ? control : &d);
}

bool shadow_including_inclusive_descendant(const dom::Node* node, const dom::Node& of) {
    for (; node; node = node->flat_parent())
        if (node == &of) return true;
    return false;
}

// Closing the dialog, with a result to set its returnValue to.
void close_dialog(dialog::DialogElement& d, std::optional<std::u32string> result) {
    if (!d.has_attribute(U"open")) return;
    d.remove_attribute(U"open");
    if (d.is_modal) d.document().remove_from_top_layer(d);
    bool was_modal = d.is_modal;
    d.is_modal = false;
    if (result) d.return_value = *result;
    // Focus goes back where it was, if it was in the dialog or the
    // dialog was modal.
    if (dom::Element* previous = d.previously_focused) {
        d.previously_focused = nullptr;
        if (was_modal || shadow_including_inclusive_descendant(d.document().focused(), d)) hooks().focus(previous);
    }
    current_script_host()->queue_task([&d] { fire(u"close", d); });
}

}  // namespace

std::u16string HTMLDialogElement_get_returnValue(dialog::DialogElement& self) { return from_dom(self.return_value); }
void HTMLDialogElement_set_returnValue(dialog::DialogElement& self, std::u16string value) {
    self.return_value = to_dom(value);
}

void HTMLDialogElement_show(dialog::DialogElement& self) {
    if (self.has_attribute(U"open") && !self.is_modal) return;
    if (self.has_attribute(U"open"))
        throw_dom_exception(u"InvalidStateError", u"The dialog is already open as a modal dialog.");
    self.set_attribute(U"open", U"");
    self.previously_focused = self.document().focused();
    focus_dialog(self);
}

// Showing a modal dialog: in the top layer, which blocks the rest of the
// document.
void HTMLDialogElement_showModal(dialog::DialogElement& self) {
    if (self.has_attribute(U"open") && self.is_modal) return;
    if (self.has_attribute(U"open"))
        throw_dom_exception(u"InvalidStateError", u"The dialog is already open as a non-modal dialog.");
    if (!self.is_connected()) throw_dom_exception(u"InvalidStateError", u"The dialog isn't in a document.");
    self.set_attribute(U"open", U"");
    self.is_modal = true;
    self.document().add_to_top_layer(self);
    self.previously_focused = self.document().focused();
    focus_dialog(self);
}

void HTMLDialogElement_close(dialog::DialogElement& self, std::optional<std::u16string> return_value) {
    close_dialog(self, return_value ? std::optional(to_dom(*return_value)) : std::nullopt);
}

CloseRequest close_request(dom::Document& document, bool can_prevent_close) {
    // The topmost modal dialog's close watcher is the one enabled; a
    // non-modal dialog's isn't, its closedby being auto.
    dialog::DialogElement* d = nullptr;
    for (auto it = document.top_layer().rbegin(); it != document.top_layer().rend() && !d; ++it)
        if (auto* candidate = dynamic_cast<dialog::DialogElement*>(*it); candidate && candidate->is_modal) d = candidate;
    if (!d) return CloseRequest::None;
    if (d->running_cancel_action) return CloseRequest::None;
    d->running_cancel_action = true;
    bool go = fire(u"cancel", *d, false, can_prevent_close);
    d->running_cancel_action = false;
    if (!go && can_prevent_close) return CloseRequest::Cancelled;
    close_dialog(*d, std::nullopt);
    return CloseRequest::Closed;
}

}  // namespace bindings
