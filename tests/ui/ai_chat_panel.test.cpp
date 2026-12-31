// ai_chat_panel.test.cpp — bucket-E coverage for the AI chat panel's message-interaction scenarios
// (ai-chat-claude-desktop-parity; the 5 mandatory chat scenarios). All cases drive the LIVE
// "Smatchet Assistant" panel (opened via g_ui.assistantPanelOpen, same recipe as
// ai_assistant_panel_dock_swap.test.cpp) over a seeded in-memory g_ui.assistantHistory via the
// shared SeedAndOpenPanel helper. Covered so far:
//   - ClearConversation_UndoBringsItBack / ClearConversation_DismissMakesItFinal — the header trash
//     button clears at once, without a question, and the "Conversation cleared" toast offers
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
//     to SQLite; LoadAiChatMessages reads it back with its row-id.
// All 5 mandatory ai-chat-claude-desktop-parity scenarios are covered.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AiChatTimestamp.h"
#include "AiTypes.h"
#include "AppController.h"
#include "AssistantPanelTestHelpers.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "MemoryTelemetry.h" // PlanCacheApproxBytes
#include "TunableLimits.h"
#include "SmatchetLocalizedImGui.h"    // InsertDictatedText
#include "IconsFontAwesome6.h"         // ICON_FA_COPY, ICON_FA_THUMBTACK — mirror the production button labels
#include "SmatchetChatPersistWorker.h" // chat_persist::EnqueueAppendAndTrim / Enqueue(ClearAll)
#include "SmatchetImGuiFonts.h"        // SmatchetAreFaIconsLoaded
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h" // the undo toast of a cleared conversation
#if defined(SMATCHET_WITH_AI)
#include "Ui/SmatchetAiAssistantUi.h" // SmatchetAiAssistantEscStopCountForTest
#endif

#include "CodeScrollTestHelpers.h"
#include "FontChangeTestHelpers.h"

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

using namespace assistant_ui_test;

// Convenience for the two-turn scenarios: seed a user + assistant turn, then open the panel.
bool SeedAndOpenPanel(ImGuiTestContext* ctx, bool pinFirst) {
    SeedHistory(/*turnCount=*/2, pinFirst);
    return OpenAssistantPanel(ctx);
}

// The trash button clears the conversation at once, without a question, and the toast offers Undo.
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

            IM_CHECK_NO_RET(ClickClearChat(ctx, kPanel));
            IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == 0); // nothing is asked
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
            IM_CHECK_NO_RET(ClickClearChat(ctx, kPanel));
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

        // Seed a single Pinned turn, in a floating panel tall enough to show it whole: its Copy / Pin action row is
        // then submitted + interactive. A docked slot in a low window can cut the row off after a few pixels.
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/true);
        const bool panelLive = OpenAssistantPanelWithInput(ctx);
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

        // Single Pinned turn in a panel tall enough to show it whole, with an interactive action row.
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/true);
        const bool panelLive = OpenAssistantPanelWithInput(ctx);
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

#if defined(SMATCHET_WITH_WHISPER) && defined(SMATCHET_WITH_AI)
// Text dictated into the free-form model box beside the chat input goes in like typed text. A model that is in no
// catalog makes the row show the box instead of the list.
void RegisterModelBoxTakesDictatedText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "ModelBox_TakesDictatedText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const bool origOpen = g_ui.assistantPanelOpen;
        const bool origWhisperSetup = g_ui.cfg.WhisperSetupCompleted;
        const std::string origModel = g_ui.assistantPerTurnModel;
        g_ui.assistantPerTurnModel = "no-such-model";
        SmatchetToastManager::Instance().DismissAllLive(); // a toast can cover the corner that resizes the panel
        SeedHistory(/*turnCount=*/1, /*pinFirst=*/false);
        const bool inputReachable = OpenAssistantPanelWithInput(ctx);
        IM_CHECK_NO_RET(inputReachable);
        if (inputReachable) {
            ctx->ItemInput("**/##AiTurnModel");
            ctx->KeyPress(ImGuiKey_End);
            ctx->Yield(2);
            app->mainThreadDispatcher.PostToMainThread([] { SmatchetLocalizedImGui::InsertDictatedText(" said"); });
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(g_ui.assistantPerTurnModel.c_str(), "no-such-model said");
            ImGui::ClearActiveID();
            ctx->Yield(2);
        }
        g_ui.assistantPerTurnModel = origModel;
        g_ui.assistantPanelOpen = origOpen;
        g_ui.cfg.WhisperSetupCompleted = origWhisperSetup;
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        ctx->Yield(2);
    };
}
#endif

