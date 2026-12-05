#pragma once

#include "dom/node.h"

namespace bindings {

// A close request, as Escape makes (HTML 6.10): the topmost modal
// dialog is sent cancel, which it may cancel only when the page has
// history-action activation, and is closed unless it did: Cancelled,
// which uses that activation up.
enum class CloseRequest { None, Cancelled, Closed };
CloseRequest close_request(dom::Document& document, bool can_prevent_close);

}  // namespace bindings
