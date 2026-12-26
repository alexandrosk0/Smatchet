// window_escape_keys.test.cpp — bucket-E coverage for what Esc does in the plain (non-modal) windows that close on
// it: Annotate and Report a Bug (docs/audits/INPUT_UX_AUDIT.md #91). User Info has its own file.
//
// What it locks in:
//   - Annotate: Esc with the window focused hides it, and a pasted callstack is still there on the next open.
//   - Annotate: Esc in its profile and assign dialogs closes the dialog only (issue #3201).
//   - Report a Bug: Esc in an empty description closes the window; with text typed it leaves the field and the next Esc
//   closes, and the description is there on the next open (issue #3236), as after Cancel.
//   - Report a Bug: Ctrl+Enter submits once, and not without a description or while a report is being sent.
//   - A held Esc closes one window, not the one beneath it too.
// And one placement rule of the same window:
//   - Annotate opens whole inside the work area, also when its saved place is partly outside it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "SmatchetUiSession.h"
#include "Ui/SmatchetDockNodeIds.h"
#include "Ui/SmatchetToast.h" // DismissAllLive
#include "Ui/SmatchetUI.h"    // SmatchetUI_ResetLayoutToDefault

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <string>

extern "C" void SmatchetUiTestOpenAnnotateProfileDialog(); // Ui/AnnotateAnalysisUi_Window.cpp, UI-test builds only
extern "C" void SmatchetUiTestOpenAnnotateAssignDialog();
extern "C" void SmatchetUiTestCountBugReportSubmits(bool on); // Ui/SmatchetBugReportUi.cpp, UI-test builds only
extern "C" int SmatchetUiTestBugReportSubmits();

namespace {

const char* kAnnotateWindow = "###AnnotateAnalysisModal";
const char* kBugWindow = "Report a Bug";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 180) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

bool ActiveItemIn(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    const ImGuiContext& g = *GImGui;
    return win != nullptr && g.ActiveId != 0 && g.ActiveIdWindow != nullptr && g.ActiveIdWindow->RootWindow == win;
}

// Floats the window over the whole work area when too little of it shows: an earlier test can leave it in a short dock
// slot, or hanging below the bottom edge of a small display, and items outside the visible part cannot be found.
void ShowWholeAnnotateWindow(ImGuiTestContext* ctx) {
    const ImGuiWindow* win = ImGui::FindWindowByName(kAnnotateWindow);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float bottom = (std::min)(win->Pos.y + win->Size.y, viewport->WorkPos.y + viewport->WorkSize.y);
    if (bottom - win->Pos.y >= ImGui::GetFontSize() * 24.0f) {
        return;
    }
    if (win->DockIsActive) {
        ctx->UndockWindow((std::string("//") + kAnnotateWindow).c_str());
        ctx->Yield(2);
    }
    ImGui::SetWindowPos(kAnnotateWindow, viewport->WorkPos, ImGuiCond_Always);
    ImGui::SetWindowSize(kAnnotateWindow, viewport->WorkSize, ImGuiCond_Always);
    ctx->Yield(2);
}

bool OpenAnnotate(ImGuiTestContext* ctx) {
    SmatchetToastManager::Instance().DismissAllLive();
    const bool live = YieldUntil(ctx, [] {
        g_ui.showAnnotateAnalysis = true;
        return WindowIsLive(kAnnotateWindow);
    });
    if (live) {
        ctx->WindowFocus((std::string("//") + kAnnotateWindow).c_str());
        ctx->Yield(2);
        ShowWholeAnnotateWindow(ctx);
    }
    return live;
}

std::string BugDescription() {
    return g_ui.bugReportDescBuf.empty() ? std::string() : std::string(g_ui.bugReportDescBuf.data());
}

// Opens the bug report with the caret in the description. `clear` drops text kept from an earlier open.
bool OpenBugReport(ImGuiTestContext* ctx, bool clear) {
    SmatchetToastManager::Instance().DismissAllLive();
    if (clear) {
        std::fill(g_ui.bugReportDescBuf.begin(), g_ui.bugReportDescBuf.end(), '\0');
    }
    g_ui.showBugReport = true;
    g_ui.bugReportOpenLatch = true;
    return YieldUntil(ctx, [] { return WindowIsLive(kBugWindow) && ActiveItemIn(kBugWindow); });
}