// History persistence: appending a turn through the chat_persist worker writes it to SQLite, and
// LoadAiChatMessages reads it back with the row's SQLite id. This drives that round-trip directly
// (no network / no AI response needed) — the persistence layer is the system under test. It runs in
// bucket-E rather than a unit test because it needs the live worker thread + the main-thread
// dispatcher that AppController spins, plus a frame loop to let the async append land.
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
        // async, so give it a generous frame budget.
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

        IM_CHECK_NO_RET(roundTripped);
        if (roundTripped) {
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
            IM_CHECK_NO_RET(ClickClearChat(ctx, "Smatchet Assistant"));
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

void AppendTurn(const std::string& moreText = std::string()) {
    const std::size_t i = g_ui.assistantHistory.size();
    AiMessage m;
    m.Role = (i % 2 == 0) ? "user" : "assistant";
    m.Content = "message " + std::to_string(i) + "\n\nsecond paragraph\n\nthird paragraph" + moreText;
    g_ui.assistantHistory.push_back(m);
    g_ui.assistantHistoryRowIds.push_back(0);
}

// Seeds a conversation much taller than the panel and opens it at its newest line.
bool OpenLongConversation(ImGuiTestContext* ctx, MessageBoxCaseState& saved,
                          const std::string& moreText = std::string()) {
    if (!StartMessageBoxCase(ctx, saved)) {
        return false;
    }
    g_ui.assistantHistory.clear();
    g_ui.assistantHistoryRowIds.clear();
    for (int i = 0; i < 40; ++i) {
        AppendTurn(moreText);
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
    return YieldUntil(
        ctx,
        [] {
            const ImGuiWindow* h = HistoryChild();
            return h != nullptr && h->Scroll.y >= h->ScrollMax.y - 1.0f;
        },
        30);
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
            ImGuiWindow* const h = HistoryChild(); // drawn: the wait above saw it
            // Text that arrives while the view is at the end keeps the newest line in view.
            for (int i = 0; i < 5; ++i) {
                AppendTurn();
                ctx->Yield();
            }
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));

            // One small scroll up is enough to stay up, also while more text arrives.
            const float up = h->Scroll.y - 60.0f;
            ImGui::SetScrollY(h, up);
            ctx->Yield(2);
            const float endBefore = h->ScrollMax.y;
            for (int i = 0; i < 5; ++i) {
                AppendTurn();
                ctx->Yield();
            }
            IM_CHECK_GT_NO_RET(h->ScrollMax.y, endBefore); // it did grow
            IM_CHECK_LE_NO_RET(std::fabs(h->Scroll.y - up), 2.0f);

            // Back at the end, following resumes.
            ctx->Yield(2); // ScrollMax counts the last added turn one frame late
            ImGui::SetScrollY(h, h->ScrollMax.y);
            ctx->Yield(2);
            AppendTurn();
            ctx->Yield(2); // the new turn is laid out, so the old end is no longer the newest line
            IM_CHECK_NO_RET(ReachesNewestLine(ctx));

            // A send arms the following from anywhere.
            ImGui::SetScrollY(h, 0.0f);
            ctx->Yield(3);
            IM_CHECK_LE_NO_RET(h->Scroll.y, 2.0f);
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
            const ImGuiWindow* const h = HistoryChild(); // drawn: the wait above saw it
            const float end = h->ScrollMax.y;
            g_ui.assistantScrollToMessageIndex = 0; // what a click on a pin-strip row sets
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantScrollToMessageIndex < 0; }, 30));
            ctx->Yield(10);
            IM_CHECK_LE_NO_RET(h->Scroll.y, end * 0.25f);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// A screen point in the history's own view.
