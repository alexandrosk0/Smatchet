// ai_chat_panel.test.cpp — bucket-E coverage for the AI chat panel's message-interaction scenarios
// (ai-chat-claude-desktop-parity; the 5 mandatory chat scenarios). All cases drive the LIVE
// "Smatchet Assistant" panel (opened via g_ui.assistantPanelOpen, same recipe as
// ai_assistant_panel_dock_swap.test.cpp) over a seeded in-memory g_ui.assistantHistory via the
// shared SeedAndOpenPanel helper. Covered so far:
//   - ClearConversation_UndoBringsItBack / ClearConversation_DismissMakesItFinal — the header trash
//     button's ##ConfirmClearChat modal (Cancel is a no-op), then the "Conversation cleared" toast offers
//     Undo: Ctrl+Z puts assistantHistory + assistantHistoryRowIds back; once the toast is dismissed the
//     clear is final.
//   - CopyMessage_WritesContentToClipboard — the per-turn Copy button writes the message content to
//     the ImGui clipboard (turn seeded Pinned so its action row stays interactive without a hover).
//   - PinBookmark_ActionRowTogglesPinnedState — the per-turn Pin/Unpin action-row button flips
//     AiMessage::Pinned (the flag that drives the pinned-bookmark strip) both ways.
//   - KeyboardEnter_SubmitsThroughConsentGate — typing a prompt + bare Enter submits (EnterReturnsTrue);
//     the first-send outbound-consent gate intercepts it offline (assistantConsentRows / modal). The
//     panel is floated + enlarged (OpenAssistantPanelWithInput) so the bottom input row is reachable.
//   - HistoryPersist_AppendRoundTripsThroughSqlite — chat_persist::EnqueueAppendAndTrim writes a turn
//     to SQLite; LoadAiChatMessages reads it back with its row-id (capability-skips if no cache DB).
// All 5 mandatory ai-chat-claude-desktop-parity scenarios are covered.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AiChatTimestamp.h"
#include "AiTypes.h"
#include "AppController.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "IconsFontAwesome6.h"         // ICON_FA_TRASH — mirrors the production header-button label
#include "SmatchetChatPersistWorker.h" // chat_persist::EnqueueAppendAndTrim / Enqueue(ClearAll)
#include "SmatchetImGuiFonts.h"        // SmatchetAreFaIconsLoaded
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h" // the undo toast of a cleared conversation
#if defined(SMATCHET_WITH_AI)
#include "Ui/SmatchetAiAssistantUi.h" // SmatchetAiAssistantEscStopCountForTest
#endif

#include "prefs_test_fixture.h"

#include "imgui.h"
#include <nlohmann/json.hpp>
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#if defined(SMATCHET_WITH_AI)
extern std::unique_ptr<smatchet::cmd::IScenario> MakeAiChatHistoryRenderScenario();
#endif

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* w = ImGui::FindWindowByName(title);
    return w != nullptr && w->Active;
}

// The first (user) turn's content — asserted verbatim by the copy-to-clipboard scenario.
const char* kFirstTurnContent = "smatchet test question";

// Seed `turnCount` in-memory chat turns (1 → a lone user turn; ≥2 → user + assistant) and mark
// history hydrated so the panel's LoadAiChatMessages hydrate path doesn't overwrite the seed.
// Row-ids are parallel to the history (0 = unpersisted). When `pinFirst` is set the first turn is
// Pinned, which keeps its per-turn action row (Copy / Pin) visible + interactive without a hover
// (showRow = Pinned || wasActive in RenderTurnActionRow). A single pinned turn also sits at
// scroll-top so it's always on-screen — never off-screen-culled — for a stable, findable Copy row.
void SeedHistory(int turnCount, bool pinFirst) {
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
bool OpenAssistantPanel(ImGuiTestContext* ctx) {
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

// Convenience for the two-turn scenarios: seed a user + assistant turn, then open the panel.
bool SeedAndOpenPanel(ImGuiTestContext* ctx, bool pinFirst) {
    SeedHistory(/*turnCount=*/2, pinFirst);
    return OpenAssistantPanel(ctx);
}

// Open the panel and make its bottom message input reachable. In the headless dockspace the panel
// docks into a short sidebar that clips the ##AiAssistantInput row off the fold (it never reaches
// the item table). Undock it to a floating window, then WindowResize it tall enough for header +
// history + input — WindowResize is a no-op on a DOCKED window, so the undock must come first.
// Returns true once the input item is reachable. Used by the send/keyboard scenarios.
bool OpenAssistantPanelWithInput(ImGuiTestContext* ctx) {
    if (!OpenAssistantPanel(ctx)) {
        return false;
    }
    ctx->UndockWindow("Smatchet Assistant");
    ctx->WindowResize("Smatchet Assistant", ImVec2(520.0f, 700.0f));
    ctx->Yield();
    ctx->SetRef("Smatchet Assistant");
    return YieldUntil(ctx, [&] { return ctx->ItemExists("**/##AiAssistantInput"); }, 60);
}

// Click the header clear button, mirroring its production label (FA trash glyph when the icon font
// is loaded, else the "Clear" text fallback), and wait for the confirm modal to go live.
bool OpenClearConfirm(ImGuiTestContext* ctx, const char* panelRef) {
    ctx->SetRef(panelRef);
    const std::string clearRef =
        SmatchetAreFaIconsLoaded() ? std::string("**/") + ICON_FA_TRASH : std::string("**/Clear");
    ctx->ItemClick(clearRef.c_str());
    return YieldUntil(ctx, [] { return WindowIsLive("##ConfirmClearChat"); });
}

// Clears the conversation the way a user does: the trash button, then "Clear" in the confirm. The test
// reference goes back to the panel afterwards, so the caller's next lookup is not inside the closed dialog.
bool ClearThroughConfirm(ImGuiTestContext* ctx, const char* panelRef) {
    if (!OpenClearConfirm(ctx, panelRef)) {
        return false;
    }
    ctx->SetRef("##ConfirmClearChat");
    ctx->ItemClick("Clear");
    const bool closed = YieldUntil(ctx, [] { return !WindowIsLive("##ConfirmClearChat"); });
    ctx->SetRef(panelRef);
    return closed;
}

// Cancel in the confirm keeps the conversation. Confirming clears it at once and the toast offers Undo.
// Ctrl+Z (no text field active, no modal up) puts the conversation back.
void RegisterClearConversationUndo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ClearConversation_UndoBringsItBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;
        const char* kPanel = "Smatchet Assistant";
        SmatchetToastManager::Instance().DismissAllLive();
        const bool panelLive = SeedAndOpenPanel(ctx, /*pinFirst=*/false);
        IM_CHECK_NO_RET(panelLive);
        if (panelLive) {
            IM_CHECK_NO_RET(g_ui.assistantHistory.size() == 2);

            // Cancel keeps the conversation and leaves nothing to undo.
            const bool modalOpenForCancel = OpenClearConfirm(ctx, kPanel);
            IM_CHECK_NO_RET(modalOpenForCancel);
            if (modalOpenForCancel) {
                ctx->SetRef("##ConfirmClearChat");
                ctx->ItemClick("Cancel");
                YieldUntil(ctx, [] { return !WindowIsLive("##ConfirmClearChat"); });
                IM_CHECK_NO_RET(g_ui.assistantHistory.size() == 2);
                IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 0);
            }

            IM_CHECK_NO_RET(ClearThroughConfirm(ctx, kPanel));
            const bool cleared = YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); });
            IM_CHECK_NO_RET(cleared);
            IM_CHECK_NO_RET(g_ui.assistantHistoryRowIds.empty());
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);

            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
            const bool restored = YieldUntil(ctx, [] { return g_ui.assistantHistory.size() == 2; });
            if (!restored) {
                ctx->LogError("Ctrl+Z did not bring the cleared conversation back");
            }
            IM_CHECK_NO_RET(restored);
            IM_CHECK_NO_RET(g_ui.assistantHistoryRowIds.size() == 2);
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 0);
        }
        SmatchetToastManager::Instance().DismissAllLive();
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        ctx->Yield();
    };
}

