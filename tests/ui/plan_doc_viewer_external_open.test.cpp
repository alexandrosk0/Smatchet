// plan_doc_viewer_external_open.test.cpp — bucket-E coverage for opening an
// arbitrary markdown file in the Plan Docs viewer via
// smatchet::PlanDocViewerOpenExternalFile (the Core entry point behind both the
// OS drag-and-drop callback and the "Open..." dialog).
//
// The OS drop event itself (glfwSetDropCallback) cannot be synthesized by the
// ImGui Test Engine; MarkdownFileDropCallback in StandaloneBoot_detail.cpp is a
// thin extension filter over this entry point, and its registration runs on
// every bucket-E boot. So the API is what is exercised here.
//
// STRUCTURAL probe: under the harness the doc scanner finds no repo docs (the
// repo root is not the CWD at runtime — see data_dependent_windows_smoke.test.cpp
// case 3), so before this feature the picker combo could never appear. After
// PlanDocViewerOpenExternalFile the combined list holds the external file, the
// window must open + focus itself, and "##plan_doc_picker" must render — that
// combo appearing IS the proof the dropped entry populated the picker.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetPlanDocViewerUi.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "ToastHistoryTestHelpers.h"
#include "Ui/SmatchetFileDrop.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace {

// Yield frames until predicate returns true or the frame budget is exhausted.
// Returns true if the predicate became true within the budget.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// The history entries whose text names `text`. Once frames run, a background sync can add toasts of its own.
std::vector<ToastHistoryEntry> HistoryNaming(const std::string& text) {
    std::vector<ToastHistoryEntry> found;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Message.find(text) != std::string::npos) {
            found.push_back(entry);
        }
    }
    return found;
}

// True once a top-level window with `title` exists and is Active (Begin()
// returned true this frame, so its children were submitted).
bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// Write a small markdown file under the OS temp dir. Returns the generic-form
// absolute path, or empty on failure (the test then SKIPs rather than asserting
// on an environment problem). The name carries a per-process random suffix so
// parallel CI shards on one machine never race on the same file.
std::string WriteTempMarkdownFile(const char* extension = ".md") {
    std::error_code ec;
    ghc::filesystem::path dir = ghc::filesystem::temp_directory_path(ec);
    if (ec) {
        return std::string();
    }
    std::random_device rd;
    const std::string name = "smatchet_uitest_external_open_" + std::to_string(rd()) + extension;
    const ghc::filesystem::path p = dir / name;
    std::ofstream out(p.generic_string().c_str(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return std::string();
    }
    out << "# External doc\n\nOpened via PlanDocViewerOpenExternalFile.\n";
    out.close();
    return p.generic_string();
}

void RegisterExternalOpenPopulatesPicker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "ExternalFile_OpensViewerAndPopulatesPicker");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo(
                "SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted under UiTestScenario");
            return;
        }

        const std::string mdPath = WriteTempMarkdownFile();
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .md file for the external-open probe");
            return;
        }

        smatchet::PlanDocViewerOpenExternalFile(g_ui, mdPath);
        // The entry point must open + focus the window itself — that is the
        // whole point of the drop path (no menu interaction involved).
        IM_CHECK_NO_RET(g_ui.showPlanDocViewer);

        ctx->SetRef("Plan Docs");
        const bool visible = YieldUntil(ctx, [&] {
            g_ui.requestPlanDocViewerFocus = true; // re-arm: docked-tab focus can take frames
            return WindowIsLive("Plan Docs");
        });
        IM_CHECK_NO_RET(visible);

        if (visible) {
            // The harness CWD has no docs/ tree, so the scan lands empty; only
            // the external entry can put the picker on screen. Pre-feature this
            // branch rendered the "No plan docs found" empty state instead.
            const bool pickerAppeared = YieldUntil(ctx, [&] { return ctx->ItemExists("##plan_doc_picker"); });
            IM_CHECK_NO_RET(pickerAppeared);
        }

        g_ui.showPlanDocViewer = false;
        ctx->Yield();
        // The temp file is deliberately LEFT in place: the viewer's process-
        // lifetime state keeps this path selected, and deleting it would make
        // every later test that opens "Plan Docs" render the unreadable-file
        // error body. The OS temp dir owns the (tiny, uniquely named) residue.
    };
}

