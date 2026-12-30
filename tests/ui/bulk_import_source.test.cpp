// bulk_import_source.test.cpp — bucket-E coverage for the source half of the Bulk Import window
// (SmatchetBulkTicketsUi.cpp, INPUT_UX_AUDIT #57): a pasted or picked file is previewed without a press on
// Parse preview, another format parses the text again, and an edit after that marks the preview as out of date.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "SmatchetLocalizedImGui.h"            // InsertDictatedText
#include "SmatchetUiSession.h"
#include "Tracker/IssueDraft.h" // IssueCreateResult
#include "Ui/BulkImportStatusPure.h"
#include "Ui/PendingActionSubmitAsync.h" // WaitsForSiteText
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdio>
#include <functional>
#include <future>
#include <string>
#include <utility>
#include <vector>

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

// What the replaced file picker answers. The app has no way to hand its own handler back, so the replacement stays for
// the rest of the run and answers "nothing picked" once the case is over.
std::vector<std::string>& PickedPaths() {
    static std::vector<std::string> paths;
    return paths;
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
        PickedPaths().clear();
        g_ui.showBulkImport = false;
        g_ui.cfg.JqlQuery = query_;
        g_ui.openFileDialogAvailable = dialog_;
        ImGui::SetClipboardText(clipboard_.c_str());
        ctx_->Yield(2); // the window drops its text and preview on the first frame it is closed
    }
    ImportWindow(const ImportWindow&) = delete;
    ImportWindow& operator=(const ImportWindow&) = delete;

    bool Ready() const { return ready_; }
    AppController& App() { return *app_; }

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

class TempCsv {
  public:
    explicit TempCsv(const char* text) : path_("smatchet_bulk_import_source_test.csv") {
        if (std::FILE* f = std::fopen(path_.c_str(), "wb")) {
            std::fputs(text, f);
            std::fclose(f);
        }
    }
    ~TempCsv() { std::remove(path_.c_str()); }
    TempCsv(const TempCsv&) = delete;
    TempCsv& operator=(const TempCsv&) = delete;
    const std::string& Path() const { return path_; }

  private:
    std::string path_;
};

void PasteIsPreviewed(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kOneRow);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    IM_CHECK(!g_ui.bulkImportPreviewStale);
    window.Paste(kTwoRows);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(2));
}

void PastedDuringARunWaits(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kTwoRows);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(2));
    // A run whose rows are all still out: nothing is submitted, and nothing ends it.
    g_ui.bulkImportStatus.assign(2, "ok TEST-1");
    g_ui.bulkImportCompleted = 0;
    g_ui.bulkImportRunning = true;
    window.Paste(kOneRow);
    const std::size_t rowsDuringRun = ImportWindow::Rows();
    const bool stale = g_ui.bulkImportPreviewStale;
    g_ui.bulkImportRunning = false;
    ctx->Yield(2);
    IM_CHECK_EQ(rowsDuringRun, static_cast<std::size_t>(2));
    IM_CHECK(stale);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(2)); // the results stay until the user asks
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    IM_CHECK(!g_ui.bulkImportPreviewStale);
}

// A row that waits for the settings and not for the tracker says so: a reconnect does not send it.
void HeldRowSaysWhatItWaitsFor(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    const auto statusOf = [ctx, &window](bool heldForSite) {
        window.Paste(kOneRow);
        std::promise<IssueCreateResult> answered;
        IssueCreateResult result;
        result.QueuedOfflineId = 12;
        result.HeldForSite = heldForSite;
        answered.set_value(result);
        g_ui.bulkImportFutures.clear();
        g_ui.bulkImportFutures.push_back(answered.get_future());
        g_ui.bulkImportStatus.assign(1, smatchet::ui::bulkimport::kSubmittingStatus);
        g_ui.bulkImportCompleted = 0;
        g_ui.bulkImportRunning = true;
        (void)YieldUntil(ctx, [] { return !g_ui.bulkImportRunning; });
        return g_ui.bulkImportStatus.empty() ? std::string() : g_ui.bulkImportStatus.front();
    };
    const std::string held = statusOf(true);
    IM_CHECK_STR_EQ(held.c_str(),
                    smatchet::ui::bulkimport::QueuedOfflineStatus(12, smatchet::ui::WaitsForSiteText()).c_str());
    IM_CHECK_STR_EQ(statusOf(false).c_str(), "queued offline #12");
}

void EditMarksThePreviewStale(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    ctx->ItemInput("##bulkImportText");
    ctx->KeyChars("x");
    ctx->Yield();
    IM_CHECK(!g_ui.bulkImportPreviewStale); // no preview yet
    window.Paste(kOneRow);
    ctx->ItemInput("##bulkImportText");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
    ctx->KeyChars("Second issue");
    ctx->Yield();
    IM_CHECK(g_ui.bulkImportPreviewStale);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK(!g_ui.bulkImportPreviewStale);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(2));
}

#if defined(SMATCHET_WITH_WHISPER)
// Dictated text changes the source like typed text does, also when the text fills its buffer.
void DictationMarksThePreviewStale(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kOneRow);
    ctx->ItemInput("##bulkImportText");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
    ctx->Yield(2);
    IM_CHECK(!g_ui.bulkImportPreviewStale);
    SmatchetLocalizedImGui::InsertDictatedText("Second issue");
    ctx->Yield(2);
    IM_CHECK(g_ui.bulkImportPreviewStale);
    ctx->ItemClick("Parse preview");
    ctx->Yield();
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(2));
}
#endif

void AnotherFormatParsesAgain(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kOneRow);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
    ctx->ComboClick("##bulkImportFmt/JSON");
    ctx->Yield(2);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(0)); // the text is not JSON
    IM_CHECK(!g_ui.bulkImportError.empty());
    ctx->ComboClick("##bulkImportFmt/CSV");
    ctx->Yield(2);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(1));
}

