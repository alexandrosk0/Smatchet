#pragma once

// Waiting for an item, with the item named when it never shows up. A wrong reference otherwise surfaces as a
// bare `popupOpen == false`, which does not say which item was looked for.

#include "imgui_te_context.h"

namespace smatchet_tests {

/** Yield until `ref` is submitted, for at most `maxTries` lookups (a wildcard lookup takes several frames). False, and
 * a test error naming the reference, when it never is. False at once when the test already has an error: the engine
 * then finds no item at all, and naming this one would mislead. */
inline bool RequireItem(ImGuiTestContext* ctx, const char* ref, int maxTries = 60) {
    if (ctx->IsError()) {
        return false;
    }
    for (int i = 0; i < maxTries; ++i) {
        if (ctx->ItemExists(ref)) {
            return true;
        }
        ctx->Yield();
    }
    IM_ERRORF("item not found in %d lookups: \"%s\"", maxTries, ref);
    return false;
}

} // namespace smatchet_tests