// ---- OS file drop (PlanDocViewerOpenDroppedPaths) ---------------------------
// The drop event itself cannot be synthesized, so the cases call the entry point the
// drop callback forwards to. The toast history is the observation seam; it is cleared
// first because it stops growing once it reaches its cap. The call is synchronous, so
// the history is read straight after it with no frame in between.

// A drop with nothing the viewer opens: one warning that says so, and the window stays shut.
void RegisterDropAllRejected(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_AllRejected_RaisesWarning");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;

        std::vector<std::string> dropped;
        dropped.push_back("C:/x/shot.png");
        dropped.push_back("C:/x/data.csv");
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, dropped);

        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.History().size()), 1); // whole history: same frame as ClearHistory
        const ToastHistoryEntry* entry = toast_ui_test::FindToast("not opened");
        IM_CHECK_NO_RET(entry != nullptr);
        if (entry != nullptr) {
            IM_CHECK_NO_RET(entry->Type == ToastType::Warning);
            IM_CHECK_NO_RET(entry->Message.find("2") != std::string::npos);
            IM_CHECK_NO_RET(entry->Message.find(".md") != std::string::npos);
        }
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        toasts.DismissAllLive(); // the notice would sit over a later case's click target
        ctx->Yield();
    };
}

// A mixed drop: the markdown opens, and one notice gives the count that did not.
void RegisterDropMixed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_Mixed_OpensMarkdownAndSaysWhatWasNot");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string mdPath = WriteTempMarkdownFile();
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .md file for the drop probe");
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;

        std::vector<std::string> dropped;
        dropped.push_back(mdPath);
        dropped.push_back("C:/x/a.log");
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, dropped);

        IM_CHECK_NO_RET(g_ui.showPlanDocViewer);
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.History().size()), 1); // whole history: same frame as ClearHistory
        const ToastHistoryEntry* entry = toast_ui_test::FindToast("not opened");
        IM_CHECK_NO_RET(entry != nullptr);
        if (entry != nullptr) {
            IM_CHECK_NO_RET(entry->Type == ToastType::Info);
            IM_CHECK_NO_RET(entry->Message.find("1 of 2") != std::string::npos);
        }
        g_ui.showPlanDocViewer = false;
        toasts.DismissAllLive(); // the notice would sit over a later case's click target
        ctx->Yield();
    };
}

// Markdown only, with an upper-case extension: it opens and nothing is said.
void RegisterDropMarkdownOnly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_MarkdownOnly_NoNotice");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string mdPath = WriteTempMarkdownFile(".MD");
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .MD file for the drop probe");
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;

        std::vector<std::string> dropped;
        dropped.push_back(mdPath);
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, dropped);

        IM_CHECK_NO_RET(g_ui.showPlanDocViewer);
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.History().size()), 0); // whole history: same frame as ClearHistory
        g_ui.showPlanDocViewer = false;
        ctx->Yield();
    };
}

// Through the drop seam (Ui/SmatchetFileDrop.h), as the standalone GLFW drop callback posts it: the
// drop waits for the next frame, no drop zone claims it, and SmatchetUI::Draw hands it to the Plan Docs
// viewer at the end of that frame. The point lies outside the window, so no zone could take it.
void RegisterDropThroughSeamUnclaimed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_ThroughSeam_UnclaimedOpensPlanDocs");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string mdPath = WriteTempMarkdownFile();
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .md file for the drop probe");
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;

        std::vector<std::string> dropped;
        dropped.push_back(mdPath);
        dropped.push_back("C:/x/notes.txt");
        smatchet::ui::PostFileDrop(dropped, -50.0f, -50.0f);
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer); // nothing happens before a frame runs
        ctx->Yield(2);

        IM_CHECK_NO_RET(g_ui.showPlanDocViewer);
        // The .txt was not opened.
        IM_CHECK_EQ_NO_RET(static_cast<int>(HistoryNaming("1 of 2").size()), 1);
        g_ui.showPlanDocViewer = false;
        toasts.DismissAllLive();
        ctx->Yield();
    };
}