ImVec2 PointInHistory(const ImGuiWindow& h, float fromLeft, float fromTop) {
    return ImVec2(h.InnerRect.Min.x + fromLeft, h.InnerRect.Min.y + fromTop);
}

// Puts the mouse on the first line of text at or below that point: what lies there depends on the window's size, and a
// press between two lines selects nothing.
bool MouseMoveToTextFrom(ImGuiTestContext* ctx, const ImGuiWindow& h, float fromLeft, float fromTop) {
    for (float y = fromTop; y < h.InnerRect.GetHeight() - 10.0f; y += 4.0f) {
        ctx->MouseMoveToPos(PointInHistory(h, fromLeft, y));
        ctx->Yield();
        if (ImGui::GetMouseCursor() == ImGuiMouseCursor_TextInput) {
            return true;
        }
    }
    return false;
}

std::string CopySelection(ImGuiTestContext* ctx) {
    ImGui::SetClipboardText("");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
    ctx->Yield(2);
    const char* const text = ImGui::GetClipboardText();
    return text != nullptr ? text : "";
}

// Stops at the first failure: the engine sends no more keys after one, so later checks would compare empty text.
void CheckSelectionWhileScrolling(ImGuiTestContext* ctx, ImGuiWindow& h) {
    ImGui::SetScrollY(&h, h.ScrollMax.y * 0.5f);
    ctx->Yield(3);
    // Drag over several lines in the middle of the conversation.
    IM_CHECK(MouseMoveToTextFrom(ctx, h, 30.0f, 40.0f));
    ctx->MouseDown(ImGuiMouseButton_Left);
    IM_CHECK(MouseMoveToTextFrom(ctx, h, 60.0f, 140.0f));
    ctx->MouseUp(ImGuiMouseButton_Left);
    const std::string selected = CopySelection(ctx);
    IM_CHECK(selected.find('\n') != std::string::npos);
    IM_CHECK(selected.find("message ") != std::string::npos || selected.find("paragraph") != std::string::npos);

    for (const float share : {1.0f, 0.0f}) {
        ImGui::SetScrollY(&h, h.ScrollMax.y * share);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(CopySelection(ctx).c_str(), selected.c_str());
    }

    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    const std::string all = CopySelection(ctx);
    std::size_t missing = 0;
    std::size_t total = 0;
    for (const AiMessage& m : g_ui.assistantHistory) {
        missing += all.find(m.Content.substr(0, m.Content.find('\n')) + "\n") == std::string::npos ? 1u : 0u;
        total += m.Content.size();
    }
    IM_CHECK_EQ(missing, static_cast<std::size_t>(0));

    // All turns are drawn while text is selected, so their parsed plans stay, over the lowered cap; soon after
    // it only as many as the cap allows.
    const std::size_t kept = smatchet::memtel::PlanCacheApproxBytes().load();
    IM_CHECK(MouseMoveToTextFrom(ctx, h, 30.0f, 40.0f));
    ctx->MouseClick(ImGuiMouseButton_Left); // drops the selection
    ctx->Yield(3);
    const std::size_t rightAfter = smatchet::memtel::PlanCacheApproxBytes().load();
    const double until = ImGui::GetTime() + 5.5;
    while (ImGui::GetTime() < until) {
        ctx->Yield();
    }
    const std::size_t later = smatchet::memtel::PlanCacheApproxBytes().load();
    ctx->LogInfo("plan cache: %zu, %zu, %zu bytes", kept, rightAfter, later);
    IM_CHECK_GE(kept, total);
    IM_CHECK_EQ(rightAfter, kept);
    IM_CHECK_LT(later, total / 2);
}

