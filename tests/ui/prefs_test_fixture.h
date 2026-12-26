// prefs_test_fixture.h — shared helpers for bucket-E tests that drive the live Preferences window.
//
// Two traps cost every new Preferences test the same hours:
//
//  1. Preferences is a docked window. `beginPreferencesWindow` consumes
//     `g_ui.requestPreferencesFocus` in one frame, and one frame without it can lose the
//     tab: Begin() returns false and the whole body, every widget under test, stops being
//     submitted. ItemExists / ItemClick / ItemInfo yield frames internally, so arming from
//     the test coroutine is not enough. Call ArmPreferencesFrame() from the test's GuiFunc,
//     which runs on every frame while the test is active.
//  2. An open "Update Available" modal owns NavWindow and nulls HoveredWindow, so no widget
//     under it, floating replica windows included, can be hovered, clicked or activated.
//     The drivers turn the update check off (SMATCHET_UPDATE_CHECK=0); a run without a
//     driver does not, so a test that clicks also calls DismissAppUpdateModal().
#pragma once

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "SmatchetUiSession.h"
#if defined(SMATCHET_WITH_MCP)
#include "McpServerStatus.h"
#include "PluginHost.h"
#include "SmatchetDefaults.h"
#endif

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName
#include "imgui_te_context.h"

namespace prefs_test {

/// Yield until `pred()` holds, for at most `maxFrames` frames. False when it never did.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

/// True when the window was submitted this frame (a hidden dock tab is not).
inline bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

/// Close the update-available modal: BeginPopupModal closes on a false p_open.
inline void DismissAppUpdateModal() { g_ui.appUpdateModalOpen = false; }

/// Expand every section. The collapsed set is persisted, and a collapsed section never
/// runs its body, which reads as "the widget does not exist". The loaded latch stops the
/// lazy re-parse from putting the set back.
inline void ExpandAllPreferencesSections() {
    g_ui.prefsCollapsedSections.clear();
    g_ui.prefsCollapsedLoaded = true;
}

/// Keep the Preferences body and its widgets reachable for one frame. For GuiFunc.
inline void ArmPreferencesFrame() {
    g_ui.requestPreferencesFocus = true;
    ExpandAllPreferencesSections();
    DismissAppUpdateModal();
}

/// Open Preferences the way the Windows menu does and wait until its body draws.
/// Leaves the test's ref on the Preferences window.
inline bool OpenPreferences(ImGuiTestContext* ctx) {
    g_ui.showPreferences = true;
    g_ui.requestPreferencesFocus = true;
    ctx->SetRef("Preferences");
    return YieldUntil(ctx, [] {
        g_ui.requestPreferencesFocus = true;
        return WindowIsLive("Preferences");
    });
}

// The window's save (the modal's Save & Sync button, Ctrl+S) re-applies the MCP settings to the
// plugin host. This spawned app serves the test driver over an MCP server the command line forced
// on, which the profile's config knows nothing about; re-applying that config as it stands would
// stop the server the whole run is driven through. Describe the running server in the config
// first, so the re-apply finds nothing to change. Only while the window is closed: it loads its
// MCP buffers from cfg on open, and an open window would read the change as an unsaved MCP edit.
inline void DescribeLiveMcpServerInConfig(const AppController* app) {
#if defined(SMATCHET_WITH_MCP)
    g_ui.cfg.McpEnabled = false;
    const PluginHost* host = app->RuntimePluginHost();
    if (host == nullptr) {
        return;
    }
    const McpServerStatus status = host->GetMcpServerStatus();
    if (status.PluginRegistered) {
        g_ui.cfg.McpEnabled = true;
        g_ui.cfg.McpPort = status.ListenPort;
        g_ui.cfg.McpAllowRemote = status.BindHost == SmatchetDefaults::Mcp::kBindAny;
    }
#else
    (void)app;
#endif
}

} // namespace prefs_test

#endif // SMATCHET_BUILD_UI_TESTS
