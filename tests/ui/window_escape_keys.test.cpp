// window_escape_keys.test.cpp — bucket-E coverage for what Esc does in the plain (non-modal) windows that close on
// it: Annotate and Report a Bug (docs/audits/INPUT_UX_AUDIT.md #91). User Info has its own file.
//
// What it locks in:
//   - Annotate: Esc with the window focused hides it.
//   - Report a Bug: Esc in an empty description closes the window; Cancel keeps the typed description for the next
//   open.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h" // DismissAllLive

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <string>

extern UiDrawSession g_ui;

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

bool OpenAnnotate(ImGuiTestContext* ctx) {
    SmatchetToastManager::Instance().DismissAllLive();
    const bool live = YieldUntil(ctx, [] {
        g_ui.showAnnotateAnalysis = true;
        return WindowIsLive(kAnnotateWindow);
    });
    if (live) {
        ctx->WindowFocus((std::string("//") + kAnnotateWindow).c_str());
        ctx->Yield(2);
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

} // namespace

extern "C" void SmatchetRegisterWindowEscapeKeysTests(ImGuiTestEngine* engine) {
    RegisterAnnotateEscHides(engine);
    RegisterBugReportEscOnEmpty(engine);
    RegisterBugReportCancelKeepsText(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
