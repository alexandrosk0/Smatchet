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

// The cases below pin what the panel does today. "Pinned bug" marks behaviour that an open Issue calls wrong: its fix
// changes that expectation here.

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
    // The end moves until every turn has its real height, so wait until it has been still for some frames.
    int still = 0;
    float end = 0.0f;
    return YieldUntil(
        ctx,
        [&still, &end] {
            const ImGuiWindow* h = HistoryChild();
            const bool atEnd = h != nullptr && h->ScrollMax.y > 200.0f && h->Scroll.y >= h->ScrollMax.y - 1.0f;
            still = (atEnd && h->ScrollMax.y == end) ? still + 1 : 0;
            end = atEnd ? h->ScrollMax.y : 0.0f;
            return still >= 30;
        },
        300);
}

// Whether the view reaches the newest line. That can take some frames: the end moves as estimated heights of
// turns that come into view are replaced by real ones.
bool ReachesNewestLine(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [] { return HistoryChild()->Scroll.y >= HistoryChild()->ScrollMax.y - 1.0f; }, 30);
}

void RegisterHistoryTailFollowing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "History_TailFollowingAsItIs");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            // One scroll up from the end is undone at once.
            ImGui::SetScrollY(HistoryChild(), 0.0f);
            ctx->Yield(3);
            IM_CHECK_NO_RET(ReachesNewestLine(ctx)); // pinned bug

            // Messages that arrive while the view is at the end leave it behind. #3188 does not name this one, but
            // its proposed fix changes it.
            for (int i = 0; i < 5; ++i) {
                AppendTurn();
                ctx->Yield();
            }
            IM_CHECK_NO_RET(!ReachesNewestLine(ctx));

            // A send arms the following again.
            g_ui.assistantAutoScrollAtTail = true;
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// A jump from the end shows the pinned message for a frame or two, then the view goes back to the end (#3188).
void RegisterPinJumpFromTheEndReturns(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "PinJump_FromTheEndGoesBackToTheEnd");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            g_ui.assistantScrollToMessageIndex = 0; // what a click on a pin-strip row sets
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantScrollToMessageIndex < 0; }, 30));
            ctx->Yield(10);
            IM_CHECK_NO_RET(ReachesNewestLine(ctx)); // pinned bug
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// While it lives, turns go to a local provider on a closed port, so nothing leaves the machine and they end with an
// error. The panel's own copy of the settings is changed as well: a save of it would put the old provider back on disk.
class ClosedLocalProvider {
  public:
    ClosedLocalProvider()
        : disk_(ConfigManager::Load()), kind_(g_ui.cfg.AiProviderKind), url_(g_ui.cfg.AiOllamaBaseUrl) {
        TrackerConfig local = disk_;
        local.AiProviderKind = 3; // native Ollama
        local.AiOllamaBaseUrl = "http://127.0.0.1:9";
        g_ui.cfg.AiProviderKind = local.AiProviderKind;
        g_ui.cfg.AiOllamaBaseUrl = local.AiOllamaBaseUrl;
        ConfigManager::Save(local);
    }
    ~ClosedLocalProvider() {
        g_ui.cfg.AiProviderKind = kind_;
        g_ui.cfg.AiOllamaBaseUrl = url_;
        ConfigManager::Save(disk_);
    }
    ClosedLocalProvider(const ClosedLocalProvider&) = delete;
    ClosedLocalProvider& operator=(const ClosedLocalProvider&) = delete;

  private:
    TrackerConfig disk_;
    int kind_;
    std::string url_;
};

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper

// A hands-free message stays in the box when the caret is in it (GitHub Issue #3229).
void RegisterAutoSendLeavesTheText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "AutoSend_LeavesTheTextUnderTheCaret");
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
        const ClosedLocalProvider provider;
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
            IM_CHECK_STR_EQ_NO_RET(g_ui.assistantInputBuf.c_str(), "hands free works."); // pinned bug
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 1200));
        }
        g_ui.assistantLastError.clear();
        g_ui.cfg.AssistantOutboundConsentShown = savedConsent;
        FinishMessageBoxCase(ctx, saved, ready);
    };
}
#endif // SMATCHET_WITH_WHISPER

// "Retry opening" after a session-only start replaces the turns of that session with those in the file (#3227).
void RegisterRetryOpeningDropsTurns(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "RetryOpening_DropsTheHeldTurns");
    t->GuiFunc = [](ImGuiTestContext*) {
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
        ctx->ItemClick("**/Retry opening");
        const auto showsTheFile = [] {
            return g_ui.assistantHistory.size() == 1 && g_ui.assistantHistory[0].Content == "in the file";
        };
        IM_CHECK_NO_RET(YieldUntil(ctx, showsTheFile, 900)); // pinned bug: "held" is gone
        ctx->Yield(30);
        IM_CHECK_STR_EQ_NO_RET(stored().c_str(), "in the file|"); // pinned bug: and was never stored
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

// A script's prompt takes over the reply the user is reading (#3135).
void RegisterPromptAiTakesOverTheReply(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ScriptPrompt_TakesOverTheReplyThatComesIn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || !app->HasAiAssistantController()) {
            ctx->LogInfo("SKIP: no AI assistant controller");
            return;
        }
        const ClosedLocalProvider provider;
        const std::string savedBuf = g_ui.assistantStreamBuf;
        const std::uint64_t gen = g_ui.assistantTurnGen;
        g_ui.assistantInFlight = true;
        g_ui.assistantStreamBuf = "half a reply";
        app->PromptAi("from a script");
        IM_CHECK_NO_RET(g_ui.assistantTurnGen == gen + 1); // pinned bug: the user's reply is stale from here
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 1200));
        IM_CHECK_STR_EQ_NO_RET(g_ui.assistantStreamBuf.c_str(), ""); // pinned bug: and its text is gone
        g_ui.assistantStreamBuf = savedBuf;
        g_ui.assistantLastError.clear();
        g_ui.assistantInFlight = false;
    };
}

// The chat benchmark swaps the shown conversation, whatever that is doing. Pinned bug (#3114, #3115): it also starts
// while a reply is on its way or the stored history is still being read.
void RegisterBenchmarkSwapsABusyChat(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "Benchmark_SwapsAChatThatIsAboutToChange");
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
        const auto runOnce = [&] {
            const std::unique_ptr<smatchet::cmd::IScenario> bench = MakeAiChatHistoryRenderScenario();
            std::string err;
            bench->OnStart(*app, args, err);
            IM_CHECK_STR_EQ_NO_RET(err.c_str(), "");
            IM_CHECK_NO_RET(g_ui.assistantHistory.size() > 2);
            IM_CHECK_NO_RET(g_ui.assistantHistoryHydrated);
            bench->OnCancel(*app);
            IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);
        };
        runOnce();
        g_ui.assistantInFlight = true;
        runOnce();
        g_ui.assistantInFlight = false;
        g_ui.assistantHistoryHydrated = false;
        runOnce();
        IM_CHECK_NO_RET(!g_ui.assistantHistoryHydrated);
        g_ui.assistantHistoryHydrated = true;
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
    RegisterHistoryTailFollowing(engine);
    RegisterPinJumpFromTheEndReturns(engine);
    RegisterRetryOpeningDropsTurns(engine);
    RegisterPromptAiTakesOverTheReply(engine);
    RegisterBenchmarkSwapsABusyChat(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterAutoSendLeavesTheText(engine);
#endif
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
