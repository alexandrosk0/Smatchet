// annotate_entry_scroll.test.cpp — bucket-E: the Entry tab of the Annotate window opens scrolled to the callstack's
// line, once, also in a file of thousands of lines (#3193).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cmath>

// Seams in Ui/AnnotateAnalysisUi_Worker.cpp (SMATCHET_BUILD_UI_TESTS only).
extern "C" void SmatchetUiTestAnnotateEntryTabBegin(int lineCount, int targetLine);
extern "C" void SmatchetUiTestDrawAnnotateEntryTab(AppController* app);
extern "C" bool SmatchetUiTestAnnotateEntryTabScrolled();
extern "C" void SmatchetUiTestAnnotateEntryTabEnd();

namespace {

constexpr int kLines = 3000;
constexpr int kTarget = 2000;

// The scrolling window of the lines, as last drawn.
ImGuiWindow* g_linesWindow = nullptr;

void DrawHost(ImGuiTestContext*) {
    g_linesWindow = nullptr;
    ImGui::SetNextWindowSize(ImVec2(900, 500), ImGuiCond_Always);
    if (ImGui::Begin("SmatchetTest::AnnotateEntryScroll")) {
        SmatchetUiTestDrawAnnotateEntryTab(SmatchetActiveUiTestAppController());
        if (const ImGuiTable* table = ImGui::TableFindByID(ImGui::GetID("ann"))) {
            g_linesWindow = table->InnerWindow;
        }
    }
    ImGui::End();
}

void RegisterOpensAtTargetLineOnce(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AnnotateEntry", "OpensAtTargetLineOnce");
    t->GuiFunc = DrawHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        SmatchetUiTestAnnotateEntryTabBegin(kLines, kTarget);
        ctx->Yield(6);
        IM_CHECK_NO_RET(SmatchetUiTestAnnotateEntryTabScrolled());
        IM_CHECK_NO_RET(g_linesWindow != nullptr);
        if (g_linesWindow != nullptr) {
            // The target line is in the middle of the view.
            const float rowHeight = g_linesWindow->ContentSize.y / static_cast<float>(kLines);
            const float middle = g_linesWindow->Scroll.y + g_linesWindow->InnerRect.GetHeight() * 0.5f;
            IM_CHECK_NO_RET(std::fabs(middle / rowHeight - static_cast<float>(kTarget)) < 3.0f);

            // The view stays where the user scrolls it.
            ImGui::SetScrollY(g_linesWindow, 0.0f);
            ctx->Yield(6);
            IM_CHECK_NO_RET(g_linesWindow != nullptr && g_linesWindow->Scroll.y == 0.0f);
        }

        // A line the file does not have: the view stays at the top.
        SmatchetUiTestAnnotateEntryTabBegin(kLines, kLines + 1);
        ctx->Yield(6);
        IM_CHECK_NO_RET(SmatchetUiTestAnnotateEntryTabScrolled()); // and nothing looks for the line again
        IM_CHECK_NO_RET(g_linesWindow != nullptr && g_linesWindow->Scroll.y == 0.0f);
        SmatchetUiTestAnnotateEntryTabEnd();
        g_linesWindow = nullptr;
    };
}

} // namespace

extern "C" void SmatchetRegisterAnnotateEntryScrollTests(ImGuiTestEngine* engine) {
    RegisterOpensAtTargetLineOnce(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
