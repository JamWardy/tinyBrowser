#pragma once

// The dialog element's state (HTML 4.11.4); its methods, which fire
// events and move focus, are the bindings' (bindings/dialogs.cpp).

#include <string>

#include "dom/node.h"

namespace dialog {

class DialogElement : public dom::Element {
public:
    using Element::Element;

    // Shown with showModal(), until closed.
    bool is_modal = false;
    dom::Element* previously_focused = nullptr;
    std::u32string return_value;
    // Its close watcher is firing cancel, so another close request does
    // nothing.
    bool running_cancel_action = false;

    // Its removing steps: out of the top layer, and no longer modal.
    void left_top_layer_on_removal() override { is_modal = false; }
};

}  // namespace dialog