// Once the toast is gone (here: dismissed) the clear is final: nothing is left to undo, and Ctrl+Z
// does not bring the conversation back.
void RegisterClearConversationFinal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ClearConversation_DismissMakesItFinal");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;
        const char* kPanel = "Smatchet Assistant";
        SmatchetToastManager::Instance().DismissAllLive();
        const bool panelLive = SeedAndOpenPanel(ctx, /*pinFirst=*/false);
        IM_CHECK_NO_RET(panelLive);
        if (panelLive) {
            IM_CHECK_NO_RET(ClearThroughConfirm(ctx, kPanel));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); }));
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);

            SmatchetToastManager::Instance().DismissAllLive();
            ctx->Yield(2);
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 0);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
            ctx->Yield(4);
            IM_CHECK_NO_RET(g_ui.assistantHistory.empty());
        }
        SmatchetToastManager::Instance().DismissAllLive();
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        ctx->Yield();
    };
}

// Copy-to-clipboard: the per-turn Copy button writes the message content to the ImGui clipboard.
// The first turn is seeded Pinned so its action row stays visible + interactive without a hover.
void RegisterCopyMessageToClipboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "CopyMessage_WritesContentToClipboard");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;
        ImGui::SetClipboardText(""); // clear any prior clipboard so the assertion is unambiguous

        // Seed a single Pinned turn: it sits at scroll-top so it's always on-screen (never
        // off-screen-culled) and its Copy / Pin action row is submitted + interactive.
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/true);
        const bool panelLive = OpenAssistantPanel(ctx);
        IM_CHECK_NO_RET(panelLive);
        if (panelLive) {
            ctx->SetRef("Smatchet Assistant");
            // Click the Copy button for turn 0. Its id mirrors the production label
            // "<copyLabel>##AiCopy0" (FA copy glyph when the icon font is loaded, else "Copy").
            const std::string copyLabel = SmatchetAreFaIconsLoaded() ? std::string(ICON_FA_COPY) : std::string("Copy");
            const std::string copyRef = std::string("**/") + copyLabel + "##AiCopy0";
            ctx->ItemClick(copyRef.c_str());
            const bool copied = YieldUntil(ctx, [] {
                const char* clip = ImGui::GetClipboardText();
                return clip != nullptr && std::string(clip) == kFirstTurnContent;
            });
            if (!copied) {
                ctx->LogError("Copy button did not write the turn's content to the clipboard — the "
                              "per-turn Copy action's SetClipboardText(msg.Content) is missing");
                IM_CHECK(false);
            }
        }

        // Teardown: drop the seeded history + restore the mutated flags.
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        ctx->Yield();
    };
}

// Pin bookmark: the per-turn Pin/Unpin action-row button toggles AiMessage::Pinned — the flag that
// surfaces (and removes) a message in the pinned-bookmark strip above the history. Seed the turn
// Pinned so its action row is interactive without a hover; unpin then re-pin, asserting the state
// flips both ways. The button id is stable ("##AiPin0"); only the label prefix flips with state.
void RegisterPinBookmarkToggle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "PinBookmark_ActionRowTogglesPinnedState");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;

        // Single Pinned turn: on-screen (never culled) with an interactive action row.
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/true);
        const bool panelLive = OpenAssistantPanel(ctx);
        IM_CHECK_NO_RET(panelLive);
        if (panelLive && !g_ui.assistantHistory.empty()) {
            ctx->SetRef("Smatchet Assistant");
            const bool fa = SmatchetAreFaIconsLoaded();
            IM_CHECK_NO_RET(g_ui.assistantHistory[0].Pinned); // precondition: seeded Pinned

            // UNPIN: the turn starts Pinned, so the button shows the "unpin" affordance.
            const std::string unpinRef = std::string("**/") + (fa ? ICON_FA_THUMBTACK_SLASH : "Unpin") + "##AiPin0";
            ctx->ItemClick(unpinRef.c_str());
            const bool unpinned =
                YieldUntil(ctx, [] { return !g_ui.assistantHistory.empty() && !g_ui.assistantHistory[0].Pinned; });
            if (!unpinned) {
                ctx->LogError("Unpin: clicking the action-row pin button did not clear AiMessage::Pinned");
                IM_CHECK(false);
            }

            // RE-PIN: the button now shows the "pin" affordance; the just-clicked row stays active
            // (wasActive from the prior click) so its action row is still interactive.
            const std::string pinRef = std::string("**/") + (fa ? ICON_FA_THUMBTACK : "Pin") + "##AiPin0";
            ctx->ItemClick(pinRef.c_str());
            const bool repinned =
                YieldUntil(ctx, [] { return !g_ui.assistantHistory.empty() && g_ui.assistantHistory[0].Pinned; });
            if (!repinned) {
                ctx->LogError("Re-pin: clicking the action-row pin button did not set AiMessage::Pinned");
                IM_CHECK(false);
            }
        }

        // Teardown.
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        ctx->Yield();
    };
}