// Rows a run already created stay created through a parse that shows no rows, so Run import cannot send them again.
void CreatedRowsSurviveAnotherFormat(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kTwoRows);
    IM_CHECK_EQ(g_ui.bulkImportStatus.size(), static_cast<std::size_t>(2));
    g_ui.bulkImportStatus[0] = "ok TEST-1"; // what a partly failed run leaves
    g_ui.bulkImportStatus[1] = "HTTP 500";
    ctx->ComboClick("##bulkImportFmt/JSON");
    ctx->Yield(2);
    IM_CHECK_EQ(ImportWindow::Rows(), static_cast<std::size_t>(0));
    ctx->ComboClick("##bulkImportFmt/Auto");
    ctx->Yield(2);
    IM_CHECK_EQ(g_ui.bulkImportStatus.size(), static_cast<std::size_t>(2));
    IM_CHECK_STR_EQ(g_ui.bulkImportStatus[0].c_str(), "ok TEST-1");
    IM_CHECK_STR_EQ(g_ui.bulkImportStatus[1].c_str(), "");
    IM_CHECK_EQ(g_ui.bulkImportCompleted, static_cast<std::size_t>(1));
}

void BrowsedFileIsPreviewed(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    const TempCsv file(kTwoRows);
    window.App().SetOpenFilePathsHandler(
        [](bool, const std::string&, std::function<void(std::vector<std::string>)> onComplete) {
            if (onComplete) {
                onComplete(PickedPaths());
            }
        });
    g_ui.openFileDialogAvailable = true;
    ctx->Yield();
    ctx->ItemClick("Browse..."); // cancelled: nothing changes
    ctx->Yield(2);
    IM_CHECK(!g_ui.bulkImportLoadInFlight);
    IM_CHECK_STR_EQ(g_ui.bulkImportPathBuf, "");
    PickedPaths().assign(1, file.Path());
    ctx->ItemClick("Browse...");
    IM_CHECK(YieldUntil(ctx, [] { return ImportWindow::Rows() == 2; }));
    IM_CHECK_STR_EQ(g_ui.bulkImportPathBuf, file.Path().c_str());
    IM_CHECK(g_ui.bulkImportError.empty());
}

bool TooltipOpen() {
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->Active && !w->Hidden && (w->Flags & ImGuiWindowFlags_Tooltip) != 0) {
            return true;
        }
    }
    return false;
}

// A status too long for its column can be read in a tooltip; one that fits opens none.
void ClippedStatusShowsATooltip(ImGuiTestContext* ctx) {
    ImportWindow window(ctx);
    if (!window.Ready()) {
        return;
    }
    window.Paste(kOneRow);
    const auto tooltipFor = [ctx](const std::string& status) {
        g_ui.bulkImportStatus.assign(1, status);
        ctx->MouseMoveToPos(ImVec2(0.0f, 0.0f));
        SmatchetToastManager::Instance().DismissAllLive(); // one can cover the cell
        IM_CHECK_SILENT_RETV(YieldUntil(ctx, [] { return !TooltipOpen(); }), -1);
        ctx->Yield(30); // the toasts fade out
        const ImGuiTable* const table = ImGui::TableFindByID(ctx->GetID("bulkImportPreview"));
        IM_CHECK_SILENT_RETV(table != nullptr, -1);
        // The import's only row was the last one drawn.
        ctx->MouseMoveToPos(ImVec2(table->Columns[4].WorkMinX + 10.0f, (table->RowPosY1 + table->RowPosY2) * 0.5f));
        return YieldUntil(ctx, TooltipOpen, 120) ? 1 : 0;
    };
    IM_CHECK_EQ(tooltipFor(smatchet::ui::bulkimport::QueuedOfflineStatus(12, smatchet::ui::WaitsForSiteText())), 1);
    IM_CHECK_EQ(tooltipFor("ok TEST-1"), 0);
}

} // namespace

extern "C" void SmatchetRegisterBulkImportSourceTests(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "BulkImport", "Source_PasteIsPreviewed")->TestFunc = PasteIsPreviewed;
    IM_REGISTER_TEST(engine, "BulkImport", "Source_PastedDuringARunWaits")->TestFunc = PastedDuringARunWaits;
    IM_REGISTER_TEST(engine, "BulkImport", "Run_HeldRowSaysWhatItWaitsFor")->TestFunc = HeldRowSaysWhatItWaitsFor;
    IM_REGISTER_TEST(engine, "BulkImport", "Run_ClippedStatusShowsATooltip")->TestFunc = ClippedStatusShowsATooltip;
    IM_REGISTER_TEST(engine, "BulkImport", "Source_EditMarksThePreviewStale")->TestFunc = EditMarksThePreviewStale;
#if defined(SMATCHET_WITH_WHISPER)
    IM_REGISTER_TEST(engine, "BulkImport", "Source_DictationMarksThePreviewStale")->TestFunc =
        DictationMarksThePreviewStale;
#endif
    IM_REGISTER_TEST(engine, "BulkImport", "Source_AnotherFormatParsesAgain")->TestFunc = AnotherFormatParsesAgain;
    IM_REGISTER_TEST(engine, "BulkImport", "Source_CreatedRowsSurviveAnotherFormat")->TestFunc =
        CreatedRowsSurviveAnotherFormat;
    IM_REGISTER_TEST(engine, "BulkImport", "Source_BrowsedFileIsPreviewed")->TestFunc = BrowsedFileIsPreviewed;
}

#endif // SMATCHET_BUILD_UI_TESTS
