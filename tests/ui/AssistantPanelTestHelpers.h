#pragma once

// Helpers for the bucket-E tests that drive the live "Smatchet Assistant" panel and its message box
// (ai_chat_panel.test.cpp, ai_composer.test.cpp). UI thread only: every one of them runs inside a TestFunc.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AiTypes.h"
#include "IconsFontAwesome6.h" // ICON_FA_TRASH — mirrors the production header-button label
#include "SmatchetChatPersistWorker.h"
#include "SmatchetImGuiFonts.h" // SmatchetAreFaIconsLoaded
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"

#include <string>
#include <utility>

namespace assistant_ui_test {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

inline bool WindowIsLive(const char* title) {
    const ImGuiWindow* w = ImGui::FindWindowByName(title);
    return w != nullptr && w->Active;
}

// The first (user) turn's content — asserted verbatim by the copy-to-clipboard scenario.
const char* const kFirstTurnContent = "smatchet test question";

// Seed `turnCount` in-memory chat turns (1 → a lone user turn; ≥2 → user + assistant) and mark
// history hydrated so the panel's LoadAiChatMessages hydrate path doesn't overwrite the seed.
// Row-ids are parallel to the history (0 = unpersisted). When `pinFirst` is set the first turn is
// Pinned, which keeps its per-turn action row (Copy / Pin) visible + interactive without a hover
// (showRow = Pinned || wasActive in RenderTurnActionRow). A single pinned turn also sits at
// scroll-top so it's always on-screen — never off-screen-culled — for a stable, findable Copy row.
inline void SeedHistory(int turnCount, bool pinFirst) {
    g_ui.assistantHistory.clear();
    g_ui.assistantHistoryRowIds.clear();
    AiMessage user;
    user.Role = "user";
    user.Content = kFirstTurnContent;
    user.Pinned = pinFirst;
    g_ui.assistantHistory.push_back(user);
    if (turnCount >= 2) {
        AiMessage assistant;
        assistant.Role = "assistant";
        assistant.Content = "smatchet test answer";
        g_ui.assistantHistory.push_back(assistant);
    }
    g_ui.assistantHistoryRowIds.assign(g_ui.assistantHistory.size(), 0);
    g_ui.assistantHistoryHydrated = true;
}

// Open the LIVE "Smatchet Assistant" panel (history must already be seeded), wait for the window to
// go live, then settle several frames so the dockspace docks the panel into its sidebar and the
// history child lays out its turns — interacting before it settles races the layout (the dock-swap
// test uses the same 6-frame wait). Returns true on success. The caller saves + restores the
// mutated g_ui flags for teardown (assistantPanelOpen, cfg.WhisperSetupCompleted).
inline bool OpenAssistantPanel(ImGuiTestContext* ctx) {
    // Suppress the first-run ##WhisperSetupBanner, which floats over the panel header and swallows
    // the header-button clicks on a clean profile.
    g_ui.cfg.WhisperSetupCompleted = true;
    g_ui.assistantPanelOpen = true;
    g_ui.requestAssistantFocus = true;
    if (!YieldUntil(ctx, [] { return WindowIsLive("Smatchet Assistant"); })) {
        return false;
    }
    for (int i = 0; i < 6; ++i) {
        ctx->Yield();
    }
    return WindowIsLive("Smatchet Assistant");
}

// Open the panel and make its bottom message input reachable. In the headless dockspace the panel
// docks into a short sidebar that clips the ##AiAssistantInput row off the fold (it never reaches
// the item table). Undock it to a floating window, then make it tall enough for header +
// history + input — a size set on a DOCKED window does nothing, so the undock must come first.
// Returns true once the input item is reachable. Used by the send/keyboard scenarios.
inline bool OpenAssistantPanelWithInput(ImGuiTestContext* ctx) {
    if (!OpenAssistantPanel(ctx)) {
        return false;
    }
    ctx->UndockWindow("Smatchet Assistant");
    // Not with the mouse: a notice that comes up late can lie over the window's corner.
    ctx->WindowFocus("Smatchet Assistant");
    ImGui::SetWindowSize("Smatchet Assistant", ImVec2(520.0f, 700.0f), ImGuiCond_Always);
    ctx->Yield(2);
    ctx->SetRef("Smatchet Assistant");
    return YieldUntil(ctx, [&] { return ctx->ItemExists("**/##AiAssistantInput"); }, 60);
}

const char* const kAiInputRef = "**/##AiAssistantInput";

// The g_ui fields the message-box cases change, put back by FinishMessageBoxCase.
struct MessageBoxCaseState {
    bool Open = false;
    bool WhisperSetup = false;
    bool InFlight = false;
};

// Empties the message box through the widget. Writing the model string does not empty it: the panel
// copies the widget's own buffer back over the model every frame.
inline bool ClearMessageBox(ImGuiTestContext* ctx) {
    if (g_ui.assistantInputBuf.empty()) {
        return true; // the model mirrors the widget, so nothing is typed there
    }
    ctx->ItemInput(kAiInputRef);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiKey_Delete);
    return YieldUntil(ctx, [] { return g_ui.assistantInputBuf.empty(); }, 60);
}