void CloseBugReport(ImGuiTestContext* ctx) {
    g_ui.showBugReport = false;
    ctx->Yield(2);
    std::fill(g_ui.bugReportDescBuf.begin(), g_ui.bugReportDescBuf.end(), '\0');
}

void RegisterAnnotateEscHides(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "Annotate_EscHidesTheWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenAnnotate(ctx));
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showAnnotateAnalysis; }, 20));
        g_ui.showAnnotateAnalysis = false;
        ctx->Yield(2);
    };
}

void RegisterAnnotateEscKeepsCallstack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "Annotate_EscKeepsThePastedCallstack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenAnnotate(ctx));
        const char* const field = "//###AnnotateAnalysisModal/**/##callstackpaste";
        ctx->ItemClick(field);
        ctx->KeyCharsReplace("Game!Foo::Bar()");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showAnnotateAnalysis; }, 20));
        IM_CHECK_NO_RET(OpenAnnotate(ctx));
        // Not ItemReadAsString: it presses Esc itself, which closes this window.
        ctx->ItemClick(field);
        const ImGuiInputTextState* text = ImGui::GetInputTextState(GImGui->ActiveId);
        IM_CHECK_STR_EQ_NO_RET(text != nullptr ? text->TextA.Data : "", "Game!Foo::Bar()");
        ctx->KeyCharsReplace("");
        ctx->Yield(2);
        g_ui.showAnnotateAnalysis = false;
        ctx->Yield(2);
    };
}

bool AnnotateIsWholeOnScreen() {
    const ImGuiWindow* win = ImGui::FindWindowByName(kAnnotateWindow);
    const ImRect work = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport())->GetWorkRect();
    return win != nullptr && win->Pos.x >= work.Min.x - 1.0f && win->Pos.y >= work.Min.y - 1.0f &&
           win->Pos.x + win->Size.x <= work.Max.x + 1.0f && win->Pos.y + win->Size.y <= work.Max.y + 1.0f;
}

// Closes the floating window at this rect and opens it again, as a start on a smaller display would find it.
void ReopenAnnotateFrom(ImGuiTestContext* ctx, const ImVec2& pos, const ImVec2& size) {
    ImGui::SetWindowPos(kAnnotateWindow, pos, ImGuiCond_Always);
    ImGui::SetWindowSize(kAnnotateWindow, size, ImGuiCond_Always);
    ctx->Yield(3);
    IM_CHECK_NO_RET(!AnnotateIsWholeOnScreen()); // left where it was put while it is open
    g_ui.showAnnotateAnalysis = false;
    ctx->Yield(3);
    IM_CHECK_NO_RET(!WindowIsLive(kAnnotateWindow));
    g_ui.showAnnotateAnalysis = true;
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive(kAnnotateWindow); }));
    ctx->Yield(3);
    IM_CHECK_NO_RET(AnnotateIsWholeOnScreen());
}

