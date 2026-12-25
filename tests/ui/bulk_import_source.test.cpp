// bulk_import_source.test.cpp — bucket-E coverage for the source half of the Bulk Import window
// (SmatchetBulkTicketsUi.cpp, INPUT_UX_AUDIT #57): what is parsed, and when.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <string>

namespace {

const char* const kWindow = "Bulk Import Issues";
const char* const kOneRow = "summary,labels\nFirst issue,a\n";
const char* const kTwoRows = "summary,labels\nFirst issue,a\nSecond issue,b\n";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// The window, open and in front, on a view that names a project so that a preview needs no question. Puts everything
// back when the case ends.
class ImportWindow {
  public:
    explicit ImportWindow(ImGuiTestContext* ctx) : ctx_(ctx), app_(SmatchetActiveUiTestAppController()) {
        IM_CHECK_SILENT(app_ != nullptr);
        query_ = g_ui.cfg.JqlQuery;
        clipboard_ = ImGui::GetClipboardText() != nullptr ? ImGui::GetClipboardText() : "";
        dialog_ = g_ui.openFileDialogAvailable;
        g_ui.cfg.JqlQuery = "project = TEST";
        g_ui.showBulkImport = true;
        ready_ = YieldUntil(ctx_, [] {
            g_ui.requestBulkImportFocus = true;
            const ImGuiWindow* win = ImGui::FindWindowByName(kWindow);
            return win != nullptr && win->Active && !win->Hidden && !win->SkipItems;
        });
        IM_CHECK_SILENT(ready_);
        ctx_->SetRef(kWindow);
    }
    ~ImportWindow() {
        if (app_ == nullptr) {
            return; // nothing was changed
        }
        g_ui.showBulkImport = false;
        g_ui.cfg.JqlQuery = query_;
        g_ui.openFileDialogAvailable = dialog_;
        ImGui::SetClipboardText(clipboard_.c_str());
        ctx_->Yield(2); // the window drops its text and preview on the first frame it is closed
    }
    ImportWindow(const ImportWindow&) = delete;
    ImportWindow& operator=(const ImportWindow&) = delete;

    bool Ready() const { return ready_; }

    void Paste(const char* text) {
        ImGui::SetClipboardText(text);
        ctx_->ItemClick("Paste clipboard");
        ctx_->Yield(2);
    }
    static std::size_t Rows() { return g_ui.bulkImportPreview.Rows.size(); }

  private:
    ImGuiTestContext* ctx_;
    AppController* app_;
    std::string query_;
    std::string clipboard_;
    bool dialog_ = false;
    bool ready_ = false;
};

// Pins the window as it is before the source is previewed by itself: only the button parses.
void PasteWaitsForTheButton(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kOneRow);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(0));
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    window.Paste(kTwoRows);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    ctx->ComboClick("##bulkImportFmt/CSV");
    ctx->Yield(2);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
}

// Another parse of the same text keeps the rows a run already created.
void ParseKeepsCreatedRows(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kTwoRows);
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK_EQ(g_ui.bulkImportStatus.size(), static_cast<std::size_t>(2));
    g_ui.bulkImportStatus[0] = "ok TEST-1";
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK_EQ(g_ui.bulkImportStatus.size(), static_cast<std::size_t>(2));
    IM_CHECK_STR_EQ(g_ui.bulkImportStatus[0].c_str(), "ok TEST-1");
    IM_CHECK_STR_EQ(g_ui.bulkImportStatus[1].c_str(), "");
}

} // namespace

extern "C" void SmatchetRegisterBulkImportSourceTests(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "BulkImport", "Source_PasteWaitsForTheButton")->TestFunc = PasteWaitsForTheButton;
    IM_REGISTER_TEST(engine, "BulkImport", "Source_ParseKeepsCreatedRows")->TestFunc = ParseKeepsCreatedRows;
}

#endif // SMATCHET_BUILD_UI_TESTS