// Takes the caret out of every field without a key press or a click.
inline void DropCaret(ImGuiTestContext* ctx) {
    ImGui::ClearActiveID();
    ctx->Yield(2);
}

// Opens the panel with the message box reachable, empty and without the caret. Returns false when
// the box cannot be reached; the caller still calls FinishMessageBoxCase.
inline bool StartMessageBoxCase(ImGuiTestContext* ctx, MessageBoxCaseState& saved) {
    saved.Open = g_ui.assistantPanelOpen;
    saved.WhisperSetup = g_ui.cfg.WhisperSetupCompleted;
    saved.InFlight = g_ui.assistantInFlight;
    g_ui.assistantInFlight = false;
    // The app's start-up notifications can cover the corner that resizes the panel.
    SmatchetToastManager::Instance().DismissAllLive();
    SeedHistory(/*turnCount=*/1, /*pinFirst=*/false);
    if (!OpenAssistantPanelWithInput(ctx)) {
        return false;
    }
    if (!ClearMessageBox(ctx)) {
        return false;
    }
    DropCaret(ctx);
    return true;
}

inline void FinishMessageBoxCase(ImGuiTestContext* ctx, const MessageBoxCaseState& saved, bool boxReachable) {
    g_ui.assistantInFlight = false;
    if (boxReachable && WindowIsLive("Smatchet Assistant")) {
        ctx->SetRef("Smatchet Assistant");
        ClearMessageBox(ctx);
        DropCaret(ctx);
    }
    g_ui.assistantHistory.clear();
    g_ui.assistantHistoryRowIds.clear();
    g_ui.assistantPanelOpen = saved.Open;
    g_ui.cfg.WhisperSetupCompleted = saved.WhisperSetup;
    g_ui.assistantInFlight = saved.InFlight;
    ctx->Yield();
}

// Types `text` into the message box (the caret enters an empty box) and waits for it to land.
inline bool TypeIntoMessageBox(ImGuiTestContext* ctx, const char* text) {
    const ImGuiID box = ctx->ItemInfo(kAiInputRef).ID;
    if (box == 0 || ImGui::GetActiveID() != box) {
        ctx->ItemInput(kAiInputRef);
    }
    ctx->KeyChars(text);
    const std::string want(text);
    return YieldUntil(ctx, [&] { return g_ui.assistantInputBuf == want; }, 90);
}

/// Click the header clear button, mirroring its production label (FA trash glyph when the icon font
/// is loaded, else the "Clear" text fallback). The conversation is gone at once; true when it is.
inline bool ClickClearChat(ImGuiTestContext* ctx, const char* panelRef) {
    ctx->SetRef(panelRef);
    const std::string clearRef =
        SmatchetAreFaIconsLoaded() ? std::string("**/") + ICON_FA_TRASH : std::string("**/Clear");
    ctx->ItemClick(clearRef.c_str());
    return YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); });
}

/// Has the worker delete the saved chat. It runs in order with the writes before it; nothing waits for it here.
inline void QueuePersistedChatPurge() {
    smatchet::ai::chat_persist::Op clearOp;
    clearOp.kind = smatchet::ai::chat_persist::OpKind::ClearAll;
    smatchet::ai::chat_persist::Enqueue(std::move(clearOp));
}

/// The same, and lets the worker flush it, so persisted rows from a prior run / sibling can't pollute the
/// round-trip probe.
inline void PurgePersistedChat(ImGuiTestContext* ctx) {
    QueuePersistedChatPurge();
    for (int i = 0; i < 30; ++i) {
        ctx->Yield();
    }
}

} // namespace assistant_ui_test

#endif // SMATCHET_BUILD_UI_TESTS