// Text selected in the chat stays the same text while the view scrolls away from it, and Select all takes every turn,
// not only those on screen (#3217).
void RegisterHistorySelectionSurvivesScrolling(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "History_SelectionKeepsItsTextWhileScrolling");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const smatchet::limits::LimitsConfig limitsBefore = smatchet::limits::Get();
            smatchet::limits::LimitsConfig few = limitsBefore;
            few.AiMaxCachedPlans = 8;
            smatchet::limits::Set(few);
            CheckSelectionWhileScrolling(ctx, *HistoryChild()); // drawn: the wait above saw it
            smatchet::limits::Set(limitsBefore);
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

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

        s_replyDue = true;
        const VoidResult reopened = app->StartReopenLocalCache(); // what "Retry opening" in Preferences calls
        IM_CHECK_NO_RET(reopened.has_value());
        g_ui.assistantHistoryHydrated = false; // and what it does next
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
            app->SetLocalCacheStatusForTest(before); // it never opened: later tests need the file
        }
        // An opened file starts a refresh; it must not run into the cases after this one.
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600));
        PurgePersistedChat(ctx);
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantHistoryHydrated = true;
        ctx->Yield();
    };
}

// Turns out of view are measured again for another font of the same size (#3211).
void RegisterHistoryHeightsFollowTheFont(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "History_HeightsFollowTheFont");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        std::string words;
        for (int i = 0; i < 60; ++i) {
            words += " wrapping words";
        }
        MessageBoxCaseState saved;
        const bool ready = OpenLongConversation(ctx, saved, words);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            font_change_test::CheckHeightsFollowFont(ctx, "/##AiAssistantHistory_");
        }
        FinishMessageBoxCase(ctx, saved, ready);
    };
}

// A code block that is too wide scrolls sideways, whatever code the other messages have, and a reply that is complete
// stays where it was scrolled while it came in (#3557).
void RegisterHistoryCodeScrollsAlone(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "History_WideCodeScrollsOnItsOwn");
    static bool s_replyComesIn = false;
    t->GuiFunc = [](ImGuiTestContext*) {
        if (s_replyComesIn) {
            g_ui.assistantInFlight = true; // the panel clears it: no request runs
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const std::string savedBuf = g_ui.assistantStreamBuf;
        const bool ready = StartMessageBoxCase(ctx, saved);
        ImGuiWindow* const h = ready ? HistoryChild() : nullptr;
        IM_CHECK_NO_RET(h != nullptr);
        if (h != nullptr) {
            // The pane can be low, so each step says which part of the two texts it needs.
            const auto show = [ctx, h](float part) {
                ctx->Yield(5);
                g_ui.assistantAutoScrollAtTail = false;
                ImGui::SetScrollY(h, h->ScrollMax.y * part);
                ctx->Yield(3);
            };
            // Few characters, so that the first one fits, and many lines that are the same in both.
            const std::string sameStart = "```\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\n"
                                          "x\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\nx\n";
            const std::string wide = sameStart + std::string(600, 'x') + "\n```";
            g_ui.assistantHistory.clear();
            g_ui.assistantHistoryRowIds.clear();
            AppendTurn();
            g_ui.assistantHistory.back().Content = sameStart + "```";
            AppendTurn();
            g_ui.assistantHistory.back().Content = wide;
            show(0.5f); // the end of the first one and the start of the second one
            std::size_t before = code_scroll_test::KeptValues(*h).size();
            IM_CHECK_EQ_NO_RET(code_scroll_test::WheelOverTheCode(ctx, *h, -3.0f).size(), before + 1);
            IM_CHECK_EQ_NO_RET(code_scroll_test::WheelOverTheCode(ctx, *h, 100.0f).size(), before);

            g_ui.assistantHistory.pop_back();
            g_ui.assistantHistoryRowIds.pop_back();
            g_ui.assistantStreamBuf = wide;
            s_replyComesIn = true;
            show(0.7f);
            before = code_scroll_test::KeptValues(*h).size();
            IM_CHECK_EQ_NO_RET(code_scroll_test::WheelOverTheCode(ctx, *h, -3.0f).size(), before + 1);
            s_replyComesIn = false;
            g_ui.assistantInFlight = false;
            g_ui.assistantStreamBuf = savedBuf;
            AppendTurn();
            g_ui.assistantHistory.back().Content = wide;
            show(0.7f);
            IM_CHECK_EQ_NO_RET(code_scroll_test::WheelOverTheCode(ctx, *h, 100.0f).size(), before);
        }
        FinishMessageBoxCase(ctx, saved, ready);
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

std::size_t ToastCount(const char* title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    return static_cast<std::size_t>(std::count_if(history.begin(), history.end(),
                                                  [title](const ToastHistoryEntry& e) { return e.Title == title; }));
}

std::size_t PasteWarningCount() { return ToastCount("Paste truncated"); }

// Typing on in a full box says so once, and again only after there was room in between.
void RegisterTypingInFullBoxWarnsOnce(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiChat", "TypingInFullBox_WarnsOnceUntilThereIsRoom");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        MessageBoxCaseState saved;
        const bool ready = StartMessageBoxCase(ctx, saved);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const char* const fullTitle = "Message box is full";
            const std::string full(kMessageBoxRoom, 'p');
            SmatchetToastManager::Instance().DismissAllLive();
            SmatchetToastManager::Instance().ClearHistory();
            ctx->ItemInput(kAiInputRef); // an empty box does not get the caret from ClearMessageBox
            for (std::size_t round = 1; round <= 2; ++round) {
                // A paste that fits exactly fills the box and says nothing.
                IM_CHECK_NO_RET(ClearMessageBox(ctx));
                ImGui::SetClipboardText(full.c_str());
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
                ctx->Yield(3);
                IM_CHECK_NO_RET(g_ui.assistantInputBuf == full);
                IM_CHECK_EQ_NO_RET(ToastCount(fullTitle), round - 1);

                for (int key = 0; key < 3; ++key) {
                    ctx->KeyChars("x");
                    ctx->Yield(2);
                    IM_CHECK_EQ_NO_RET(ToastCount(fullTitle), round);
                }
                IM_CHECK_NO_RET(g_ui.assistantInputBuf == full);
            }
            IM_CHECK_EQ_NO_RET(PasteWarningCount(), static_cast<std::size_t>(0)); // nothing was cut from a paste
            ImGui::SetClipboardText("");
        }
        SmatchetToastManager::Instance().DismissAllLive();
        FinishMessageBoxCase(ctx, saved, ready);
    };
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
            const std::size_t warnedBeforeTyping = PasteWarningCount() + ToastCount("Message box is full");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Home);
            ctx->KeyChars("Explain: ");
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.assistantInputBuf == want);
            IM_CHECK_EQ_NO_RET(PasteWarningCount() + ToastCount("Message box is full"), warnedBeforeTyping);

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