void RegisterAnnotateOpensOnScreen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "Annotate_OpensWholeOnScreen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        // An earlier test may have closed the bottom slot for good. A window docked to a dead id becomes an orphan
        // node.
        const ImGuiID slot = SmatchetDockNodeIds::kBottomPanel;
        if (ImGui::DockBuilderGetNode(slot) == nullptr) {
            SmatchetUI_ResetLayoutToDefault(g_ui);
            IM_CHECK(YieldUntil(ctx, [] { return !g_ui.pendingLayoutReset && g_ui.layoutForceDefaultsFrames == 0; }));
        }
        // A second tab keeps the slot alive while Annotate floats.
        const bool showLog = g_ui.showLogWindow;
        g_ui.showLogWindow = true;
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Log"); }));
        IM_CHECK(OpenAnnotate(ctx));
        const ImGuiWindow* win = ImGui::FindWindowByName(kAnnotateWindow);
        if (win->DockIsActive) {
            ctx->UndockWindow((std::string("//") + kAnnotateWindow).c_str());
            ctx->Yield(2);
        }
        IM_CHECK(!win->DockIsActive);
        const ImVec2 pos = win->Pos;
        const ImVec2 size = win->SizeFull;
        const ImRect work = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport())->GetWorkRect();
        const ImVec2 small(400.0f, 300.0f);
        ReopenAnnotateFrom(ctx, ImVec2(work.Min.x, work.Max.y - 150.0f), small); // hangs below the bottom edge
        IM_CHECK_NO_RET(ImFabs(win->SizeFull.y - small.y) <= 1.0f);              // moved, not shrunk
        ReopenAnnotateFrom(ctx, ImVec2(work.Max.x - 150.0f, work.Min.y), small); // past the right edge
        ReopenAnnotateFrom(ctx, work.Min, ImVec2(work.GetWidth() + 200.0f, work.GetHeight() + 200.0f)); // larger

        // Alone in a floating dock node, as after floating it with another tab and closing that one.
        const ImGuiID floatingNode = ImGui::DockBuilderAddNode(0, ImGuiDockNodeFlags_None);
        ImGui::DockBuilderSetNodePos(floatingNode, work.Min);
        ImGui::DockBuilderSetNodeSize(floatingNode, small);
        ImGui::DockBuilderDockWindow(kAnnotateWindow, floatingNode);
        ImGui::DockBuilderFinish(floatingNode);
        ctx->Yield(3);
        IM_CHECK_NO_RET(win->DockNode != nullptr && !win->DockIsActive);
        ReopenAnnotateFrom(ctx, ImVec2(work.Min.x, work.Max.y - 150.0f), small);
        IM_CHECK_NO_RET(win->DockId == floatingNode);
        ImGui::DockBuilderDockWindow(kAnnotateWindow, 0);
        ctx->Yield(2);
        IM_CHECK_NO_RET(win->DockId == 0);

        ImGui::SetWindowPos(kAnnotateWindow, pos, ImGuiCond_Always);
        ImGui::SetWindowSize(kAnnotateWindow, size, ImGuiCond_Always);
        ctx->Yield(2);
        // Back in its default slot, a reopened Annotate stays docked. Not through OpenAnnotate, which may float it.
        IM_CHECK(ImGui::DockBuilderGetNode(slot) != nullptr);
        ImGui::DockBuilderDockWindow(kAnnotateWindow, slot);
        IM_CHECK_NO_RET(YieldUntil(ctx, [win] { return win->DockIsActive; }));
        g_ui.showAnnotateAnalysis = false;
        ctx->Yield(3);
        IM_CHECK_NO_RET(!WindowIsLive(kAnnotateWindow));
        g_ui.showAnnotateAnalysis = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [win] { return win->DockIsActive; }));
        ctx->Yield(3);
        IM_CHECK_NO_RET(win->DockIsActive && win->DockId == slot);
        g_ui.showAnnotateAnalysis = false;
        g_ui.showLogWindow = showLog;
        ctx->Yield(2);
    };
}

// Keeps Esc down until it has repeated for a while (ImGui starts repeating after about a quarter of a second). Runs
// `afterPress` a few frames into the press.
template <typename Fn> void HoldEscape(ImGuiTestContext* ctx, Fn afterPress) {
    ctx->KeyDown(ImGuiKey_Escape);
    ctx->Yield(3);
    afterPress();
    YieldUntil(ctx, [] { return ImGui::GetKeyData(ImGuiKey_Escape)->DownDuration > 0.8f; }, 600);
    ctx->KeyUp(ImGuiKey_Escape);
    ctx->Yield(2);
}

void EscInDialogKeepsAnnotate(ImGuiTestContext* ctx, void (*openDialog)()) {
    IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
    IM_CHECK(OpenAnnotate(ctx));
    openDialog();
    const bool opened = YieldUntil(ctx, [] { return GImGui->OpenPopupStack.Size > 0; }, 30);
    IM_CHECK_NO_RET(opened);
    if (opened) {
        ctx->Yield(3);
        HoldEscape(ctx, [] {});
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, 0);
        IM_CHECK_NO_RET(g_ui.showAnnotateAnalysis);
        // The window is back in charge of the key.
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showAnnotateAnalysis; }, 20));
    }
    g_ui.showAnnotateAnalysis = false;
    ctx->Yield(2);
}

void RegisterAnnotateDialogs(ImGuiTestEngine* engine) {
    ImGuiTest* profile = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "Annotate_EscInTheProfileDialogKeepsTheWindow");
    profile->TestFunc = [](ImGuiTestContext* ctx) {
        EscInDialogKeepsAnnotate(ctx, &SmatchetUiTestOpenAnnotateProfileDialog);
    };
    ImGuiTest* assign = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "Annotate_EscInTheAssignDialogKeepsTheWindow");
    assign->TestFunc = [](ImGuiTestContext* ctx) {
        EscInDialogKeepsAnnotate(ctx, &SmatchetUiTestOpenAnnotateAssignDialog);
    };
}