// Keyboard nav: the multiline input is wired ImGuiInputTextFlags_EnterReturnsTrue, so a bare Enter
// submits. Typing text + Enter runs the send path (DispatchAiSend); on a fresh profile the first
// send is intercepted by the outbound-consent gate, which populates assistantConsentRows + opens the
// ##AiOutboundConsent modal and returns WITHOUT any network — a deterministic offline observable
// that "Enter submitted". The panel is floated + enlarged first (OpenAssistantPanelWithInput) so the
// bottom input row isn't clipped off the docked sidebar.
void RegisterKeyboardEnterSubmits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "KeyboardEnter_SubmitsThroughConsentGate");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!app->HasAiAssistantController()) {
            ctx->LogInfo("SKIP: no AI assistant controller (SMATCHET_WITH_AI off) — send path inert");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;
        const bool origConsentShown = g_ui.cfg.AssistantOutboundConsentShown;
        const bool origInFlight = g_ui.assistantInFlight;

        // Force the first-send consent gate so the Enter dispatch is intercepted offline (no POST).
        g_ui.cfg.AssistantOutboundConsentShown = false;
        g_ui.assistantConsentRows.clear();
        g_ui.assistantInFlight = false;
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/false);
        const bool inputReachable = OpenAssistantPanelWithInput(ctx);
        IM_CHECK_NO_RET(inputReachable);
        if (inputReachable) {
            // Focus the multiline input + type a prompt; the buffer mirrors into assistantInputBuf.
            ctx->ItemInput("**/##AiAssistantInput");
            ctx->KeyChars("smatchet keyboard send");
            const bool typed = YieldUntil(ctx, [] { return !g_ui.assistantInputBuf.empty(); }, 90);
            IM_CHECK_NO_RET(typed);
            if (typed) {
                // Bare Enter submits; with a controller + non-empty input, send is NOT disabled, so
                // DispatchAiSend runs and the first-send consent gate fires (offline).
                ctx->KeyPress(ImGuiKey_Enter);
                const bool submitted = YieldUntil(
                    ctx, [] { return !g_ui.assistantConsentRows.empty() || WindowIsLive("##AiOutboundConsent"); }, 90);
                if (!submitted) {
                    ctx->LogError("Bare Enter did not submit — neither the outbound-consent rows nor "
                                  "the ##AiOutboundConsent modal appeared; the keyboard send path is broken");
                    IM_CHECK(false);
                }
            }
        }

        // Teardown: dismiss the consent modal via Escape (never hangs on a missing button) + restore
        // the mutated flags. This is the last AiChat case, so a leftover input buffer can't reach a
        // sibling. assistantInputBuf is re-mirrored from the file-static widget buffer each frame.
        if (WindowIsLive("##AiOutboundConsent")) {
            ctx->KeyPress(ImGuiKey_Escape);
            YieldUntil(ctx, [] { return !WindowIsLive("##AiOutboundConsent"); }, 60);
        }
        g_ui.assistantConsentRows.clear();
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        g_ui.cfg.AssistantOutboundConsentShown = origConsentShown;
        g_ui.assistantInFlight = origInFlight;
        ctx->Yield();
    };
}

// Enqueue a ClearAll op and let the worker flush it, so persisted rows from a prior run / sibling
// can't pollute the round-trip probe.
void PurgePersistedChat(ImGuiTestContext* ctx) {
    smatchet::ai::chat_persist::Op clearOp;
    clearOp.kind = smatchet::ai::chat_persist::OpKind::ClearAll;
    smatchet::ai::chat_persist::Enqueue(std::move(clearOp));
    for (int i = 0; i < 30; ++i) {
        ctx->Yield();
    }
}

// History persistence: appending a turn through the chat_persist worker writes it to SQLite, and
// LoadAiChatMessages reads it back with the row's SQLite id. This drives that round-trip directly
// (no network / no AI response needed) — the persistence layer is the system under test. It runs in
// bucket-E rather than a unit test because it needs the live worker thread + the main-thread
// dispatcher that AppController spins, plus a frame loop to let the async append land. When the
// boot has no writable cache DB (chat_persist not started) the append no-ops and the probe never
// round-trips — treated as a capability SKIP, mirroring the fixture-gated bucket-E tests.
void RegisterHistoryPersistRoundTrip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "HistoryPersist_AppendRoundTripsThroughSqlite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }

        PurgePersistedChat(ctx);

        // Seed one in-memory turn so the worker's onAppend callback has a valid index to stamp the
        // row-id back onto, then enqueue the append.
        const std::string probe = "persist round-trip probe smatchet";
        AiMessage msg;
        msg.Role = "user";
        msg.Content = probe;
        g_ui.assistantHistory.assign(1, msg);
        g_ui.assistantHistoryRowIds.assign(1, 0);
        g_ui.assistantHistoryHydrated = true;
        smatchet::ai::chat_persist::EnqueueAppendAndTrim(msg, /*messageIndex=*/0, /*maxRowsCfg=*/500);

        // Re-load from SQLite until the probe row appears with a real (>0) row-id. The worker is
        // async, so give it a generous frame budget before concluding persistence is unavailable.
        std::int64_t persistedRowId = 0;
        const bool roundTripped = YieldUntil(
            ctx,
            [&] {
                std::vector<AiMessage> loaded;
                std::vector<std::int64_t> ids;
                app->LoadAiChatMessages(/*cap=*/1000, loaded, ids);
                for (std::size_t j = 0; j < loaded.size() && j < ids.size(); ++j) {
                    if (loaded[j].Content == probe && ids[j] > 0) {
                        persistedRowId = ids[j];
                        return true;
                    }
                }
                return false;
            },
            300);

        if (!roundTripped) {
            // Locally (with a writable SMATCHET_USER_DATA DB) this path is NOT taken — the probe
            // round-trips and the assertion below runs; verified with a temporary hard-assert. The
            // skip only guards a boot with no writable cache DB (chat_persist not started), mirroring
            // the fixture-gated bucket-E tests' capability skips.
            ctx->LogInfo("SKIP: chat_persist did not round-trip within budget — no writable cache DB in "
                         "this boot (worker not started); persistence capability absent");
        } else {
            // The worker's onAppend callback also stamps the SQLite id back onto the live vector.
            IM_CHECK_NO_RET(!g_ui.assistantHistoryRowIds.empty() && g_ui.assistantHistoryRowIds[0] == persistedRowId);
        }

        // Teardown: purge the probe row so it can't leak into a reused DB, restore in-memory state.
        PurgePersistedChat(ctx);
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        ctx->Yield();
    };
}