#endif // SMATCHET_WITH_AI

} // namespace

extern "C" void SmatchetRegisterAiChatPanelTests(ImGuiTestEngine* engine) {
    RegisterClearConversationUndo(engine);
    RegisterClearConversationFinal(engine);
    RegisterCopyMessageToClipboard(engine);
    RegisterPinBookmarkToggle(engine);
    RegisterKeyboardEnterSubmits(engine);
    RegisterHistoryPersistRoundTrip(engine);
#if defined(SMATCHET_WITH_WHISPER) && defined(SMATCHET_WITH_AI)
    RegisterModelBoxTakesDictatedText(engine);
#endif
#if defined(SMATCHET_WITH_AI)
    RegisterClearConversationCtrlZInMessageBox(engine);
    RegisterOpenRequestPutsCaretInInput(engine);
    RegisterRestoredOpenLeavesKeyboardAlone(engine);
    RegisterEscIdleLeavesInputKeepsText(engine);
    RegisterEscIdleHandsKeyboardBack(engine);
    RegisterEscWhileReplyingStopsItKeepsCaret(engine);
    RegisterEscIdleNoCaretNoOp(engine);
    RegisterOverlongPasteUndoRestoresPrompt(engine);
    RegisterOverlongPasteWarnsOnce(engine);
    RegisterTypingInFullBoxWarnsOnce(engine);
    RegisterOverlongPrefillCutsOnCharacter(engine);
    RegisterHistoryScrollUpStays(engine);
    RegisterPinJumpFromTheEndStays(engine);
    RegisterHistorySelectionSurvivesScrolling(engine);
    RegisterRetryOpeningKeepsTurns(engine);
    RegisterHistoryHeightsFollowTheFont(engine);
    RegisterHistoryCodeScrollsAlone(engine);
    RegisterPromptAiWaitsForTheReply(engine);
    RegisterBenchmarkRefusesABusyChat(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