// A dropped file the viewer cannot read leaves the picker and raises one warning that names it.
void RegisterDropUnreadableIsForgotten(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_Unreadable_WarnsAndLeavesThePicker");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        std::vector<std::string> dropped;
        dropped.push_back("/smatchet-uitest-no-such-dir/missing_doc.md");
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, dropped);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !HistoryNaming("missing_doc.md").empty(); }));
        // The row is gone, so nothing reads it again: no second warning.
        ctx->Yield(30);
        const std::vector<ToastHistoryEntry> warnings = HistoryNaming("missing_doc.md");
        IM_CHECK_EQ_NO_RET(static_cast<int>(warnings.size()), 1);
        IM_CHECK_NO_RET(!warnings.empty() && warnings.front().Type == ToastType::Warning);
        g_ui.showPlanDocViewer = false;
        toasts.DismissAllLive();
        ctx->Yield();
    };
}

// An unreadable file first in a drop: the viewer moves on to the next file of that drop.
void RegisterDropUnreadableThenReadable(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_UnreadableFirst_ShowsTheNextOne");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string mdPath = WriteTempMarkdownFile();
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .md file for the drop probe");
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        const std::string missing = "/smatchet-uitest-no-such-dir/missing_first.md";
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, {missing, mdPath});
        IM_CHECK_STR_EQ_NO_RET(smatchet::PlanDocViewerSelectedPathForTest().c_str(), missing.c_str());
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !HistoryNaming("missing_first.md").empty(); }));
        IM_CHECK_STR_EQ_NO_RET(smatchet::PlanDocViewerSelectedPathForTest().c_str(), mdPath.c_str());
        g_ui.showPlanDocViewer = false;
        toasts.DismissAllLive();
        ctx->Yield();
    };
}

// A drop while a text field has the caret does not open the viewer over it: a toast offers to.
void RegisterDropWhileTypingKeepsCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PlanDocViewerExternalOpen", "Drop_WhileTyping_KeepsTheCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string mdPath = WriteTempMarkdownFile();
        if (mdPath.empty()) {
            ctx->LogInfo("SKIP: could not write a temp .md file for the drop probe");
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;
        g_ui.requestPlanDocViewerFocus = false;

        std::vector<std::string> dropped;
        dropped.push_back(mdPath);
        dropped.push_back("/smatchet-uitest/picture.png");
        const bool wantedText = ImGui::GetIO().WantTextInput;
        ImGui::GetIO().WantTextInput = true; // what an active text field sets; the call reads it at once
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, dropped);
        ImGui::GetIO().WantTextInput = wantedText;

        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        IM_CHECK_NO_RET(!g_ui.requestPlanDocViewerFocus);
        // One toast offers to open the document, the other says the picture stays out; neither claims it was opened.
        std::function<void()> open;
        for (const ToastHistoryEntry& entry : toasts.History()) {
            IM_CHECK_NO_RET(entry.Message.find("Opened") == std::string::npos);
            if (entry.RowAction) {
                open = entry.RowAction;
            }
        }
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.History().size()), 2); // whole history: same frame as ClearHistory
        // Another file is dropped before the toast is clicked: the toast still opens its own.
        const std::string laterPath = WriteTempMarkdownFile();
        smatchet::PlanDocViewerOpenDroppedPaths(g_ui, {laterPath});
        IM_CHECK_STR_EQ_NO_RET(smatchet::PlanDocViewerSelectedPathForTest().c_str(), laterPath.c_str());
        g_ui.showPlanDocViewer = false;
        if (open) {
            open();
        }
        IM_CHECK_STR_EQ_NO_RET(smatchet::PlanDocViewerSelectedPathForTest().c_str(), mdPath.c_str());
        IM_CHECK_NO_RET(g_ui.showPlanDocViewer); // the toast's action opened it
        g_ui.showPlanDocViewer = false;
        toasts.DismissAllLive();
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterPlanDocViewerExternalOpenTests(ImGuiTestEngine* engine) {
    RegisterExternalOpenPopulatesPicker(engine);
    RegisterDropAllRejected(engine);
    RegisterDropMixed(engine);
    RegisterDropMarkdownOnly(engine);
    RegisterDropThroughSeamUnclaimed(engine);
    RegisterDropUnreadableIsForgotten(engine);
    RegisterDropUnreadableThenReadable(engine);
    RegisterDropWhileTypingKeepsCaret(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