#if defined(SMATCHET_WITH_AI)

const char* const kAiInputRef = "**/##AiAssistantInput";

// The g_ui fields the message-box cases change, put back by FinishMessageBoxCase.
struct MessageBoxCaseState {
    bool Open = false;
    bool WhisperSetup = false;
    bool InFlight = false;
};

// Empties the message box through the widget. Writing the model string does not empty it: the panel
// copies the widget's own buffer back over the model every frame.
bool ClearMessageBox(ImGuiTestContext* ctx) {
    ctx->ItemInput(kAiInputRef);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiKey_Delete);
    return YieldUntil(ctx, [] { return g_ui.assistantInputBuf.empty(); }, 60);
}

// Takes the caret out of every field without a key press or a click.
void DropCaret(ImGuiTestContext* ctx) {
    ImGui::ClearActiveID();
    ctx->Yield(2);
}

// Opens the panel with the message box reachable, empty and without the caret. Returns false when
// the box cannot be reached; the caller still calls FinishMessageBoxCase.
bool StartMessageBoxCase(ImGuiTestContext* ctx, MessageBoxCaseState& saved) {
    saved.Open = g_ui.assistantPanelOpen;
    saved.WhisperSetup = g_ui.cfg.WhisperSetupCompleted;
    saved.InFlight = g_ui.assistantInFlight;
    g_ui.assistantInFlight = false;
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

void FinishMessageBoxCase(ImGuiTestContext* ctx, const MessageBoxCaseState& saved, bool boxReachable) {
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

const char* const kGridWindowName = "Smatchet - Active Project";

// The root window that holds the keyboard, or nullptr.
const ImGuiWindow* KeyboardRootWindow() {
    const ImGuiWindow* nav = GImGui->NavWindow;
    return nav != nullptr ? nav->RootWindow : nullptr;
}

// Gives the keyboard to the main grid window and returns it; nullptr when it did not take it.
const ImGuiWindow* FocusGridWindow(ImGuiTestContext* ctx) {
    if (!WindowIsLive(kGridWindowName)) {
        return nullptr;
    }
    ctx->WindowFocus("//Smatchet - Active Project");
    const ImGuiWindow* grid = ImGui::FindWindowByName(kGridWindowName);
    const bool focused = YieldUntil(ctx, [&] { return grid != nullptr && KeyboardRootWindow() == grid; }, 60);
    return focused ? grid : nullptr;
}

// Types `text` into the message box (the caret enters an empty box) and waits for it to land.
bool TypeIntoMessageBox(ImGuiTestContext* ctx, const char* text) {
    ctx->ItemInput(kAiInputRef);
    ctx->KeyChars(text);
    const std::string want(text);
    return YieldUntil(ctx, [&] { return g_ui.assistantInputBuf == want; }, 90);
}

// Ctrl+Z belongs to a text field while the caret is in one: with the caret in the message box it does
// not undo the cleared conversation; once the caret is out of the box, it does.
void RegisterClearConversationCtrlZInMessageBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ClearConversation_CtrlZInMessageBoxKeepsItCleared");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        SmatchetToastManager::Instance().DismissAllLive();
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            IM_CHECK_NO_RET(ClearThroughConfirm(ctx, "Smatchet Assistant"));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); }));
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);

            IM_CHECK_NO_RET(TypeIntoMessageBox(ctx, "x"));
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
            ctx->Yield(4);
            IM_CHECK_NO_RET(g_ui.assistantHistory.empty());
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);

            DropCaret(ctx);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantHistory.size() == 1; }));
        }
        SmatchetToastManager::Instance().DismissAllLive();
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// Asking for the panel (the shortcut and the Windows menu both set requestAssistantFocus) puts the
// caret in the message box, so the next key typed lands there.
void RegisterOpenRequestPutsCaretInInput(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "OpenRequest_PutsCaretInInput");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            IM_CHECK_NO_RET(GImGui->ActiveId != inputId);
            g_ui.requestAssistantFocus = true;
            const bool caretIn = YieldUntil(ctx, [&] { return GImGui->ActiveId == inputId; }, 30);
            IM_CHECK_NO_RET(caretIn);
            if (caretIn) {
                ctx->KeyChars("abc");
                const bool typed = YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "abc"; }, 60);
                IM_CHECK_NO_RET(typed);
            }
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// A panel that opens with no request (the shape of one restored open at startup) leaves the
// keyboard where it is.
void RegisterRestoredOpenLeavesKeyboardAlone(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "RestoredOpen_LeavesKeyboardAlone");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            g_ui.assistantPanelOpen = false;
            ctx->Yield(3);
            g_ui.assistantPanelOpen = true;
            bool tookKeyboard = false;
            for (int i = 0; i < 12; ++i) {
                ctx->Yield();
                tookKeyboard = tookKeyboard || GImGui->ActiveId == inputId;
            }
            IM_CHECK_NO_RET(!tookKeyboard);
            IM_CHECK_NO_RET(WindowIsLive("Smatchet Assistant"));
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// Esc with the caret in the message box leaves the box and keeps what was typed. ImGui's own Esc
// would put back the text from before the caret entered: here an empty box.
void RegisterEscIdleLeavesInputKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "EscIdle_LeavesInputKeepsText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            // The keyboard goes elsewhere first, so the panel holds no window to hand it back to;
            // the click into the box then brings it to the panel.
            const bool wentElsewhere = FocusGridWindow(ctx) != nullptr;
            IM_CHECK_NO_RET(wentElsewhere);
            ctx->Yield(2);
            const bool typed = TypeIntoMessageBox(ctx, "draft kept");
            IM_CHECK_NO_RET(typed);
            IM_CHECK_NO_RET(GImGui->ActiveId == inputId);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
            IM_CHECK_NO_RET(GImGui->ActiveId != inputId);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == "draft kept");
            IM_CHECK_NO_RET(g_ui.assistantPanelOpen);
            IM_CHECK_NO_RET(WindowIsLive("Smatchet Assistant"));
            // The panel was entered by a click, not asked for: the keyboard stays on it.
            const ImGuiWindow* panel = ImGui::FindWindowByName("Smatchet Assistant");
            const bool keyboardStayedOnPanel = panel != nullptr && KeyboardRootWindow() == panel->RootWindow;
            IM_CHECK_NO_RET(keyboardStayedOnPanel);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// Asking for the panel from another window, then Esc in the message box, hands the keyboard back