// Esc closes User Info and is still held when Annotate gets the keyboard.
void RegisterHeldEscClosesOneWindow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "UserInfo_HeldEscLeavesTheWindowBeneath");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenAnnotate(ctx));
        g_ui.showUserInfo = true;
        const bool live = YieldUntil(ctx, [] {
            g_ui.requestUserInfoFocus = true;
            return WindowIsLive("User Info");
        });
        IM_CHECK_NO_RET(live);
        if (live) {
            ctx->WindowFocus("//User Info");
            ctx->Yield(2);
            HoldEscape(ctx, [ctx] {
                IM_CHECK_NO_RET(!g_ui.showUserInfo);
                ctx->WindowFocus((std::string("//") + kAnnotateWindow).c_str());
            });
            IM_CHECK_NO_RET(g_ui.showAnnotateAnalysis);
        }
        g_ui.showUserInfo = false;
        g_ui.showAnnotateAnalysis = false;
        ctx->Yield(2);
    };
}

void RegisterBugReportEscKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "BugReport_EscKeepsTheTypedDescription");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenBugReport(ctx, /*clear=*/true));
        ctx->KeyChars("it broke");
        ctx->Yield(2);
        HoldEscape(ctx, [] {}); // leaves the field; the held key does nothing more
        IM_CHECK_NO_RET(g_ui.showBugReport);
        IM_CHECK_NO_RET(!ActiveItemIn(kBugWindow));
        IM_CHECK_STR_EQ_NO_RET(BugDescription().c_str(), "it broke");
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showBugReport; }, 20));
        IM_CHECK_NO_RET(OpenBugReport(ctx, /*clear=*/false));
        IM_CHECK_STR_EQ_NO_RET(BugDescription().c_str(), "it broke");
        CloseBugReport(ctx);
    };
}

void RegisterBugReportEscOnEmpty(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "BugReport_EscOnEmptyDescriptionCloses");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenBugReport(ctx, /*clear=*/true));
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showBugReport; }, 20));
        CloseBugReport(ctx);
    };
}

void RegisterBugReportCancelKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "BugReport_CancelKeepsTheDescription");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        IM_CHECK(OpenBugReport(ctx, /*clear=*/true));
        ctx->KeyChars("it broke");
        ctx->Yield(2);
        ctx->SetRef(kBugWindow);
        ctx->ItemClick("Cancel");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.showBugReport; }, 20));
        IM_CHECK_NO_RET(OpenBugReport(ctx, /*clear=*/false));
        IM_CHECK_STR_EQ_NO_RET(BugDescription().c_str(), "it broke");
        CloseBugReport(ctx);
    };
}

void RegisterBugReportCtrlEnter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowEscapeKeys", "BugReport_CtrlEnterSubmitsOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        const std::string relayBefore = g_ui.cfg.BugReportRelayUrl;
        g_ui.cfg.BugReportRelayUrl = "https://relay.invalid/"; // a destination, so that Submit is on
        SmatchetUiTestCountBugReportSubmits(true);             // nothing is sent from here on
        const bool open = OpenBugReport(ctx, /*clear=*/true);
        IM_CHECK_NO_RET(open);
        if (open) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(SmatchetUiTestBugReportSubmits(), 0); // no description

            ctx->KeyChars("it broke");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(SmatchetUiTestBugReportSubmits(), 1);
            IM_CHECK_NO_RET(g_ui.bugReportInFlight);
            IM_CHECK_STR_EQ_NO_RET(BugDescription().c_str(), "it broke");

            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(SmatchetUiTestBugReportSubmits(), 1); // being sent
        }
        g_ui.bugReportInFlight = false;
        CloseBugReport(ctx);
        SmatchetUiTestCountBugReportSubmits(false);
        g_ui.cfg.BugReportRelayUrl = relayBefore;
    };
}

} // namespace

extern "C" void SmatchetRegisterWindowEscapeKeysTests(ImGuiTestEngine* engine) {
    RegisterAnnotateEscHides(engine);
    RegisterAnnotateEscKeepsCallstack(engine);
    RegisterAnnotateDialogs(engine);
    RegisterAnnotateOpensOnScreen(engine);
    RegisterHeldEscClosesOneWindow(engine);
    RegisterBugReportEscOnEmpty(engine);
    RegisterBugReportEscKeepsText(engine);
    RegisterBugReportCancelKeepsText(engine);
    RegisterBugReportCtrlEnter(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
