// views_on_disk.h — what the views file holds, for bucket-E tests on what a change to a view saves.
#pragma once

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Config/ConfigManager.h"
#include "Views.h"

#include "imgui_te_context.h"

#include <chrono>
#include <string>

namespace views_test {

// Yields until `pred` holds, for up to `seconds` of real time: disk writes are debounced on the real clock.
template <typename Pred> bool WaitWallClock(ImGuiTestContext* ctx, Pred pred, int seconds = 5) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < until) {
        for (int i = 0; i < 10; ++i) {
            ctx->Yield();
        }
        if (pred()) {
            return true;
        }
    }
    return false;
}

// The view as smatchet_views.json holds it; an empty Id when it is not there.
inline ViewDefinition ViewOnDisk(const std::string& id) {
    const PersistentViewsFile file = ConfigManager::LoadPersistentViewsFromDisk();
    for (const auto& backend : file.Backends) {
        for (const ViewDefinition& view : backend.second.Views) {
            if (view.Id == id) {
                return view;
            }
        }
    }
    return ViewDefinition();
}

} // namespace views_test

#endif // SMATCHET_BUILD_UI_TESTS