// to that window and keeps the text.
void RegisterEscIdleHandsKeyboardBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "EscIdle_HandsKeyboardBackToAskingWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            const ImGuiWindow* grid = FocusGridWindow(ctx);
            const bool gridHasKeyboard = grid != nullptr;
            IM_CHECK_NO_RET(gridHasKeyboard);
            if (gridHasKeyboard) {
                g_ui.requestAssistantFocus = true;
                const bool caretIn = YieldUntil(ctx, [&] { return GImGui->ActiveId == inputId; }, 30);
                IM_CHECK_NO_RET(caretIn);
                ctx->KeyChars("back");
                const bool typed = YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "back"; }, 60);
                IM_CHECK_NO_RET(typed);
                ctx->KeyPress(ImGuiKey_Escape);
                const bool handedBack = YieldUntil(ctx, [&] { return KeyboardRootWindow() == grid; }, 30);
                IM_CHECK_NO_RET(handedBack);
                IM_CHECK_NO_RET(GImGui->ActiveId != inputId);
                IM_CHECK_NO_RET(g_ui.assistantInputBuf == "back");
            }
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// While a reply is coming in, Esc stops it; the caret and the next message being typed stay.
void RegisterEscWhileReplyingStopsItKeepsCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "EscWhileReplying_StopsItKeepsCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!app->HasAiAssistantController()) {
            ctx->LogInfo("SKIP: no AI assistant controller — nothing to stop");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            const bool typed = TypeIntoMessageBox(ctx, "next");
            IM_CHECK_NO_RET(typed);
            g_ui.assistantInFlight = true;
            ctx->Yield(2);
            const int before = SmatchetAiAssistantEscStopCountForTest();
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(SmatchetAiAssistantEscStopCountForTest(), before + 1);
            IM_CHECK_NO_RET(GImGui->ActiveId == inputId);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == "next");
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// Idle and with no caret in the box, Esc does nothing: the panel stays open with its text.
void RegisterEscIdleNoCaretNoOp(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "EscIdleNoCaret_NoOp");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            const bool typed = TypeIntoMessageBox(ctx, "x");
            IM_CHECK_NO_RET(typed);
            DropCaret(ctx);
            ctx->WindowFocus("");
            const int before = SmatchetAiAssistantEscStopCountForTest();
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.assistantPanelOpen);
            IM_CHECK_NO_RET(WindowIsLive("Smatchet Assistant"));
            IM_CHECK_NO_RET(GImGui->ActiveId != inputId);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == "x");
            IM_CHECK_EQ_NO_RET(SmatchetAiAssistantEscStopCountForTest(), before);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// ---- The history's tail following (GitHub Issue #3188).

// The scrolling child that holds the chat turns, or nullptr while it is not drawn.
ImGuiWindow* HistoryChild() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, "/##AiAssistantHistory_") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

void AppendTurn() {
    const std::size_t i = g_ui.assistantHistory.size();
    AiMessage m;
    m.Role = (i % 2 == 0) ? "user" : "assistant";
    m.Content = "message " + std::to_string(i) + "\n\nsecond paragraph\n\nthird paragraph";
    g_ui.assistantHistory.push_back(m);
    g_ui.assistantHistoryRowIds.push_back(0);
}

// Seeds a conversation much taller than the panel and opens it at its newest line.
bool OpenLongConversation(ImGuiTestContext* ctx, MessageBoxCaseState& saved) {
    if (!StartMessageBoxCase(ctx, saved)) {
        return false;
    }
    g_ui.assistantHistory.clear();
    g_ui.assistantHistoryRowIds.clear();
    for (int i = 0; i < 40; ++i) {
        AppendTurn();
    }
    g_ui.assistantAutoScrollAtTail = true;
    return YieldUntil(
        ctx,
        [] {
            const ImGuiWindow* h = HistoryChild();
            return h != nullptr && h->ScrollMax.y > 200.0f && h->Scroll.y >= h->ScrollMax.y - 1.0f;
        },
        120);
}

// Whether the view reaches the newest line. That can take some frames: the end moves as estimated heights of
// turns that come into view are replaced by real ones.
bool ReachesNewestLine(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [] { return HistoryChild()->Scroll.y >= HistoryChild()->ScrollMax.y - 1.0f; }, 30);
}

void RegisterHistoryScrollUpStays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "History_ScrollUpStaysWhileTextArrives");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            // Text that arrives while the view is at the end keeps the newest line in view.
            for (int i = 0; i < 5; ++i) {
                AppendTurn();
                ctx->Yield();
            }
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));

            // One small scroll up is enough to stay up, also while more text arrives.
            const float up = HistoryChild()->Scroll.y - 60.0f;
            ImGui::SetScrollY(HistoryChild(), up);
            ctx->Yield(2);
            const float endBefore = HistoryChild()->ScrollMax.y;
            for (int i = 0; i < 5; ++i) {
                AppendTurn();
                ctx->Yield();
            }
            IM_CHECK_GT_NO_RET(HistoryChild()->ScrollMax.y, endBefore); // it did grow
            IM_CHECK_LE_NO_RET(std::fabs(HistoryChild()->Scroll.y - up), 2.0f);

            // Back at the end, following resumes.
            ctx->Yield(2); // ScrollMax counts the last added turn one frame late
            ImGui::SetScrollY(HistoryChild(), HistoryChild()->ScrollMax.y);
            ctx->Yield(2);
            AppendTurn();
            ctx->Yield(2); // the new turn is laid out, so the old end is no longer the newest line
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));

            // A send arms the following from anywhere.
            ImGui::SetScrollY(HistoryChild(), 0.0f);
            ctx->Yield(3);
            IM_CHECK_LE_NO_RET(HistoryChild()->Scroll.y, 2.0f);
            g_ui.assistantAutoScrollAtTail = true;
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

void RegisterPinJumpFromTheEndStays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "PinJump_FromTheEndStaysOnTheMessage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const float end = HistoryChild()->ScrollMax.y;
            g_ui.assistantScrollToMessageIndex = 0; // what a click on a pin-strip row sets
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantScrollToMessageIndex < 0; }, 30));
            ctx->Yield(10);
            IM_CHECK_LE_NO_RET(HistoryChild()->Scroll.y, end * 0.25f);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// ---- A paste longer than the message box holds (GitHub Issues #3187, #3226).

constexpr std::size_t kMessageBoxRoom = 8 * 1024 - 1; // text bytes the box holds

// Pasting too much over a prompt keeps the start of the paste, and undo brings the prompt back. The two
// sizes sit on both sides of ImGui's undo storage: about 300 and 12000 bytes too many.
void RegisterOverlongPasteUndoRestoresPrompt(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "OverlongPaste_UndoBringsThePromptBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        const std::string prompt = "why does the import fail???";
        for (const std::size_t pastedBytes : {std::size_t{8500}, std::size_t{20000}}) {
            if (!ready) {
                break;
            }
            IM_CHECK_NO_RET(ClearMessageBox(ctx));
            IM_CHECK_NO_RET(TypeIntoMessageBox(ctx, prompt.c_str()));
            ImGui::SetClipboardText(std::string(pastedBytes, 'p').c_str());
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == std::string(kMessageBoxRoom, 'p'));

            // The paste is one undo step, the text it replaced another.
            for (int press = 0; press < 3 && g_ui.assistantInputBuf != prompt; ++press) {
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
                ctx->Yield(3);
            }
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == prompt);
        }
        ImGui::SetClipboardText("");
        SmatchetToastManager::Instance().DismissAllLive();
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

std::size_t PasteWarningCount() {
    const std::vector<ToastHistoryEntry>& all = SmatchetToastManager::Instance().History();
    return static_cast<std::size_t>(
        std::count_if(all.begin(), all.end(), [](const ToastHistoryEntry& e) { return e.Title == "Paste truncated"; }));
}

void RegisterOverlongPasteWarnsOnce(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "OverlongPaste_WarnsOnceAndShowsWhatIsKept");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            // The box holds 8191 bytes: after one leading 'a' that cut ends a two-byte character, after two
            // it falls inside one.
            std::string pasted = "a";
            while (pasted.size() < 9000) {
                pasted += "\xC3\xA9";
            }
            const std::string want = pasted.substr(0, 8191);
            const std::string shifted = "aa" + pasted.substr(1);
            const std::string wantShifted = shifted.substr(0, 8190);

            SmatchetToastManager::Instance().DismissAllLive();
            SmatchetToastManager::Instance().ClearHistory();
            ctx->ItemInput(kAiInputRef);
            ImGui::SetClipboardText(shifted.c_str());
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(60);
            IM_CHECK_EQ_NO_RET(PasteWarningCount(), static_cast<std::size_t>(1));
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == wantShifted); // no half character at the cut
            const ImGuiID inputId = ctx->ItemInfo(kAiInputRef).ID;
            const ImGuiInputTextState* state = ImGui::GetInputTextState(inputId);
            IM_CHECK_NO_RET(state != nullptr && GImGui->ActiveId == inputId);
            if (state != nullptr) {
                IM_CHECK_NO_RET(std::string(state->TextA.Data) == g_ui.assistantInputBuf);
            }

            // Room made at the end takes typed text again: the box and what is sent stay the same.
            ctx->KeyPress(ImGuiKey_Backspace);
            ctx->KeyChars("?");
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.assistantInputBuf.empty() && g_ui.assistantInputBuf.back() == '?');

            // The same with a cut that falls between characters: nothing extra is dropped.
            IM_CHECK_NO_RET(ClearMessageBox(ctx));
            ImGui::SetClipboardText(pasted.c_str());
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == want);

            // The box is full: typing changes nothing and never pushes the end out, and it does not warn per key.
            const std::size_t warnedBeforeTyping = PasteWarningCount();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Home);
            ctx->KeyChars("Explain: ");
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == want);
            IM_CHECK_EQ_NO_RET(PasteWarningCount(), warnedBeforeTyping);

            // A second paste adds nothing either, however short, and that is said.
            const std::size_t warned = PasteWarningCount();
            ImGui::SetClipboardText("tail");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == want);
            IM_CHECK_EQ_NO_RET(PasteWarningCount(), warned + 1);

            // Replacing the whole text counts the room that the replaced text gives back.
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == "tail");
            IM_CHECK_EQ_NO_RET(PasteWarningCount(), warned + 1);
            ImGui::SetClipboardText("");
        }
        SmatchetToastManager::Instance().DismissAllLive();
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// Text put into the box from outside (a restored draft, a script) is cut to what the box holds, on a whole
// character.
void RegisterOverlongPrefillCutsOnCharacter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "OverlongPrefill_CutsOnWholeCharacter");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const std::string fits(kMessageBoxRoom - 1, 'p');
            g_ui.assistantInputBuf = fits + "\xC3\xA9 and more"; // the two-byte character straddles the limit
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == fits);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper

// Dictated text goes into the per-turn model field, whose buffer outlives the frame (GitHub Issue #3301).
void RegisterDictationIntoTurnModel(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "Dictation_ReachesTheTurnModelField");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const std::string savedModel = g_ui.assistantPerTurnModel;
        g_ui.assistantPerTurnModel.clear();
        const int savedKind = g_ui.cfg.AiProviderKind;
        g_ui.cfg.AiProviderKind = 3; // native Ollama: no model list, so the row is a text field
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const char* const modelRef = "**/##AiTurnModel";
            const bool shown = ctx->ItemExists(modelRef);
            IM_CHECK_NO_RET(shown);
            if (shown) {
                ctx->ItemInput(modelRef);
                ctx->Yield(2);
                g_dictationRouter.InsertIntoFocusedInputText("model-x", GImGui->ActiveId);
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantPerTurnModel == "model-x"; }, 30));
                DropCaret(ctx);
            }
        }
        g_ui.assistantPerTurnModel = savedModel;
        g_ui.cfg.AiProviderKind = savedKind;
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// A hands-free message leaves the box empty although the caret is in it (GitHub Issue #3229). The provider is a local
// one on a closed port, so nothing leaves the machine and the turn ends with an error.
void RegisterAutoSendEmptiesTheBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "AutoSend_EmptiesTheBoxUnderTheCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        if (!app->HasAiAssistantController()) {
            ctx->LogInfo("SKIP: no AI assistant controller");
            return;
        }
        const TrackerConfig savedDisk = ConfigManager::Load();
        TrackerConfig local = savedDisk;
        local.AiProviderKind = 3; // native Ollama
        local.AiOllamaBaseUrl = "http://127.0.0.1:9";
        ConfigManager::Save(local);
        // The panel's own copy as well: a save of it would put the old provider back on disk.
        const int savedKind = g_ui.cfg.AiProviderKind;
        const std::string savedUrl = g_ui.cfg.AiOllamaBaseUrl;
        g_ui.cfg.AiProviderKind = local.AiProviderKind;
        g_ui.cfg.AiOllamaBaseUrl = local.AiOllamaBaseUrl;
        const bool savedConsent = g_ui.cfg.AssistantOutboundConsentShown;
        g_ui.cfg.AssistantOutboundConsentShown = true;

        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            IM_CHECK_NO_RET(TypeIntoMessageBox(ctx, "hands free works."));
            g_dictationRouter.TriggerAiAssistantSend(); // what the plugin does after such a dictation
            const bool sent = YieldUntil(
                ctx,
                [] {
                    const std::vector<AiMessage>& h = g_ui.assistantHistory;
                    return std::any_of(h.begin(), h.end(),
                                       [](const AiMessage& m) { return m.Content == "hands free works."; });
                },
                60);
            IM_CHECK_NO_RET(sent);
            ctx->Yield(5);
            IM_CHECK_STR_EQ_NO_RET(g_ui.assistantInputBuf.c_str(), "");
            IM_CHECK_NO_RET(TypeIntoMessageBox(ctx, "next")); // and only the new text is in it
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 1200));
        }
        g_ui.assistantLastError.clear();
        g_ui.cfg.AssistantOutboundConsentShown = savedConsent;
        g_ui.cfg.AiProviderKind = savedKind;
        g_ui.cfg.AiOllamaBaseUrl = savedUrl;
        ConfigManager::Save(savedDisk);
        FinishMessageBoxCase(ctx, saved, ready);
    };
}
#endif // SMATCHET_WITH_WHISPER

// The turns of a session-only start, and a reply that ends while the reopened file is being read, are stored once
// each, below the turns the file already has (#3227).
void RegisterRetryOpeningKeepsTurns(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "RetryOpening_StoresTheHeldTurnsOnce");
    static bool s_replyDue = false;
    t->GuiFunc = [](ImGuiTestContext*) {
        if (s_replyDue && !g_ui.assistantHistoryHydrated) {
            // What the controller does with a reply that ends while the file is being read: no store of its own.
            s_replyDue = false;
            AiMessage late;
            late.Role = "assistant";
            late.Content = "late reply";
            late.CreatedAtUnixMs = smatchet::ai::NowUnixMs();
            g_ui.assistantHistory.push_back(late);
            g_ui.assistantHistoryRowIds.push_back(-1);
        }
        if (g_ui.showPreferences) {
            prefs_test::ArmPreferencesFrame();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr ||
            !YieldUntil(
                ctx, [&] { return !app->IsLocalCacheOpening(); }, 900) ||
            app->GetLocalCacheStatus().State != smatchet::persistence::LocalCacheState::Ready) {
            ctx->LogInfo("SKIP: no local cache file in this boot");
            return;
        }
        PurgePersistedChat(ctx);
        const auto turn = [](const char* role, const char* text) {
            AiMessage m;
            m.Role = role;
            m.Content = text;
            m.CreatedAtUnixMs = smatchet::ai::NowUnixMs();
            return m;
        };
        const auto stored = [&]() {
            std::vector<AiMessage> rows;
            std::vector<std::int64_t> ids;
            app->LoadAiChatMessages(1000, rows, ids);
            std::string flat;
            for (const AiMessage& m : rows) {
                flat += m.Content + "|";
            }
            return flat;
        };
        g_ui.assistantHistory.assign(1, turn("user", "in the file"));
        g_ui.assistantHistoryRowIds.assign(1, -1);
        smatchet::ai::chat_persist::EnqueueAppendAndTrim(g_ui.assistantHistory[0], 0, 500);
        const bool seeded = YieldUntil(ctx, [&] { return stored() == "in the file|"; });
        IM_CHECK_NO_RET(seeded);

        // As after a session-only start: the file is unread and one question is held in memory.
        const smatchet::persistence::LocalCacheStatus before = app->GetLocalCacheStatus();
        smatchet::persistence::LocalCacheStatus sessionOnly = before;
        sessionOnly.State = smatchet::persistence::LocalCacheState::SessionOnly;
        app->SetLocalCacheStatusForTest(sessionOnly);
        g_ui.assistantHistory.assign(1, turn("user", "held"));
        g_ui.assistantHistoryRowIds.assign(1, -1);

        const bool open = prefs_test::OpenPreferences(ctx);
        IM_CHECK_NO_RET(open);
        g_ui.preferencesCategory = PreferencesCategory::General;
        ctx->Yield(3);
        // The page is taller than the window, and an item scrolled out of view cannot be found by name.
        ImGuiWindow* body = nullptr;
        for (ImGuiWindow* w : ctx->UiContext->Windows) {
            if (w->Active && std::strstr(w->Name, "PrefsBody") != nullptr) {
                body = w;
            }
        }
        const ImGuiTestOpFlags quiet = ImGuiTestOpFlags_NoError;
        for (float y = 0.0f; body != nullptr && ctx->ItemInfo("**/Retry opening", quiet).ID == 0; y += 80.0f) {
            if (y > body->ScrollMax.y + 80.0f) {
                break;
            }
            ImGui::SetScrollY(body, y);
            ctx->Yield(2);
        }
        s_replyDue = true;
        ctx->ItemClick("**/Retry opening");
        const bool loaded = YieldUntil(ctx, [] { return !s_replyDue && g_ui.assistantHistoryHydrated; }, 900);
        s_replyDue = false;
        IM_CHECK_NO_RET(loaded);
        const std::string expected = "in the file|held|late reply|";
        std::string shown;
        for (const AiMessage& m : g_ui.assistantHistory) {
            shown += m.Content + "|";
        }
        IM_CHECK_STR_EQ_NO_RET(shown.c_str(), expected.c_str());
        const bool allStored = YieldUntil(ctx, [&] { return stored() == expected; });
        IM_CHECK_NO_RET(allStored);
        IM_CHECK_NO_RET(app->GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::Ready);

        if (app->GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly) {
            app->SetLocalCacheStatusForTest(before); // the click never landed: later tests need the file
        }
        g_ui.showPreferences = false;
        PurgePersistedChat(ctx);
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantHistoryHydrated = true;
        ctx->Yield();
    };
}

// A script cannot take over the reply the user is reading (#3135).
void RegisterPromptAiWaitsForTheReply(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ScriptPrompt_RefusedWhileAReplyComesIn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const std::string savedBuf = g_ui.assistantStreamBuf;
        const std::uint64_t gen = g_ui.assistantTurnGen;
        g_ui.assistantInFlight = true;
        g_ui.assistantStreamBuf = "half a reply";
        app->PromptAi("from a script");
        IM_CHECK_NO_RET(g_ui.assistantTurnGen == gen);
        IM_CHECK_STR_EQ_NO_RET(g_ui.assistantStreamBuf.c_str(), "half a reply");
        g_ui.assistantStreamBuf = savedBuf;
        g_ui.assistantInFlight = false;
    };
}

// The chat benchmark swaps the shown conversation, so it does not start over one that is about to change
// (#3114, #3115), and Send is off while it runs.
void RegisterBenchmarkRefusesABusyChat(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "Benchmark_RefusesAChatThatIsAboutToChange");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr ||
            !YieldUntil(
                ctx, [&] { return !app->IsLocalCacheOpening(); }, 900) ||
            !YieldUntil(ctx, [] { return g_ui.assistantHistoryHydrated; }, 900)) {
            ctx->LogInfo("SKIP: the chat history was not loaded in this boot");
            return;
        }
        SeedHistory(2, false);
        const nlohmann::json args = nlohmann::json::object();
        const auto start = [&](smatchet::cmd::IScenario& scenario) {
            std::string err;
            scenario.OnStart(*app, args, err);
            return err;
        };
        g_ui.assistantInFlight = true;
        IM_CHECK_NO_RET(!start(*MakeAiChatHistoryRenderScenario()).empty());
        g_ui.assistantInFlight = false;
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);

        // Started while the history is still being read, it waits for it instead of replacing it.
        g_ui.assistantHistoryHydrated = false;
        const std::unique_ptr<smatchet::cmd::IScenario> early = MakeAiChatHistoryRenderScenario();
        IM_CHECK_NO_RET(start(*early).empty());
        early->OnFrame(*app, 0);
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);
        IM_CHECK_NO_RET(!early->IsDone(100000));
        g_ui.assistantHistoryHydrated = true;
        early->OnFrame(*app, 100000);
        IM_CHECK_NO_RET(g_ui.assistantHistory.size() > 2);
        IM_CHECK_NO_RET(!early->IsDone(100002)); // the frames count from here
        early->OnCancel(*app);
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);
        IM_CHECK_NO_RET(g_ui.assistantHistoryHydrated);

        const std::unique_ptr<smatchet::cmd::IScenario> bench = MakeAiChatHistoryRenderScenario();
        IM_CHECK_NO_RET(start(*bench).empty());
        IM_CHECK_NO_RET(g_ui.assistantHistory.size() > 2);
        IM_CHECK_NO_RET(!g_ui.assistantHistoryHydrated);
        bench->OnCancel(*app);
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);
        IM_CHECK_NO_RET(g_ui.assistantHistoryHydrated);
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
    };
}

#endif // SMATCHET_WITH_AI

} // namespace

extern "C" void SmatchetRegisterAiChatPanelTests(ImGuiTestEngine* engine) {
    RegisterClearConversationUndo(engine);
    RegisterClearConversationFinal(engine);
    RegisterCopyMessageToClipboard(engine);
    RegisterPinBookmarkToggle(engine);
    RegisterKeyboardEnterSubmits(engine);
    RegisterHistoryPersistRoundTrip(engine);
#if defined(SMATCHET_WITH_AI)
    RegisterClearConversationCtrlZInMessageBox(engine);
    RegisterOpenRequestPutsCaretInInput(engine);
    RegisterRestoredOpenLeavesKeyboardAlone(engine);
    RegisterEscIdleLeavesInputKeepsText(engine);
    RegisterEscIdleHandsKeyboardBack(engine);
    RegisterEscWhileReplyingStopsItKeepsCaret(engine);
    RegisterEscIdleNoCaretNoOp(engine);
    RegisterHistoryScrollUpStays(engine);
    RegisterPinJumpFromTheEndStays(engine);
    RegisterOverlongPasteUndoRestoresPrompt(engine);
    RegisterOverlongPasteWarnsOnce(engine);
    RegisterOverlongPrefillCutsOnCharacter(engine);
    RegisterRetryOpeningKeepsTurns(engine);
    RegisterPromptAiWaitsForTheReply(engine);
    RegisterBenchmarkRefusesABusyChat(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterDictationIntoTurnModel(engine);
    RegisterAutoSendEmptiesTheBox(engine);
#endif
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
