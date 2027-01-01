// Bucket-E (ImGui Test Engine) for the new-issue draft row: its attachments, its long texts, its labels list and
// "Create another" (also in Quick Create). The attachment part is plan input-ux-w3-attachments-drop-paste
// § Verification (S7a). The banner after a create whose files did not all upload, the chip strip, the Cancel
// question once files are attached, a drop on the row, a paste in a row field, and a tracker without attachments. The
// cases need the offline-first fixture backend (the script sets it): they fail when the fixture is asked for and its
// backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is unset.
//
// Run: bash scripts/dev/test-ui-attachment-draft-row.sh (UI_TEST_FILTER=AttachmentDraftRow).

#include "AppController.h"
#include "AttachmentStagingPure.h"
#include "ClipboardAttachmentSource.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DraftStore.h"
#include "DataFreshnessCue.h"
#include "FakeTrackerClient.h"
#include "FileInUse.h"
#include "GridContextDepsAdapter.h"
#include "IssueDraft.h"
#include "LabelListCacheService.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetInput.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "ToastHistoryTestHelpers.h"
#include "Tracker/TrackerLabelsEditor.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Ui/SmatchetAttachmentChips.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUI.h" // the end of the UI futures at shutdown
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

const char* const kRowHost = "Attachment row host";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// Scrolls the row's chip strip to its last chip. A chip outside the strip's visible part is not an item the engine can
// find, so a check for a chip that comes after another one needs this first. False when no strip is drawn.
bool ScrollChipsToLast(ImGuiTestContext* ctx) {
    for (ImGuiWindow* window : GImGui->Windows) {
        if (window->WasActive && std::strstr(window->Name, "##newissueattstrip") != nullptr) {
            ImGui::SetScrollX(window, window->ScrollMax.x);
            ctx->Yield(2);
            return true;
        }
    }
    return false;
}

class RowFixture {
  public:
    explicit RowFixture(ImGuiTestContext* ctx) : app_(SmatchetActiveUiTestAppController()) {
        if (app_ != nullptr) {
            backend_ = app_->BackendShared();
            fake_ = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend_.get());
        }
        if (fake_ == nullptr) {
            // Asked for and not there is a failure: a skip counts as a pass.
            IM_CHECK_NO_RET(std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") == nullptr);
            ctx->LogInfo("SKIP: fixture backend absent (SMATCHET_TEST_JIRA_BACKEND_FIXTURE)");
            return;
        }
        readOnlyBefore_ = g_ui.cfg.ReadOnlyMode;
        attachmentsBefore_ = fake_->SupportsAttachments();
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
    }
    ~RowFixture() {
        if (fake_ != nullptr) {
            fake_->SetSupportsAttachments(attachmentsBefore_);
            g_ui.cfg.ReadOnlyMode = readOnlyBefore_;
        }
    }
    RowFixture(const RowFixture&) = delete;
    RowFixture& operator=(const RowFixture&) = delete;

    bool Ready() const { return fake_ != nullptr; }
    AppController& App() { return *app_; }
    smatchet_tests::FakeTrackerClient& Fake() { return *fake_; }

  private:
    AppController* app_;
    std::shared_ptr<ITrackerBackend> backend_;
    smatchet_tests::FakeTrackerClient* fake_ = nullptr;
    bool readOnlyBefore_ = false;
    bool attachmentsBefore_ = true;
};

constexpr const char* kOtherHost = "SmatchetTest::OtherBox";
bool s_drawOtherBox = false; // a second window with a text box, for a user who types elsewhere
std::string s_otherText;

bool s_drawRowHost = false;
bool s_rowHostDescription = false; // adds a description column, whose box is taller than the ID cell
bool s_rowHostMoreFields = false;  // adds an environment and a labels column

void DrawRowHost(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (!s_drawRowHost || app == nullptr) {
        return;
    }
    std::vector<TicketGridColumn> cols(s_rowHostDescription ? 3 : 2);
    cols[0].ColumnKind = TicketGridColumn::Kind::Id;
    cols[0].FieldId = "id";
    cols[1].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[1].FieldId = "summary";
    if (s_rowHostDescription) {
        cols[2].ColumnKind = TicketGridColumn::Kind::FieldValue;
        cols[2].FieldId = "description";
    }
    if (s_rowHostMoreFields) {
        for (const char* fieldId : {"environment", "labels"}) {
            cols.emplace_back();
            cols.back().ColumnKind = TicketGridColumn::Kind::FieldValue;
            cols.back().FieldId = fieldId;
        }
    }
    if (s_drawOtherBox) {
        ImGui::SetNextWindowPos(ImVec2(20.0f, 520.0f), ImGuiCond_Always);
        if (ImGui::Begin(kOtherHost, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            SmatchetInput::InputTextStdString("##other", s_otherText);
        }
        ImGui::End();
    }
    ImGui::SetNextWindowSize(ImVec2(900.0f, 400.0f), ImGuiCond_Appearing);
    if (ImGui::Begin(kRowHost, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::BeginTable("row_host", static_cast<int>(cols.size()), ImGuiTableFlags_Borders)) {
            RenderNewIssueDraftRow(*app, g_ui, cols, g_ui.cfg, nullptr);
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void ClearRow(AppController& app) {
    ImGui::ClearActiveID();
    g_ui.newIssueDraftActive = false;
    g_ui.newIssueDraft = IssueDraft{};
    g_ui.newIssueDraftEditBufs.clear();
    g_ui.newIssueMissingFieldIds.clear();
    g_ui.gridEditError.clear();
    g_ui.gridEditSuccess.clear();
    ForgetNewIssueRowDraft();
    smatchet::drafts::Erase("newissue.row", NewIssueRowDraftScope(app));
    smatchet::drafts::Erase("newissue.row.maybe_created", NewIssueRowDraftScope(app));
}

// A small file under the OS temp folder, named uniquely per run, removed when the case ends. Empty on failure.
class TempFile {
  public:
    TempFile(const std::string& stem, const std::string& body) {
        std::error_code ec;
        const ghc::filesystem::path dir = ghc::filesystem::temp_directory_path(ec);
        if (ec) {
            return;
        }
        std::random_device rd;
        const ghc::filesystem::path p = dir / ("smatchet_uitest_att_" + std::to_string(rd()) + "_" + stem);
        ghc::filesystem::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return;
        }
        out << body;
        out.close();
        path_ = p;
    }
    ~TempFile() {
        std::error_code ec;
        if (!path_.empty()) {
            ghc::filesystem::remove(path_, ec);
        }
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    std::string Path() const { return path_.empty() ? std::string() : path_.string(); }

  private:
    ghc::filesystem::path path_;
};

StagedAttachment FileAt(const std::string& path, const std::string& name) {
    StagedAttachment file;
    file.AbsPath = path;
    file.FileName = name;
    file.SizeBytes = 5;
    return file;
}

// Opens the row in the test's own window with the caret in Summary and `summary` typed.
bool OpenRow(ImGuiTestContext* ctx, const char* summary) {
    s_drawRowHost = true;
    ctx->Yield(2);
    ctx->WindowFocus((std::string("//") + kRowHost).c_str());
    g_ui.newIssueDraft.ProjectKey = "OFF";
    g_ui.newIssueDraft.IssueTypeName = "Task";
    g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
    g_ui.newIssueDraftActive = true;
    g_ui.newIssueFocusSummaryPending = true;
    IM_CHECK_RETV(
        YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60), false);
    ctx->KeyChars(summary);
    return true;
}

void CloseRow(ImGuiTestContext* ctx, AppController& app) {
    ClearRow(app);
    s_drawRowHost = false;
    ctx->Yield(2);
}

bool CreateWithCtrlEnter(ImGuiTestContext* ctx) {
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(2);
    return YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600);
}

// A created issue whose file did not upload: the error banner names the key and the file, and the success banner is
// cleared (S1 shipped the banner without a UI test).
void RegisterBannerNamesKeyAndFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Banner_CreatedButFileNotUploaded");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        g_ui.cfg.ReadOnlyMode = true;       // the scope cleared it: only the test's own table draws the row
        const TempFile file("notes.txt", "hello");
        IM_CHECK_NO_RET(!file.Path().empty());
        if (file.Path().empty()) {
            return;
        }
        ClearRow(row.App());
        row.Fake().SetSupportsAttachments(false); // every file is then reported as not uploaded
        if (!OpenRow(ctx, "Row with a file")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt(file.Path(), "notes.txt"));
        ctx->Yield(2);
        // A tracker without attachments: the row hides its attachment buttons.
        ctx->SetRef(kRowHost);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Add attachment..."));
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Clear all##clratt"));
        const std::size_t before = row.Fake().CreateIssueCalls().size();
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCalls().size(), before + 1);
        ctx->LogInfo("banner: '%s' / '%s'", g_ui.gridEditError.c_str(), g_ui.gridEditSuccess.c_str());
        IM_CHECK_NO_RET(g_ui.gridEditError.rfind("Created ", 0) == 0);
        const std::size_t keyEnd = g_ui.gridEditError.find(", but ");
        IM_CHECK_NO_RET(keyEnd != std::string::npos && keyEnd > std::strlen("Created ")); // names the key
        IM_CHECK_NO_RET(g_ui.gridEditError.find("1 attachment(s) not uploaded") != std::string::npos);
        IM_CHECK_NO_RET(g_ui.gridEditError.find("notes.txt") != std::string::npos);
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.empty());
        CloseRow(ctx, row.App());
    };
}

// A created issue whose status the tracker refused: the banner names the key, the field and the reason (#2939).
void RegisterBannerNamesRefusedStatus(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Banner_CreatedButStatusRefused");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // the scope cleared it: only the test's own table draws the row
        ClearRow(row.App());
        if (!OpenRow(ctx, "Row with a status")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.FieldValues["status"] = "Done";
        row.Fake().ClearIssueReplies();
        row.Fake().EnqueueUpdateIssueFieldsError(TrackerErrorInvalidRequest("no such transition"));
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->LogInfo("banner: '%s' / '%s'", g_ui.gridEditError.c_str(), g_ui.gridEditSuccess.c_str());
        IM_CHECK_NO_RET(g_ui.gridEditError.rfind("Created ", 0) == 0);
        IM_CHECK_NO_RET(g_ui.gridEditError.find(", but 1 field(s) not set: ") != std::string::npos);
        IM_CHECK_NO_RET(g_ui.gridEditError.find("no such transition") != std::string::npos);
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.empty());
        CloseRow(ctx, row.App());
    };
}

// A create with no files says "Created KEY." and raises no error banner.
void RegisterBannerCleanCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Banner_CreatedWithoutFiles");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // the scope cleared it: only the test's own table draws the row
        ClearRow(row.App());
        if (!OpenRow(ctx, "Row without files")) {
            CloseRow(ctx, row.App());
            return;
        }
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->LogInfo("banner: '%s' / '%s'", g_ui.gridEditError.c_str(), g_ui.gridEditSuccess.c_str());
        IM_CHECK_NO_RET(g_ui.gridEditError.empty());
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.rfind("Created ", 0) == 0);
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.find("not uploaded") == std::string::npos);
        CloseRow(ctx, row.App());
    };
}

// The chip strip lists the attached files; a chip's remove button takes that one file off the draft.
void RegisterChipRemove(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Chips_RemoveTakesOneFileOff");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "Row with two files")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt("C:/x/first.txt", "first.txt"));
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt("C:/x/second.txt", "second.txt"));
        ctx->Yield(2);
        ctx->SetRef(kRowHost);
        ctx->ItemClick("**/x##rma");
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
        if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments[0].FileName.c_str(), "second.txt");
        }
        CloseRow(ctx, row.App());
    };
}

// Cancel on a draft whose only content is a file asks before discarding it.
void RegisterCancelAsksWithFiles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Cancel_AsksWhenFilesAreAttached");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt("C:/x/only.txt", "only.txt"));
        ctx->Yield(2);
        ctx->SetRef(kRowHost);
        ctx->ItemClick("**/Cancel");
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
        IM_CHECK_NO_RET(ctx->ItemExists("**/Keep editing"));
        ctx->ItemClick("**/Keep editing");
        ctx->Yield(2);
        CloseRow(ctx, row.App());
    };
}

// ---- Drop and paste (S7a) -----------------------------------------------------------------------------------------

const char* const kGridHost = "Smatchet - Active Project";

// A drop is routed only to zones drawn inside SmatchetUI::Draw (between FileDropBeginFrame and the end-of-frame
// hand-off), and a test's GuiFunc runs before it. So the drop cases open the row in the focused grid pane, which draws
// it there once the profile is writable. Returns the middle of the row's Create button, inside the row's drop zone.
bool OpenRowInGrid(ImGuiTestContext* ctx, ImVec2& createAt) {
    s_drawRowHost = false;
    g_ui.newIssueDraft.ProjectKey = "OFF";
    g_ui.newIssueDraft.IssueTypeName = "Task";
    g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
    g_ui.newIssueDraftActive = true;
    g_ui.newIssueScrollDraftRowIntoViewPending = true;
    ctx->SetRef(kGridHost);
    const bool shown = YieldUntil(ctx, [ctx] {
        g_ui.requestActiveProjectFocus = true;
        return ctx->ItemExists("**/newissue_draft_id/Create");
    });
    g_ui.requestActiveProjectFocus = false;
    IM_CHECK_RETV(shown, false);
    ctx->Yield(2);
    const ImGuiTestItemInfo info = ctx->ItemInfo("**/newissue_draft_id/Create", ImGuiTestOpFlags_NoError);
    IM_CHECK_RETV(info.ID != 0, false);
    createAt = info.RectFull.GetCenter();
    return true;
}

// A drop on the row stages the file: a chip with its name, size and staged copy, once the copy is made.
void RegisterDropAddsChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Drop_OnRowAddsAChip");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile dropped("dropped.txt", "hello");
        const std::string path = dropped.Path();
        IM_CHECK_NO_RET(!path.empty());
        if (path.empty()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // the grid pane draws the row only in a writable profile
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        ImVec2 at;
        if (!OpenRowInGrid(ctx, at)) {
            CloseRow(ctx, row.App());
            return;
        }
        smatchet::ui::PostFileDrop({path}, at.x, at.y);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
        if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
            const StagedAttachment& file = g_ui.newIssueDraft.StagedAttachments[0];
            IM_CHECK_NO_RET(!file.StagedId.empty());
            IM_CHECK_NO_RET(file.FileName.find("dropped.txt") != std::string::npos);
            IM_CHECK_EQ_NO_RET(file.SizeBytes, static_cast<std::uint64_t>(5));
            IM_CHECK_NO_RET(file.AbsPath != path); // the app's copy, not the user's file
        }
        // Clear all takes the file off and deletes the app's copy (the chip's own remove button is covered by
        // Chips_RemoveTakesOneFileOff).
        const std::string copy = g_ui.newIssueDraft.StagedAttachments.empty()
                                     ? std::string()
                                     : g_ui.newIssueDraft.StagedAttachments[0].AbsPath;
        std::error_code ec;
        IM_CHECK_NO_RET(!copy.empty() && ghc::filesystem::exists(ghc::filesystem::u8path(copy), ec));
        ctx->SetRef(kGridHost);
        ctx->ItemClick("**/newissue_draft_id/Clear all##clratt");
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        IM_CHECK_NO_RET(YieldUntil(ctx, [&copy] {
            std::error_code e;
            return copy.empty() || !ghc::filesystem::exists(ghc::filesystem::u8path(copy), e);
        }));
        CloseRow(ctx, row.App());
    };
}

// On a tracker without attachments the row hides its attachment buttons; a drop is still taken (so it does not open
// the Plan Docs viewer) and answered with a toast.
void RegisterDropUnsupported(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Drop_TrackerWithoutAttachmentsSaysSo");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // the grid pane draws the row only in a writable profile
        row.Fake().SetSupportsAttachments(false);
        ClearRow(row.App());
        ImVec2 at;
        if (!OpenRowInGrid(ctx, at)) {
            CloseRow(ctx, row.App());
            return;
        }
        IM_CHECK_NO_RET(!ctx->ItemExists("**/newissue_draft_id/Add attachment..."));
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;
        smatchet::ui::PostFileDrop({"C:/x/notes.md"}, at.x, at.y);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [] { return toast_ui_test::FindToast("does not accept attachments") != nullptr; }, 30));
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        toasts.DismissAllLive();
        CloseRow(ctx, row.App());
    };
}

// A clipboard the test controls: the probe answers what it is told, and a read returns the set result.
class FakeClipboard : public smatchet::IClipboardAttachmentSource {
  public:
    FakeClipboard(smatchet::ClipboardAttachmentProbe probe, smatchet::ClipboardReadResult result)
        : probe_(probe), result_(std::move(result)) {}
    smatchet::ClipboardAttachmentProbe Probe() const override { return probe_; }
    smatchet::ClipboardReadResult Read(const smatchet::ClipboardReadLimits&) override { return result_; }

  private:
    smatchet::ClipboardAttachmentProbe probe_;
    smatchet::ClipboardReadResult result_;
};

// A 1x1 PNG.
const unsigned char kOnePixelPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
    0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0, 0x1F, 0x00, 0x05, 0x00, 0x01, 0xFF,
    0x89, 0x99, 0x3D, 0x1D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};

// Ctrl+V in a draft text field: with an image on the clipboard a chip appears; with text, the text is pasted and no
// chip appears.
void RegisterPasteImageAndText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Paste_ImageAddsAChipTextDoesNot");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());

        smatchet::ClipboardAttachmentProbe textProbe;
        textProbe.HasText = true;
        textProbe.HasImage = true; // text wins
        row.App().SetClipboardAttachmentSourceForTests(
            std::make_unique<FakeClipboard>(textProbe, smatchet::ClipboardReadResult{}));
        if (!OpenRow(ctx, "Row with a pasted image")) {
            CloseRow(ctx, row.App());
            row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(10);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());

        smatchet::ClipboardAttachmentProbe imageProbe;
        imageProbe.HasImage = true;
        smatchet::ClipboardReadResult image;
        image.K = smatchet::ClipboardReadResult::Kind::Image;
        image.PngBytes.assign(kOnePixelPng, kOnePixelPng + sizeof(kOnePixelPng));
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(imageProbe, image));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
        if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
            const StagedAttachment& file = g_ui.newIssueDraft.StagedAttachments[0];
            IM_CHECK_NO_RET(!file.StagedId.empty());
            IM_CHECK_NO_RET(file.FileName.find(".png") != std::string::npos);
            IM_CHECK_EQ_NO_RET(file.SizeBytes, static_cast<std::uint64_t>(sizeof(kOnePixelPng)));
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App()); // ClearRow drops the draft without the row's discard: the sweep owns the copy
    };
}

// Esc on a draft whose only content is a file asks first, as Cancel does.
void RegisterEscAsksWithFiles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Esc_AsksWhenFilesAreAttached");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt("C:/x/only.txt", "only.txt"));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
        ctx->SetRef(kRowHost);
        IM_CHECK_NO_RET(ctx->ItemExists("**/Keep editing"));
        if (ctx->ItemExists("**/Keep editing")) {
            ctx->ItemClick("**/Keep editing");
        }
        ctx->Yield(2);
        CloseRow(ctx, row.App());
    };
}

// A clipboard read the test holds open, so a pasted file stays "preparing" until the test releases it.
class HeldClipboard : public smatchet::IClipboardAttachmentSource {
  public:
    explicit HeldClipboard(smatchet::ClipboardReadResult result) : result_(std::move(result)) {
        if (result_.K == smatchet::ClipboardReadResult::Kind::Files) {
            probe_.HasFiles = true;
        } else {
            probe_.HasImage = true;
        }
    }
    smatchet::ClipboardAttachmentProbe Probe() const override { return probe_; }
    smatchet::ClipboardReadResult Read(const smatchet::ClipboardReadLimits&) override {
        // Bounded, so a case that fails before releasing cannot park the worker for good.
        for (int i = 0; i < 2000 && !released_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return result_;
    }
    void Release() { released_.store(true); }

  private:
    smatchet::ClipboardAttachmentProbe probe_;
    smatchet::ClipboardReadResult result_;
    std::atomic<bool> released_{false};
};

// Installs a held clipboard returning `result` and gives back the handle that releases its read. The app takes
// ownership of a unique_ptr; it forwards to the held source, which the test keeps.
std::shared_ptr<HeldClipboard> InstallHeld(AppController& app, smatchet::ClipboardReadResult result) {
    std::shared_ptr<HeldClipboard> held = std::make_shared<HeldClipboard>(std::move(result));
    struct Forward : smatchet::IClipboardAttachmentSource {
        explicit Forward(std::shared_ptr<HeldClipboard> to) : to_(std::move(to)) {}
        smatchet::ClipboardAttachmentProbe Probe() const override { return to_->Probe(); }
        smatchet::ClipboardReadResult Read(const smatchet::ClipboardReadLimits& l) override { return to_->Read(l); }
        std::shared_ptr<HeldClipboard> to_;
    };
    app.SetClipboardAttachmentSourceForTests(std::make_unique<Forward>(held));
    return held;
}

std::shared_ptr<HeldClipboard> InstallHeldImage(AppController& app) {
    smatchet::ClipboardReadResult image;
    image.K = smatchet::ClipboardReadResult::Kind::Image;
    image.PngBytes.assign(kOnePixelPng, kOnePixelPng + sizeof(kOnePixelPng));
    return InstallHeld(app, image);
}

// While a pasted file is still being prepared, Create waits: Ctrl+Enter and Enter in Summary send nothing and say why.
// Once the file is ready it is a chip.
void RegisterSendWaitsForPreparingFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Send_WaitsWhileAFileIsPrepared");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a send that slipped through would reach the tracker
        g_ui.cfg.ReadOnlyMode = true;       // the scope cleared it: only the test's own table draws the row
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        std::shared_ptr<HeldClipboard> held = InstallHeldImage(row.App());
        const std::size_t before = row.Fake().CreateIssueCalls().size();
        if (OpenRow(ctx, "Row waiting for a file")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCalls().size(), before);
            IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "Wait until the files are ready");

            g_ui.gridEditError.clear();
            g_ui.newIssueFocusSummaryPending = true; // Ctrl+Enter took the caret out of the field
            ctx->SetRef(kRowHost);
            const ImGuiID summaryId = ctx->ItemInfo("**/##input", ImGuiTestOpFlags_NoError).ID;
            IM_CHECK_NO_RET(summaryId != 0);
            IM_CHECK_NO_RET(YieldUntil(ctx, [summaryId] { return GImGui->ActiveId == summaryId; }, 60));
            ctx->KeyChars("!");
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCalls().size(), before);
            IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "Wait until the files are ready");

            held->Release();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), ""); // nothing left to wait for
        }
        held->Release();
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// A file still being prepared never lands once it is let go: neither after the row is closed and reopened in one call
// ("Open as draft" goes through ForgetNewIssueRowDraft) nor after its chip's remove button. A later paste still lands,
// so the earlier ones have been through the same worker by then.
void RegisterLetGoFileNeverLands(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Preparing_LetGoFileNeverLands");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "Row letting files go")) {
            CloseRow(ctx, row.App());
            return;
        }
        // Closed and reopened while the file is held.
        std::shared_ptr<HeldClipboard> first = InstallHeldImage(row.App());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        ForgetNewIssueRowDraft();
        first->Release();
        ctx->Yield(30);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());

        // Removed with its chip's button while held.
        std::shared_ptr<HeldClipboard> second = InstallHeldImage(row.App());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        ctx->SetRef(kRowHost);
        IM_CHECK_NO_RET(ctx->ItemExists("**/x##rmp"));
        if (ctx->ItemExists("**/x##rmp")) {
            ctx->ItemClick("**/x##rmp");
        }
        ctx->Yield(2);
        second->Release();
        ctx->Yield(30);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());

        // A paste kept as it is still lands.
        std::shared_ptr<HeldClipboard> third = InstallHeldImage(row.App());
        third->Release();
        g_ui.newIssueFocusSummaryPending = true; // the click on the chip took the caret
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
        ctx->Yield(30); // a let-go file arriving late would show up as a second one
        IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
        first->Release();
        second->Release();
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// A file the store refuses becomes a failed chip with its reason; Dismiss takes the chip away.
void RegisterRefusedFileShowsFailedChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Paste_RefusedFileShowsFailedChip");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        smatchet::ClipboardAttachmentProbe filesProbe;
        filesProbe.HasFiles = true;
        smatchet::ClipboardReadResult missing;
        missing.K = smatchet::ClipboardReadResult::Kind::Files;
        missing.FilePaths.push_back("C:/smatchet-uitest-missing-folder/none.txt");
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, missing));
        if (OpenRow(ctx, "Row with a missing file")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->SetRef(kRowHost);
            IM_CHECK_NO_RET(YieldUntil(ctx, [ctx] { return ctx->ItemExists("**/x##rmf"); }, 300));
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
            if (ctx->ItemExists("**/x##rmf")) {
                ctx->ItemClick("**/x##rmf");
            }
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists("**/x##rmf"));
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// How many staged copies sit in the staging folder, read from where the draft's first file was copied (each copy has
// its own folder there). 0 when the draft has no file.
std::size_t StagedCopyCount() {
    if (g_ui.newIssueDraft.StagedAttachments.empty()) {
        return 0;
    }
    const ghc::filesystem::path root =
        ghc::filesystem::u8path(g_ui.newIssueDraft.StagedAttachments[0].AbsPath).parent_path().parent_path();
    std::error_code ec;
    std::size_t count = 0;
    for (ghc::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) {
            ++count;
        }
    }
    return count;
}

// Shift+Insert pastes like Ctrl+V; the same file pasted twice shows once; while the create runs a paste of files is
// answered with a toast and adds nothing.
void RegisterPasteShiftInsertRepeatAndSending(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Paste_ShiftInsertRepeatAndWhileSending");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile copied("copied.txt", "hello");
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        smatchet::ClipboardAttachmentProbe filesProbe;
        filesProbe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, files));
        if (OpenRow(ctx, "Row pasting one file twice")) {
            ctx->SetRef(kRowHost);
            ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Insert);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));

            // The same file again, held so its chip is seen preparing; once it lands it is dropped and its copy is
            // deleted, so the staging folder is back to what it held before.
            const std::size_t copiesBefore = StagedCopyCount();
            std::shared_ptr<HeldClipboard> again = InstallHeld(row.App(), files);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(2);
            IM_CHECK_NO_RET(ScrollChipsToLast(ctx));
            IM_CHECK_NO_RET(ctx->ItemExists("**/x##rmp"));
            again->Release();
            IM_CHECK_NO_RET(YieldUntil(ctx, [ctx] { return !ctx->ItemExists("**/x##rmp"); }, 300));
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
            IM_CHECK_NO_RET(YieldUntil(ctx, [copiesBefore] { return StagedCopyCount() == copiesBefore; }, 300));
            row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, files));

            SmatchetToastManager& toasts = SmatchetToastManager::Instance();
            toasts.ClearHistory();
            g_ui.newIssueCreateInFlight = true; // no future: the row stays "sending" until the test clears it
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            IM_CHECK_NO_RET(YieldUntil(
                ctx, [] { return toast_ui_test::FindToast("wait until the send finishes") != nullptr; }, 30));
            IM_CHECK_NO_RET(ScrollChipsToLast(ctx));
            IM_CHECK_NO_RET(!ctx->ItemExists("**/x##rmp"));
            g_ui.newIssueCreateInFlight = false;
            toasts.DismissAllLive();
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// While the create runs a drop on the row is answered with a toast and adds nothing.
void RegisterDropWhileSending(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Drop_WhileSendingSaysWait");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile dropped("late.txt", "hello");
        BucketE::UiTestWriteScope writable; // the grid pane draws the row only in a writable profile
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        ImVec2 at;
        if (!OpenRowInGrid(ctx, at)) {
            CloseRow(ctx, row.App());
            return;
        }
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        g_ui.showPlanDocViewer = false;
        g_ui.newIssueCreateInFlight = true; // no future: the row stays "sending" until the test clears it
        smatchet::ui::PostFileDrop({dropped.Path()}, at.x, at.y);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [] { return toast_ui_test::FindToast("wait until the send finishes") != nullptr; }, 30));
        ctx->Yield(30);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        g_ui.newIssueCreateInFlight = false;
        toasts.DismissAllLive();
        CloseRow(ctx, row.App());
    };
}

bool ItemDisabled(ImGuiTestContext* ctx, const char* ref) {
    const ImGuiTestItemInfo info = ctx->ItemInfo(ref, ImGuiTestOpFlags_NoError);
    return info.ID != 0 && (info.ItemFlags & ImGuiItemFlags_Disabled) != 0;
}

// After a failed create the row offers "Queue offline"; while a pasted file is still being prepared that button is
// disabled (queueing then would leave the file behind), and it comes back once the file is ready.
void RegisterQueueOfflineWaitsForPreparingFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "QueueOffline_WaitsWhileAFileIsPrepared");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        std::shared_ptr<HeldClipboard> held = InstallHeldImage(row.App());
        if (OpenRow(ctx, "Row queued after a failed create")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            g_ui.newIssueQueueFallbackVisible = true;
            g_ui.newIssueQueueFallbackError = "offline";
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            IM_CHECK_NO_RET(ctx->ItemExists("**/Queue offline"));
            IM_CHECK_NO_RET(ItemDisabled(ctx, "**/Queue offline"));
            IM_CHECK_NO_RET(ItemDisabled(ctx, "**/Create"));
            held->Release();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ItemDisabled(ctx, "**/Queue offline"));
            IM_CHECK_NO_RET(!ItemDisabled(ctx, "**/Create"));
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        }
        held->Release();
        g_ui.newIssueQueueFallbackVisible = false;
        g_ui.newIssueQueueFallbackError.clear();
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// On a tracker without attachments a paste of an image is answered with a toast and adds nothing.
void RegisterPasteUnsupported(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Paste_TrackerWithoutAttachmentsSaysSo");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(false);
        ClearRow(row.App());
        smatchet::ClipboardAttachmentProbe imageProbe;
        imageProbe.HasImage = true;
        smatchet::ClipboardReadResult image;
        image.K = smatchet::ClipboardReadResult::Kind::Image;
        image.PngBytes.assign(kOnePixelPng, kOnePixelPng + sizeof(kOnePixelPng));
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(imageProbe, image));
        if (OpenRow(ctx, "Row on a tracker without attachments")) {
            SmatchetToastManager& toasts = SmatchetToastManager::Instance();
            toasts.ClearHistory();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            IM_CHECK_NO_RET(
                YieldUntil(ctx, [] { return toast_ui_test::FindToast("does not accept attachments") != nullptr; }, 30));
            ctx->SetRef(kRowHost);
            IM_CHECK_NO_RET(!ctx->ItemExists("**/x##rmp"));
            ctx->Yield(10);
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
            toasts.DismissAllLive();
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// A draft whose only content is a file still being prepared asks before Esc or Cancel throws it away.
void RegisterDiscardAsksWhilePreparing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Discard_AsksWhileAFileIsPrepared");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        std::shared_ptr<HeldClipboard> held = InstallHeldImage(row.App());
        if (OpenRow(ctx, "")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            IM_CHECK_NO_RET(ctx->ItemExists("**/x##rmp"));
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());

            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(ctx->ItemExists("**/Keep editing"));
            if (ctx->ItemExists("**/Keep editing")) {
                ctx->ItemClick("**/Keep editing");
            }
            ctx->Yield(2);

            ctx->ItemClick("**/Cancel");
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(ctx->ItemExists("**/Keep editing"));
            if (ctx->ItemExists("**/Keep editing")) {
                ctx->ItemClick("**/Keep editing");
            }
            ctx->Yield(2);
        }
        held->Release();
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// Waits until the app's copy at `path` is gone from disk.
bool CopyDeleted(ImGuiTestContext* ctx, const std::string& path) {
    return !path.empty() && YieldUntil(
                                ctx,
                                [&path] {
                                    std::error_code ec;
                                    return !ghc::filesystem::exists(ghc::filesystem::u8path(path), ec);
                                },
                                300);
}

bool IsLeased(AppController& app, const std::string& stagedId) {
    std::set<std::string> leased;
    GridContextDepsAdapter(app).StagedLeases().AddLeased(leased);
    return leased.count(stagedId) != 0;
}

// The row's create comes back failed: the tracker could not be reached, and the draft could not be queued by itself.
void FailRowCreate(AppController& app, const std::string& stagedId, const std::string& account = std::string()) {
    IssueCreateResult failed;
    failed.QueuedAccount = account;
    failed.Error = "connection refused";
    failed.ErrorTransient = true;
    failed.StagedLease = GridContextDepsAdapter(app).StagedLeases().Acquire({stagedId});
    std::promise<IssueCreateResult> create;
    create.set_value(std::move(failed));
    g_ui.newIssueCreateFuture = create.get_future();
    g_ui.newIssueCreateInFlight = true;
}

// A chip's remove button and "Discard draft" both delete the app's copy; the file the user pasted stays.
void RegisterRemoveAndDiscardDeleteTheCopy(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "RemoveAndDiscard_DeleteTheStagedCopy");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile source("mine.txt", "hello");
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        smatchet::ClipboardAttachmentProbe filesProbe;
        filesProbe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(source.Path());
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, files));
        const auto oneFile = [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; };
        // The remove button, "Clear all" and "Discard draft", each on a draft whose create has just failed: the failed
        // create's hold keeps the copy from everyone else, and never from the user's own removal.
        for (const char* how : {"**/x##rma", "**/Clear all##clratt", "**/Discard draft"}) {
            const bool discard = std::strcmp(how, "**/Discard draft") == 0;
            if (!OpenRow(ctx, "")) {
                break;
            }
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            const bool landed = YieldUntil(ctx, oneFile, 300);
            IM_CHECK_NO_RET(landed);
            if (!landed) {
                break;
            }
            const std::string copy = g_ui.newIssueDraft.StagedAttachments[0].AbsPath;
            const std::string id = g_ui.newIssueDraft.StagedAttachments[0].StagedId;
            std::error_code ec;
            IM_CHECK_NO_RET(ghc::filesystem::exists(ghc::filesystem::u8path(copy), ec));
            FailRowCreate(row.App(), id);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueQueueFallbackVisible);
            IM_CHECK_NO_RET(IsLeased(row.App(), id));
            ctx->SetRef(kRowHost);
            if (discard) {
                ctx->ItemClick("**/Cancel");
                ctx->Yield(2);
                ctx->ItemClick(how);
                ctx->Yield(2);
                IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
            } else {
                ctx->ItemClick(how);
                ctx->Yield(2);
                IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            }
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
            IM_CHECK_NO_RET(CopyDeleted(ctx, copy));
            IM_CHECK_NO_RET(!IsLeased(row.App(), id));
            IM_CHECK_NO_RET(ghc::filesystem::exists(ghc::filesystem::u8path(source.Path()), ec));
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// "Queue offline" after a failed create keeps the draft for the account and the site it was sent with (#2922).
void RegisterQueueOfflineKeepsTheAccount(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "QueueOffline_KeepsAccountAndSiteOfTheFailedCreate");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        ClearRow(row.App());
        if (OpenRow(ctx, "Row kept for its account")) {
            const std::string site = "Linear@api.linear.app/uitest#0123456789ab"; // held: nothing is sent
            g_ui.newIssueSendKey = site;
            FailRowCreate(row.App(), std::string(), "uitest-account");
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/Queue offline");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            const auto cache = GridContextDepsAdapter(row.App()).CacheShared();
            std::vector<std::int64_t> kept;
            for (const PendingCreate& create : cache->LoadPendingCreates()) {
                if (create.BackendKey == site) {
                    kept.push_back(create.Id);
                    IM_CHECK_NO_RET(create.Payload.find("uitest-account") != std::string::npos);
                }
            }
            IM_CHECK_EQ_NO_RET(kept.size(), static_cast<std::size_t>(1));
            for (const std::int64_t id : kept) {
                cache->DeletePendingCreate(id);
            }
        }
        CloseRow(ctx, row.App());
    };
}

// "Queue offline" while the local database is busy: the frames go on, and the row keeps its text until the save has
// succeeded.
void RegisterQueueOfflineDoesNotWaitForTheDatabase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "QueueOffline_DrawsOnWhileTheDatabaseIsBusy");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        ClearRow(row.App());
        if (OpenRow(ctx, "Row queued while the database is busy")) {
            const std::string site = "Linear@api.linear.app/uitest#0123456789ac"; // held: nothing is sent
            g_ui.newIssueSendKey = site;
            FailRowCreate(row.App(), std::string(), "uitest-account");
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            BucketE::FileInUse held(row.App().GetResolvedLocalCacheDbPath(), "BEGIN IMMEDIATE");
            IM_CHECK_NO_RET(held.Held);
            const auto clicked = std::chrono::steady_clock::now();
            ctx->ItemClick("**/Queue offline");
            ctx->Yield(2);
            // The database lets a writer wait for 5 s.
            IM_CHECK_NO_RET(std::chrono::steady_clock::now() - clicked < std::chrono::seconds(4));
            IM_CHECK_NO_RET(g_ui.newIssueCreateInFlight);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(ItemDisabled(ctx, "**/Create"));
            // An app that ends now brings the text back with the warning that the issue may be there already.
            const std::string scope = NewIssueRowDraftScope(row.App());
            smatchet::drafts::DraftEntry kept;
            IM_CHECK_NO_RET(smatchet::drafts::Get("newissue.row.maybe_created", scope, kept));
            held.Release();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "Queued offline after create failure.");
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "");
            IM_CHECK_NO_RET(!smatchet::drafts::Get("newissue.row.maybe_created", scope, kept));
            IM_CHECK_NO_RET(!smatchet::drafts::Get("newissue.row", scope, kept));
            const auto cache = GridContextDepsAdapter(row.App()).CacheShared();
            int saved = 0;
            for (const PendingCreate& create : cache->LoadPendingCreates()) {
                if (create.BackendKey == site) {
                    ++saved;
                    cache->DeletePendingCreate(create.Id);
                }
            }
            IM_CHECK_EQ_NO_RET(saved, 1);
        }
        CloseRow(ctx, row.App());
    };
}

// The queue refuses the draft: the row says why, keeps its text and its files, and offers the button again.
void RegisterQueueOfflineSaysWhyItFailed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "QueueOffline_SaysWhyItFailedAndKeepsTheRow");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        TrackerConfig cfg = ConfigManager::Load();
        ClearRow(row.App());
        if (OpenRow(ctx, "Row the queue refuses")) {
            const std::string stagedId(32, 'd');
            FailRowCreate(row.App(), stagedId, "uitest-account");
            ctx->Yield(2);
            cfg.ReadOnlyMode = true;
            ConfigManager::Save(cfg);
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/Queue offline");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(ToLowerAsciiCopy(g_ui.gridEditError).find("read-only") != std::string::npos);
            IM_CHECK_NO_RET(ctx->ItemExists("**/Queue offline"));
            IM_CHECK_NO_RET(IsLeased(row.App(), stagedId));
            IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueQueueFallbackAccount.c_str(), "uitest-account");
        }
        CloseRow(ctx, row.App());
    };
}

// The save fails after the focus has moved to another pane: the error names the tracker site of the row.
void RegisterQueueOfflineFailureNamesTheSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "QueueOffline_FailureOverAnotherPaneNamesTheSite");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        ClearRow(row.App());
        if (OpenRow(ctx, "Row whose save fails over another pane")) {
            const std::string site = "Linear@api.linear.app/uitest-other#0123456789ac"; // held: nothing is sent
            g_ui.newIssueSendKey = site;
            FailRowCreate(row.App(), std::string(), "uitest-account");
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            BucketE::FileInUse held(row.App().GetResolvedLocalCacheDbPath(), "BEGIN IMMEDIATE");
            IM_CHECK_NO_RET(held.Held);
            ctx->ItemClick("**/Queue offline");
            IM_CHECK_NO_RET(g_ui.newIssueCreateInFlight);
            // The real save is set aside, and a failed one ends while another pane has the focus.
            std::future<IssueCreateResult> saved = std::move(g_ui.newIssueCreateFuture);
            IssueCreateResult failed;
            failed.Error = "disk full";
            failed.ErrorTransient = true;
            std::promise<IssueCreateResult> ended;
            ended.set_value(failed);
            g_ui.newIssueCreateFuture = ended.get_future();
            const std::string home = g_ui.focusedPaneId;
            g_ui.focusedPaneId = "uitest-another-pane";
            PollNewIssueCreateResult(g_ui);
            g_ui.focusedPaneId = home;
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(),
                                   (smatchet::cache_keys::DescribeCacheBackendKey(row.App().FocusedCacheBackendKey()) +
                                    ": The issue could not be saved to the offline queue: disk full")
                                       .c_str());
            held.Release();
            const std::int64_t id = saved.get().QueuedOfflineId;
            IM_CHECK_NO_RET(id > 0);
            GridContextDepsAdapter(row.App()).CacheShared()->DeletePendingCreate(id);
        }
        CloseRow(ctx, row.App());
    };
}

// Create pressed again after a failure: once it succeeds, the uploaded file's staged copy goes.
void RegisterSendAgainDeletesTheCopy(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "SendAgain_DeletesTheStagedCopy");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // the scope cleared it: only the test's own table draws the row
        const TempFile source("again.txt", "hello");
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        smatchet::ClipboardAttachmentProbe filesProbe;
        filesProbe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(source.Path());
        row.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, files));
        if (OpenRow(ctx, "Row sent again")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            const bool landed = YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300);
            IM_CHECK_NO_RET(landed);
            if (landed) {
                const std::string copy = g_ui.newIssueDraft.StagedAttachments[0].AbsPath;
                const std::string id = g_ui.newIssueDraft.StagedAttachments[0].StagedId;
                FailRowCreate(row.App(), id);
                ctx->Yield(2);
                IM_CHECK_NO_RET(IsLeased(row.App(), id));
                // The next Create could not even be started: its result has no lease, and the row keeps its own.
                std::promise<IssueCreateResult> notLaunched;
                notLaunched.set_value(IssueCreateResult());
                g_ui.newIssueCreateFuture = notLaunched.get_future();
                g_ui.newIssueCreateInFlight = true;
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 60));
                IM_CHECK_NO_RET(IsLeased(row.App(), id));
                const std::size_t before = row.Fake().CreateIssueCalls().size();
                ctx->SetRef(kRowHost);
                g_ui.newIssueSendKey.clear();
                ctx->ItemClick("**/Create");
                // "Queue offline" after a failed Create keeps the account this one was sent with.
                IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueSendKey.c_str(), row.App().FocusedCacheBackendKey().c_str());
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
                IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCalls().size(), before + 1);
                IM_CHECK_NO_RET(g_ui.gridEditSuccess.rfind("Created ", 0) == 0);
                IM_CHECK_NO_RET(CopyDeleted(ctx, copy));
            }
        }
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// "Clear all" while the only file is still being prepared: the chip goes, and the file never lands.
void RegisterClearAllWhilePreparing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "ClearAll_LetsAPreparingFileGo");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        std::shared_ptr<HeldClipboard> held = InstallHeldImage(row.App());
        if (OpenRow(ctx, "Row cleared while preparing")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            IM_CHECK_NO_RET(ctx->ItemExists("**/x##rmp"));
            IM_CHECK_NO_RET(ctx->ItemExists("**/Clear all##clratt"));
            if (ctx->ItemExists("**/Clear all##clratt")) {
                ctx->ItemClick("**/Clear all##clratt");
            }
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists("**/x##rmp"));
            held->Release();
            ctx->Yield(30);
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        }
        held->Release();
        row.App().SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource());
        CloseRow(ctx, row.App());
    };
}

// The origin staged.json records for a staged copy ("picker", "drop", ...); "" when it cannot be read.
std::string StagedOrigin(const StagedAttachment& file) {
    const ghc::filesystem::path meta =
        ghc::filesystem::u8path(file.AbsPath).parent_path() / smatchet::staging::kMetaFileName;
    ghc::filesystem::ifstream in(meta, std::ios::binary);
    std::string text(4096, '\0');
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    smatchet::staging::StagedMeta parsed;
    return smatchet::staging::ParseStagedMeta(text, parsed) ? parsed.Origin : std::string();
}

// What the replaced file picker answers. The app has no way to hand its own handler back, so the replacement stays for
// the rest of the run and answers "nothing picked" once the case is over.
std::vector<std::string>& PickedPaths() {
    static std::vector<std::string> paths;
    return paths;
}

void InstallPicker(AppController& app) {
    app.SetOpenFilePathsHandler([](bool, const std::string&, std::function<void(std::vector<std::string>)> onComplete) {
        if (onComplete) {
            onComplete(PickedPaths());
        }
    });
}

// The ID cell's right-click menu offers the same "Add attachment..."; on a tracker without attachments there is no
// menu.
void RegisterContextMenuPicker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "ContextMenu_AddsAChip");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile picked("menu.txt", "hello");
        ClearRow(row.App());
        InstallPicker(row.App());
        PickedPaths().assign(1, picked.Path());
        row.Fake().SetSupportsAttachments(false);
        if (OpenRow(ctx, "Row with a menu")) {
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/Create", ImGuiMouseButton_Right);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, 0);

            row.Fake().SetSupportsAttachments(true);
            ctx->Yield(2);
            ctx->ItemClick("**/Create", ImGuiMouseButton_Right);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, 1);
            if (GImGui->OpenPopupStack.Size == 1) {
                ctx->ItemClick("//$FOCUSED/Add attachment...");
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
            if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(StagedOrigin(g_ui.newIssueDraft.StagedAttachments[0]).c_str(),
                                       smatchet::staging::StageOriginName(smatchet::staging::StageOrigin::Picker));
            }
        }
        PickedPaths().clear();
        CloseRow(ctx, row.App());
    };
}

// "Add attachment..." stages what the user picked, as picked files: unlike a drop, those may come from a network share.
void RegisterPickerAddsChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Picker_AddsAChip");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile picked("picked.txt", "hello");
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        InstallPicker(row.App());
        if (OpenRow(ctx, "Row with a picked file")) {
            ctx->SetRef(kRowHost);
            // Nothing picked (the dialog was cancelled): no chip.
            PickedPaths().clear();
            ctx->ItemClick("**/Add attachment...");
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists("**/x##rmp"));
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());

            PickedPaths().assign(1, picked.Path());
            ctx->ItemClick("**/Add attachment...");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
            if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
                const StagedAttachment& file = g_ui.newIssueDraft.StagedAttachments[0];
                IM_CHECK_NO_RET(file.FileName.find("picked.txt") != std::string::npos);
                IM_CHECK_STR_EQ_NO_RET(StagedOrigin(file).c_str(),
                                       smatchet::staging::StageOriginName(smatchet::staging::StageOrigin::Picker));
            }
        }
        PickedPaths().clear();
        CloseRow(ctx, row.App());
    };
}

const ImGuiTable* GridTable() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        const ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table != nullptr && table->InnerWindow != nullptr && table->LastFrameActive >= g.FrameCount - 1 &&
            std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr &&
            std::strncmp(table->InnerWindow->Name, kGridHost, std::strlen(kGridHost)) == 0) {
            return table;
        }
    }
    return nullptr;
}

// Puts the theme's vertical item spacing back at the end of the scope.
struct ItemSpacingScope {
    ItemSpacingScope() : saved(ImGui::GetStyle().ItemSpacing.y) {}
    ~ItemSpacingScope() { ImGui::GetStyle().ItemSpacing.y = saved; }
    ItemSpacingScope(const ItemSpacingScope&) = delete;
    ItemSpacingScope& operator=(const ItemSpacingScope&) = delete;
    const float saved;
};

// The drop zone is the whole row, not only its ID cell; and where the row is scrolled under the frozen header, a drop
// on the header is not the row's.
void RegisterDropZoneIsTheVisibleRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Drop_ZoneIsTheVisibleRow");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        const TempFile onRow("onrow.txt", "hello");
        const TempFile onHeader("onheader.txt", "hello again");
        BucketE::UiTestWriteScope writable; // the grid pane draws the row only in a writable profile
        row.Fake().SetSupportsAttachments(true);
        ClearRow(row.App());
        ImVec2 at;
        if (!OpenRowInGrid(ctx, at)) {
            CloseRow(ctx, row.App());
            return;
        }
        const char* const kAdd = "**/newissue_draft_id/Add attachment...";
        const float createToAdd = ctx->ItemInfo(kAdd, ImGuiTestOpFlags_NoError).RectFull.GetCenter().y - at.y;
        IM_CHECK_NO_RET(createToAdd > 0.0f);
        const ImGuiTable* table = GridTable();
        IM_CHECK_NO_RET(table != nullptr);
        if (table != nullptr) {
            // Right of the ID column, level with Create.
            const float besideId = table->Columns[0].MaxX + 20.0f;
            IM_CHECK_NO_RET(besideId < table->OuterRect.Max.x);
            smatchet::ui::PostFileDrop({onRow.Path()}, besideId, at.y);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }, 300));
            if (g_ui.newIssueDraft.StagedAttachments.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(StagedOrigin(g_ui.newIssueDraft.StagedAttachments[0]).c_str(),
                                       smatchet::staging::StageOriginName(smatchet::staging::StageOrigin::Drop));
            }
        }
        {
            // The row is shorter than the pane, so its top never scrolls under the header by itself. Wider gaps between
            // the ID cell's buttons make it taller, step by step, until it does.
            const ItemSpacingScope spacing;
            ImVec2 header;
            bool underHeader = false;
            for (int step = 1; step <= 30 && !underHeader; ++step) {
                const float extra = 10.0f * static_cast<float>(step);
                ImGui::GetStyle().ItemSpacing.y = spacing.saved + extra;
                ctx->Yield(2);
                table = GridTable();
                if (table == nullptr) {
                    break;
                }
                ImGui::SetScrollY(table->InnerWindow, table->InnerWindow->ScrollMax.y);
                ctx->Yield(3);
                table = GridTable();
                if (table == nullptr) {
                    break;
                }
                const float frozen =
                    ImGui::TableGetInstanceData(GImGui->Tables.GetByKey(table->ID), 0)->LastFrozenHeight;
                header = ImVec2(table->Columns[0].MaxX + 20.0f, table->OuterRect.Min.y + frozen * 0.5f);
                // Create itself ends up out of sight, so the row's top comes from "Add attachment...", two gaps below.
                const ImGuiTestItemInfo add = ctx->ItemInfo(kAdd, ImGuiTestOpFlags_NoError);
                const float createY = add.RectFull.GetCenter().y - createToAdd - 2.0f * extra;
                underHeader = add.ID != 0 && frozen > 0.0f && createY < header.y;
                ctx->LogInfo("spacing +%.0f: create y=%.0f header y=%.0f", extra, createY, header.y);
            }
            // The row really is under the point, so only the clip keeps the drop off it.
            IM_CHECK_NO_RET(underHeader);
            if (underHeader) {
                smatchet::ui::PostFileDrop({onHeader.Path()}, header.x, header.y);
                ctx->Yield(30);
                IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), static_cast<std::size_t>(1));
            }
        }
        SmatchetToastManager::Instance().DismissAllLive();
        CloseRow(ctx, row.App());
    };
}

// The drop zone is as tall as the row's tallest cell: the description box reaches well below the ID cell's last button.
// A drop only reaches zones drawn inside the app's frame, so this case reads the zone the row registered instead.
void RegisterDropZoneIsTheWholeRowHeight(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Drop_ZoneIsTheWholeRowHeight");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        ClearRow(row.App());
        s_rowHostDescription = true;
        if (OpenRow(ctx, "Tall row")) {
            ctx->Yield(2);
            ctx->SetRef(kRowHost);
            const ImGuiTable* table = ImGui::TableFindByID(ctx->GetID("row_host"));
            const ImGuiTestItemInfo add = ctx->ItemInfo("**/Add attachment...", ImGuiTestOpFlags_NoError);
            float minY = 0.0f;
            float maxY = 0.0f;
            const bool registered = NewIssueRowDropZoneForTests(minY, maxY);
            IM_CHECK_NO_RET(table != nullptr && add.ID != 0 && registered);
            if (table != nullptr && add.ID != 0 && registered) {
                // The row's bottom, once the table closed it, is the description box's foot.
                const float rowBottom = table->OuterRect.Max.y;
                IM_CHECK_GT_NO_RET(rowBottom, add.RectFull.Max.y + ImGui::GetFrameHeightWithSpacing());
                IM_CHECK_LE_NO_RET(minY, add.RectFull.Min.y);
                IM_CHECK_GE_NO_RET(maxY, rowBottom - 1.0f);
            }
        }
        s_rowHostDescription = false;
        CloseRow(ctx, row.App());
    };
}

// True when `s` is whole UTF-8 sequences: no lead byte without its continuation bytes, no stray continuation byte.
bool WholeUtf8(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) {
            return false;
        }
        for (std::size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) {
                return false;
            }
        }
        i += len;
    }
    return true;
}

// A chip's label: a short name as it is; a long one cut in the middle, never inside a character.
void RegisterChipLabelCut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "ChipLabel_CutsLongNamesOnCharacters");
    t->TestFunc = [](ImGuiTestContext*) {
        IM_CHECK_STR_EQ_NO_RET(smatchet::ui::ChipLabel("a.txt", 5).c_str(), "a.txt (5 B)");
        // "a" first, so the 16th byte is the second byte of an "é" and the head cut must step back one byte.
        std::string longName = "a";
        std::string head = "a";
        std::string tail;
        for (int i = 0; i < 30; ++i) {
            if (i < 7) {
                head += "\xC3\xA9";
            }
            if (i >= 24) {
                tail += "\xC3\xA9";
            }
            longName += "\xC3\xA9"; // é, two bytes
        }
        longName += ".png";
        const std::string label = smatchet::ui::ChipLabel(longName, 2048);
        IM_CHECK_NO_RET(WholeUtf8(label));
        IM_CHECK_STR_EQ_NO_RET(label.c_str(), (head + "..." + tail + ".png (2 KB)").c_str());
        IM_CHECK_NO_RET(label.find("...") != std::string::npos);
        IM_CHECK_NO_RET(label.find(".png (2 KB)") != std::string::npos);
        IM_CHECK_NO_RET(label.size() < longName.size());
    };
}

// A field's text in the row, as its input shows it.
std::string RowText(const char* fieldId) {
    const auto it = g_ui.newIssueDraftEditBufs.find(fieldId);
    return it == g_ui.newIssueDraftEditBufs.end() ? std::string() : std::string(it->second.c_str());
}

std::string SentText(RowFixture& row, const char* fieldId) {
    const auto& sent = row.Fake().LastCreateFieldValues();
    const auto it = sent.find(fieldId);
    return it == sent.end() ? std::string() : it->second;
}

const char* const kCreateAnother = "**/##create_another";

// Opens the labels list. A combo tells the test engine no label, so it is clicked beside the environment field.
void OpenLabelsList(ImGuiTestContext* ctx) {
    const ImGuiTestItemInfo environment = ctx->ItemInfo("**/environment/##input");
    ctx->MouseMoveToPos(ImVec2(environment.RectFull.Max.x + 30.0f, environment.RectFull.GetCenter().y));
    ctx->MouseClick(0);
    ctx->Yield(3);
    IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size > 0);
}

// The row host with every text column, and "Create another" as the case needs it. Puts both back.
class AllFieldsRow {
  public:
    explicit AllFieldsRow(bool createAnother) : createAnotherBefore_(g_ui.cfg.CreateAnotherIssue) {
        s_rowHostDescription = true;
        s_rowHostMoreFields = true;
        g_ui.cfg.CreateAnotherIssue = createAnother;
    }
    ~AllFieldsRow() {
        s_rowHostDescription = false;
        s_rowHostMoreFields = false;
        g_ui.cfg.CreateAnotherIssue = createAnotherBefore_;
    }
    AllFieldsRow(const AllFieldsRow&) = delete;
    AllFieldsRow& operator=(const AllFieldsRow&) = delete;

  private:
    bool createAnotherBefore_;
};

void PasteText(ImGuiTestContext* ctx, const std::string& text) {
    ImGui::SetClipboardText(text.c_str());
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
    ctx->Yield(2);
}

// #3259: a text longer than the old 511-byte fields is neither cut in the row nor in what is sent.
void RegisterLongTextIsNotCut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Fields_LongTextIsSentWhole");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/false);
        const std::string longSummary = std::string(900, 's') + "END";
        const std::string longEnvironment = std::string(1500, 'e') + "END";
        ClearRow(row.App());
        if (!OpenRow(ctx, "")) {
            CloseRow(ctx, row.App());
            return;
        }
        PasteText(ctx, longSummary);
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        PasteText(ctx, longEnvironment);
        IM_CHECK_NO_RET(RowText("summary") == longSummary);
        IM_CHECK_NO_RET(RowText("environment") == longEnvironment);
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        IM_CHECK_NO_RET(SentText(row, "summary") == longSummary);
        IM_CHECK_NO_RET(SentText(row, "environment") == longEnvironment);
        CloseRow(ctx, row.App());
    };
}

// #10 and #42: the labels cell is a list that also offers labels only the tracker knows, and adds a new one.
void RegisterLabelsList(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Labels_ListOffersTheTrackersLabels");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/false);
        row.Fake().SetLabelList({"Only-On-Tracker"}, /*perProject=*/true); // on no loaded ticket
        ClearRow(row.App());
        if (!OpenRow(ctx, "Row with labels")) {
            CloseRow(ctx, row.App());
            return;
        }
        ctx->SetRef(kRowHost);
        OpenLabelsList(ctx);
        const bool listed = YieldUntil(
            ctx,
            [&row] {
                const auto list = row.App().TrackerLabelsForProject("OFF");
                return list.labels && list.labels->size() == 1;
            },
            600);
        IM_CHECK_NO_RET(listed);
        ctx->Yield(2);
        // Lower case on purpose: with the tracker's label in the list the pick takes its spelling, without it the
        // list could only add the text as typed.
        ctx->KeyChars("only-on");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.FieldValues["labels"].c_str(), "Only-On-Tracker");

        // A label the tracker does not have yet is added from the same list.
        if (GImGui->OpenPopupStack.Size == 0) {
            OpenLabelsList(ctx);
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("brand-new");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        const std::string both = g_ui.newIssueDraft.FieldValues["labels"];
        ctx->LogInfo("labels: '%s'", both.c_str());
        IM_CHECK_NO_RET(both.find("Only-On-Tracker") != std::string::npos);
        IM_CHECK_NO_RET(both.find("brand-new") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(RowText("labels").c_str(), both.c_str());
        if (GImGui->OpenPopupStack.Size > 0) {
            ImGui::ClosePopupToLevel(0, true);
        }
        ctx->Yield(2);

        ctx->ItemClick("**/newissue_draft_id/Create");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "labels").c_str(), both.c_str());
        CloseRow(ctx, row.App());
    };
}

// "Create another": after a create the row stays with its project, type and other fields, an empty summary and
// description and the caret in Summary. A failed create leaves everything; unticked, the row closes as before.
void RegisterCreateAnother(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_KeepsTheRowForTheNextIssue");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true;                      // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true); // set here: the tick box would save the read-only mode too
        const TempFile file("notes.txt", "hello");
        row.Fake().SetSupportsAttachments(false); // the file is then reported as not uploaded, the issue still created
        ClearRow(row.App());
        if (!OpenRow(ctx, "First issue")) {
            CloseRow(ctx, row.App());
            return;
        }
        ctx->SetRef(kRowHost);
        IM_CHECK_NO_RET(ctx->ItemExists(kCreateAnother));
        ctx->ItemClick("**/summary/##input");
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyChars("First body");
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Windows 11");
        g_ui.newIssueDraft.StagedAttachments.push_back(FileAt(file.Path(), "notes.txt"));
        const std::size_t before = row.Fake().CreateIssueCallCount();

        // Refused: nothing is emptied.
        row.Fake().EnqueueCreateIssueFailure("Refused by the test");
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "First issue");
        IM_CHECK_STR_EQ_NO_RET(RowText("description").c_str(), "First body");
        IM_CHECK_EQ_NO_RET(g_ui.newIssueDraft.StagedAttachments.size(), 1u);

        ctx->ItemClick("**/summary/##input");
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCallCount(), before + 2);
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "description").c_str(), "First body");
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        ctx->LogInfo("banner: '%s' / '%s'", g_ui.gridEditError.c_str(), g_ui.gridEditSuccess.c_str());
        IM_CHECK_NO_RET(g_ui.gridEditError.rfind("Created ", 0) == 0); // names the issue and the file it lacks
        IM_CHECK_NO_RET(g_ui.gridEditError.find("notes.txt") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.ProjectKey.c_str(), "OFF");
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.IssueTypeName.c_str(), "Task");
        IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(RowText("description").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(RowText("environment").c_str(), "Windows 11");
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty()); // the file went with the first issue

        // The caret is in Summary: typing is the next issue's title, and the kept field goes with it.
        ctx->KeyChars("Second issue");
        IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "Second issue");
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCallCount(), before + 3);
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.rfind("Created ", 0) == 0);
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "summary").c_str(), "Second issue");
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "description").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "environment").c_str(), "Windows 11");

        // Text that is no longer what was sent is the user's next issue: a finishing create leaves it alone.
        ctx->KeyChars("Third, typed early");
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "OFF-900";
        std::promise<IssueCreateResult> done;
        done.set_value(created);
        g_ui.newIssueCreateFuture = done.get_future();
        g_ui.newIssueCreateInFlight = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "Third, typed early");

        // Unticked: the row closes after the create.
        g_ui.cfg.CreateAnotherIssue = false;
        ctx->ItemClick("**/summary/##input");
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        CloseRow(ctx, row.App());
    };
}

// After a create the kept fields are the row's own, not typed text: Esc on the untouched next issue asks nothing.
// With the tracker unreachable the issue is queued, and the row stays the same way.
void RegisterCreateAnotherQueued(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_QueuedOfflineAndUntouchedEsc");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "Queued issue")) {
            CloseRow(ctx, row.App());
            return;
        }
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Linux");
        const std::size_t queuedBefore = row.App().GetPendingCreates().size();
        {
            const smatchet_tests::ScopedFakeNetworkReset network;
            smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
            IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
            ctx->Yield(3);
            const std::vector<PendingCreate> queued = row.App().GetPendingCreates();
            IM_CHECK_EQ_NO_RET(queued.size(), queuedBefore + 1);
            if (!queued.empty()) {
                row.App().DeletePendingCreates({queued.back().Id}); // never leak the row into a later case
            }
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [&row] {
            row.App().RequestTrackerProbeNow(); // the next case finds the tracker reachable again
            return row.App().GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable;
        }));
        ctx->LogInfo("banner: '%s' / '%s'", g_ui.gridEditError.c_str(), g_ui.gridEditSuccess.c_str());
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(RowText("environment").c_str(), "Linux");
        IM_CHECK_NO_RET(GImGui->ActiveId != 0); // the caret is back in Summary
        const int popups = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, popups);
        CloseRow(ctx, row.App());
    };
}

// The same tick box in Quick Create: the window stays with its project and type, the fields empty.
void RegisterQuickCreateAnother(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_QuickCreateStaysOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        const AllFieldsRow fields(/*createAnother=*/false);
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        g_ui.quickCreateArgProject = "OFF";
        g_ui.quickCreateArgIssueType = "Task";
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch && GImGui->ActiveId != 0; }, 60));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick(kCreateAnother);
        IM_CHECK_NO_RET(g_ui.cfg.CreateAnotherIssue); // one setting for both forms
        const std::string project = g_ui.quickCreateDraft.ProjectKey;
        const std::string type = g_ui.quickCreateDraft.IssueTypeName;
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A); // over the engine-context prefill, if any
        ctx->KeyChars("Quick body");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Quick one");
        const std::size_t before = row.Fake().CreateIssueCallCount();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCallCount(), before + 1);
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "description").c_str(), "Quick body");
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), project.c_str());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), type.c_str());
        IM_CHECK_NO_RET(!g_ui.quickCreateDescUserEdited);
        IM_CHECK_NO_RET(std::string(g_ui.quickCreateDescBuf.data()).find("Quick body") == std::string::npos);
        ctx->KeyChars("Quick two"); // the caret is in Summary, which is empty
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "Quick two");

        // The app closes while a create runs whose text is still in the window: it is not offered again (#3581).
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("Quick one"); // what was sent
        ctx->Yield(2);
        const auto keptSummary = [] {
            smatchet::drafts::DraftEntry kept;
            return smatchet::drafts::Get("quickcreate.summary", "popup", kept) ? kept.Text : std::string();
        };
        IM_CHECK_STR_EQ_NO_RET(keptSummary().c_str(), "Quick one");
        {
            IssueCreateResult created;
            created.Ok = true;
            created.IssueKey = "OFF-901";
            std::promise<IssueCreateResult> done;
            done.set_value(created);
            g_ui.quickCreateFuture = done.get_future();
            g_ui.quickCreateInFlight = true;
        }
        DrainUiDrawSessionFuturesBeforeAppTeardown(row.App());
        g_ui.bulkImportCancel.Reset(); // the drain stopped imports for good
        IM_CHECK_STR_EQ_NO_RET(keptSummary().c_str(), "");
        ctx->Yield(2);
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("Quick two");

        // Not while a create runs: unticked then, its end would close the window with "Quick two" in it.
        g_ui.quickCreateInFlight = true;
        ctx->Yield(2);
        IM_CHECK_NO_RET((ctx->ItemInfo(kCreateAnother).ItemFlags & ImGuiItemFlags_Disabled) != 0);
        g_ui.quickCreateInFlight = false;
        ctx->Yield(2);

        // Unticked: it closes after the create, as before.
        ctx->ItemClick(kCreateAnother);
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        g_ui.showQuickCreateIssue = false;
        smatchet::drafts::Erase("quickcreate.summary", "popup");
        smatchet::drafts::Erase("quickcreate.description", "popup");
        ctx->Yield(2);
    };
}

std::string KeptText(const char* surface, const std::string& scope) {
    smatchet::drafts::DraftEntry kept;
    return smatchet::drafts::Get(surface, scope, kept) ? kept.Text : std::string();
}

std::string KeptRowText(RowFixture& row) { return KeptText("newissue.row", NewIssueRowDraftScope(row.App())); }

bool Holds(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

IssueCreateResult CreatedResult() {
    IssueCreateResult r;
    r.Ok = true;
    r.IssueKey = "OFF-900";
    return r;
}

// "Create another" and the kept draft: the sent issue's entry goes, and the next issue's holds what is typed together
// with the fields it took over. The parent goes along without a parent column.
void RegisterCreateAnotherKeptDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_KeptDraftIsTheNextIssue");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        ClearRow(row.App());
        if (!OpenRow(ctx, "First issue")) {
            CloseRow(ctx, row.App());
            return;
        }
        g_ui.newIssueDraft.ParentKey = "OFF-1";
        g_ui.newIssueDraft.FieldValues["parent"] = "OFF-1";
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Windows 11");
        ctx->Yield(2);
        IM_CHECK_NO_RET(Holds(KeptRowText(row), "First issue"));
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(row.Fake().LastCreateParentKey().c_str(), "OFF-1");
        IM_CHECK_STR_EQ_NO_RET(KeptRowText(row).c_str(), ""); // the taken-over fields alone are not kept

        ctx->KeyChars("Second issue");
        ctx->Yield(2);
        const std::string kept = KeptRowText(row);
        ctx->LogInfo("kept: %s", kept.c_str());
        IM_CHECK_NO_RET(Holds(kept, "Second issue"));
        IM_CHECK_NO_RET(Holds(kept, "Windows 11"));
        IM_CHECK_NO_RET(!Holds(kept, "First issue"));
        IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SentText(row, "summary").c_str(), "Second issue");
        IM_CHECK_STR_EQ_NO_RET(row.Fake().LastCreateParentKey().c_str(), "OFF-1");

        // Another field changed while the create runs is typed text of the next issue: Esc asks before it goes.
        std::promise<IssueCreateResult> running;
        g_ui.newIssueCreateFuture = running.get_future();
        g_ui.newIssueCreateInFlight = true;
        ctx->SetRef(kRowHost);
        ctx->ItemClick("**/environment/##input");
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars(" and Linux");
        ctx->Yield(2);
        running.set_value(CreatedResult());
        ctx->Yield(3);
        IM_CHECK_NO_RET(Holds(KeptRowText(row), "Windows 11 and Linux"));
        const int popups = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, popups + 1);
        if (GImGui->OpenPopupStack.Size > popups) {
            ImGui::ClosePopupToLevel(popups, true);
        }
        CloseRow(ctx, row.App());
    };
}

// A view change closes the row while its create runs. What was typed since the send is kept: as the next issue once the
// sent one exists, as the whole row when it was refused.
void RegisterCreateAnotherClosedEarly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_ViewChangeKeepsTextTypedEarly");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        IssueCreateResult refused;
        refused.Error = "refused";
        for (const bool created : {true, false}) {
            ClearRow(row.App());
            if (!OpenRow(ctx, "First issue")) {
                break;
            }
            ctx->KeyPress(ImGuiKey_Tab); // summary -> description
            ctx->KeyPress(ImGuiKey_Tab); // description -> environment
            ctx->KeyChars("Windows 11");
            IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
            ctx->Yield(3); // the row is open for the next issue, the caret in its summary
            std::promise<IssueCreateResult> running;
            g_ui.newIssueCreateFuture = running.get_future();
            g_ui.newIssueCreateInFlight = true;
            ctx->KeyChars("Typed early");
            ctx->Yield(2);
            CancelUnfinishedNewIssueForGridChange(g_ui);
            ctx->Yield(2);
            IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
            running.set_value(created ? CreatedResult() : refused);
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
            const std::string kept = KeptRowText(row);
            ctx->LogInfo("kept: %s", kept.c_str());
            IM_CHECK_NO_RET(Holds(kept, "Typed early"));
            IM_CHECK_NO_RET(Holds(kept, "Windows 11"));
            IM_CHECK_NO_RET(!Holds(kept, "First issue"));
        }

        // Only the project was changed since the send, and the issue was refused: the kept row has the new one.
        ClearRow(row.App());
        if (OpenRow(ctx, "Refused issue")) {
            ctx->Yield(2);
            std::promise<void> release;
            const std::shared_future<void> released = release.get_future().share();
            row.Fake().OnCreateIssue = [released]() { released.wait(); };
            row.Fake().EnqueueCreateIssueFailure("refused");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter); // a real send, so only the project differs from it
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueCreateInFlight; }, 60));
            g_ui.newIssueDraft.ProjectKey = "PICKED";
            CancelUnfinishedNewIssueForGridChange(g_ui);
            release.set_value();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            row.Fake().OnCreateIssue = nullptr;
            ctx->Yield(2);
            const std::string kept = KeptRowText(row);
            IM_CHECK_NO_RET(Holds(kept, "Refused issue"));
            IM_CHECK_NO_RET(Holds(kept, "PICKED"));
        }
        CloseRow(ctx, row.App());
    };
}

// The same close, right after the send and with a sent text no column shows. The issue that exists now is never kept:
// "+ New Issue" would file it again. A row from the offline queue keeps new text too, but not over another issue.
void RegisterCreateAnotherClosedSentText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_ViewChangeDropsTheSentIssue");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        s_rowHostDescription = false;
        const std::string scope = NewIssueRowDraftScope(row.App());
        const std::string first =
            R"({"project":"OFF","fields":{"summary":"First issue","description":"Unseen text","duedate":"2031-01-02"}})";
        const std::string other = R"({"project":"OFF","fields":{"summary":"Another unsaved issue"}})";
        struct Case {
            bool Another, TypedSince, FromQueue, OtherWaits;
        };
        for (const Case c :
             {Case{true, false, false, false}, Case{true, true, false, false}, Case{false, true, false, false},
              Case{true, true, true, false}, Case{true, true, true, true}}) {
            ctx->LogInfo("another %d typed %d queue %d other %d", c.Another, c.TypedSince, c.FromQueue, c.OtherWaits);
            ClearRow(row.App());
            g_ui.cfg.CreateAnotherIssue = c.Another;
            s_drawRowHost = true;
            ctx->Yield(2);
            if (c.FromQueue) {
                if (c.OtherWaits) {
                    smatchet::drafts::Put("newissue.row", scope, other);
                }
                g_ui.newIssueDraft.ProjectKey = "OFF";
                g_ui.newIssueDraft.IssueTypeName = "Task";
                g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
                g_ui.newIssueDraft.FieldValues["summary"] = "First issue";
                g_ui.newIssueDraftActive = true; // as "Open as draft" does: no caret request
                ctx->Yield(3);
            } else {
                smatchet::drafts::Put("newissue.row", scope, first);
                IM_CHECK_NO_RET(OpenRow(ctx, ""));
            }
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/summary/##input");
            std::promise<void> release;
            const std::shared_future<void> released = release.get_future().share();
            row.Fake().OnCreateIssue = [released]() { released.wait(); };
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            const bool sending = YieldUntil(ctx, [] { return g_ui.newIssueCreateInFlight; }, 60);
            IM_CHECK_NO_RET(sending);
            if (sending && c.TypedSince) {
                ctx->ItemClick("**/summary/##input");
                ctx->KeyPress(ImGuiKey_End);
                ctx->KeyChars(" typed since");
                ctx->Yield(2);
            }
            CancelUnfinishedNewIssueForGridChange(g_ui);
            release.set_value();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            row.Fake().OnCreateIssue = nullptr;
            ctx->Yield(2);
            const std::string kept = KeptRowText(row);
            ctx->LogInfo("kept: %s", kept.c_str());
            if (c.OtherWaits) {
                IM_CHECK_STR_EQ_NO_RET(kept.c_str(), other.c_str());
            } else if (c.Another && c.TypedSince) {
                IM_CHECK_NO_RET(Holds(kept, "typed since"));
                IM_CHECK_NO_RET(!Holds(kept, "Unseen text"));
                IM_CHECK_NO_RET(c.FromQueue || Holds(kept, "2031-01-02")); // carried over, as in an open row
            } else {
                IM_CHECK_STR_EQ_NO_RET(kept.c_str(), "");
            }
            if (!c.FromQueue) {
                IM_CHECK_STR_EQ_NO_RET(SentText(row, "description").c_str(), "Unseen text");
            }
        }
        s_rowHostDescription = true;
        CloseRow(ctx, row.App());
    };
}

// A row loaded from the offline queue is not kept, but the next issue typed into it is held nowhere else and is. An
// unsaved issue that already waits under the same entry is left alone.
void RegisterCreateAnotherUnkeptRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_RowFromTheQueueKeepsTheNext");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        for (const bool otherWaits : {false, true}) {
            ClearRow(row.App());
            s_drawRowHost = true;
            ctx->Yield(2);
            const std::string other = R"({"project":"OFF","fields":{"summary":"Another unsaved issue"}})";
            if (otherWaits) {
                smatchet::drafts::Put("newissue.row", NewIssueRowDraftScope(row.App()), other);
            }
            g_ui.newIssueDraft.ProjectKey = "OFF";
            g_ui.newIssueDraft.IssueTypeName = "Task";
            g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
            g_ui.newIssueDraft.FieldValues["summary"] = "From the queue";
            PendingCreate queued;
            queued.Id = 987654;
            g_ui.newIssueDraft.ReplacesPending = row.App().HoldPendingCreate(queued);
            g_ui.newIssueDraft.QueuedAccount = "0123456789ab";
            IM_CHECK_NO_RET(g_ui.newIssueDraft.ReplacesPending != nullptr);
            g_ui.newIssueDraftActive = true; // as "Open as draft" does: no caret request
            ctx->Yield(3);
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/summary/##input");
            ctx->KeyPress(ImGuiKey_End);
            ctx->KeyChars("!");
            ctx->Yield(2);
            const std::string before = otherWaits ? other : std::string();
            IM_CHECK_STR_EQ_NO_RET(KeptRowText(row).c_str(), before.c_str());
            IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(SentText(row, "summary").c_str(), "From the queue!");
            IM_CHECK_NO_RET(g_ui.newIssueDraft.ReplacesPending == nullptr); // or the next issue would delete that row
            IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.QueuedAccount.c_str(), "");
            ctx->KeyChars("Next one");
            ctx->Yield(2);
            if (otherWaits) {
                IM_CHECK_STR_EQ_NO_RET(KeptRowText(row).c_str(), other.c_str());
            } else {
                IM_CHECK_NO_RET(Holds(KeptRowText(row), "Next one"));
            }
        }

        // Refused, and closed by a view change meanwhile: the queued entry is sent again, so only the new text is kept.
        for (const bool createAnother : {true, false}) {
            g_ui.cfg.CreateAnotherIssue = createAnother;
            ClearRow(row.App());
            s_drawRowHost = true;
            ctx->Yield(2);
            PendingCreate queued;
            queued.Id = 987655;
            g_ui.newIssueDraft.ProjectKey = "OFF";
            g_ui.newIssueDraft.IssueTypeName = "Task";
            g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
            g_ui.newIssueDraft.FieldValues["summary"] = "From the queue";
            g_ui.newIssueDraft.ReplacesPending = row.App().HoldPendingCreate(queued);
            g_ui.newIssueDraftActive = true;
            ctx->Yield(3);
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/summary/##input");
            std::promise<void> release;
            const std::shared_future<void> released = release.get_future().share();
            row.Fake().OnCreateIssue = [released]() { released.wait(); };
            row.Fake().EnqueueCreateIssueFailure("refused");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueCreateInFlight; }, 60));
            ctx->ItemClick("**/environment/##input");
            ctx->KeyChars("Typed since");
            ctx->Yield(2);
            CancelUnfinishedNewIssueForGridChange(g_ui);
            release.set_value();
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            row.Fake().OnCreateIssue = nullptr;
            ctx->Yield(2);
            ctx->LogInfo("kept: %s", KeptRowText(row).c_str());
            IM_CHECK_NO_RET(Holds(KeptRowText(row), "Typed since"));
            IM_CHECK_NO_RET(!Holds(KeptRowText(row), "From the queue"));
        }
        CloseRow(ctx, row.App());
    };
}

// After a create the caret goes to Summary only when the user is not typing somewhere else, and not before a mouse
// button that is still held has been let go.
void RegisterCreateAnotherCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_CaretWaitsAndIsNotTaken");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        const AllFieldsRow fields(/*createAnother=*/true);
        ClearRow(row.App());
        s_otherText.clear();
        s_drawOtherBox = true;
        if (OpenRow(ctx, "Same title")) {
            IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx)); // what a finishing create compares the row with
            ctx->Yield(3);

            // The user went to another window while the create ran.
            ctx->KeyChars("Same title");
            {
                std::promise<IssueCreateResult> running;
                g_ui.newIssueCreateFuture = running.get_future();
                g_ui.newIssueCreateInFlight = true;
                ctx->ItemClick((std::string("//") + kOtherHost + "/##other").c_str());
                ctx->KeyChars("note");
                running.set_value(CreatedResult());
                ctx->Yield(3);
            }
            ctx->KeyChars("s");
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(s_otherText.c_str(), "notes");
            IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "");

            // A mouse button is still down on a control when the create ends.
            ctx->SetRef(kRowHost);
            ctx->ItemClick("**/summary/##input");
            ctx->KeyChars("Same title");
            {
                std::promise<IssueCreateResult> running;
                g_ui.newIssueCreateFuture = running.get_future();
                ctx->MouseMove(kCreateAnother);
                ctx->MouseDown(0); // pressed before the create counts as running: the tick box is disabled then
                g_ui.newIssueCreateInFlight = true;
                running.set_value(CreatedResult());
                ctx->Yield(3);
            }
            IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "");
            IM_CHECK_NO_RET(GImGui->ActiveId != 0);                           // the held control
            ctx->MouseMoveToPos(ImGui::GetMousePos() + ImVec2(0.0f, 300.0f)); // let go outside: nothing is ticked
            ctx->MouseUp(0);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.cfg.CreateAnotherIssue);
            ctx->KeyChars("Next");
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(RowText("summary").c_str(), "Next");
        }
        s_drawOtherBox = false;
        CloseRow(ctx, row.App());
    };
}

void OpenQuickCreateForTest(ImGuiTestContext* ctx, const char* callerSummary) {
    g_ui.quickCreateArgSummary = callerSummary;
    g_ui.quickCreateArgDescription.clear();
    g_ui.quickCreateArgProject = "OFF";
    g_ui.quickCreateArgIssueType = "Task";
    g_ui.showQuickCreateIssue = true;
    g_ui.quickCreateOpenLatch = true;
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch && GImGui->ActiveId != 0; }, 60));
}

// Lets a create that "runs" end with `result` after the user typed `typed` into the summary meanwhile.
// `closeFirst`: the window is closed, as with its X, before the create ends.
void LandQuickCreateWhileTyping(ImGuiTestContext* ctx, const char* typed, const IssueCreateResult& result,
                                bool closeFirst = false) {
    std::promise<IssueCreateResult> running;
    g_ui.quickCreateFuture = running.get_future();
    g_ui.quickCreateInFlight = true; // what Submit does
    ctx->KeyPress(ImGuiKey_End);
    ctx->KeyChars(typed);
    ctx->Yield(2);
    if (closeFirst) {
        ImGui::ClearActiveID();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
    }
    running.set_value(result);
    ctx->Yield(3);
    IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
}

// Quick Create with "Create another": text typed while the create runs is the next issue. It stays and is kept, also
// when a caller filled the summary. An issue that ends up in the offline queue is the one that was sent.
void RegisterQuickCreateAnotherTypedEarly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_QuickCreateKeepsTextTypedEarly");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        const AllFieldsRow fields(/*createAnother=*/true);
        smatchet::drafts::Erase("quickcreate.summary", "popup");
        smatchet::drafts::Erase("quickcreate.description", "popup");
        OpenQuickCreateForTest(ctx, "");
        ctx->KeyChars("Quick one");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "");

        // Engine context that lands while the create runs is not typed text: it goes, and the caret is in Summary.
        ctx->KeyChars("Quick one");
        const std::string context = "Engine context";
        IM_CHECK_NO_RET(g_ui.quickCreateDescBuf.size() > context.size());
        std::copy(context.begin(), context.end(), g_ui.quickCreateDescBuf.begin());
        g_ui.quickCreateDescBuf[context.size()] = '\0';
        IM_CHECK_NO_RET(!g_ui.quickCreateDescUserEdited);
        LandQuickCreateWhileTyping(ctx, "", CreatedResult());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDescBuf.data(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.description", "popup").c_str(), "");

        LandQuickCreateWhileTyping(ctx, "Typed early", CreatedResult());
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "Typed early");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Typed early");

        // The tracker did not answer, and the project was changed for the next issue meanwhile.
        const std::size_t queuedBefore = row.App().GetPendingCreates().size();
        IssueDraft sent = g_ui.quickCreateDraft;
        sent.FieldValues["summary"] = "Quick one";
        IssueCreateResult unreachable;
        {
            const smatchet_tests::ScopedFakeNetworkReset network;
            smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
            std::future<IssueCreateResult> create = row.App().CreateOrQueueIssueAsync(sent); // as the popup's Create
            g_ui.quickCreateDraft.ProjectKey = "OTHER";
            const bool ended = YieldUntil(
                ctx, [&create] { return create.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, 600);
            IM_CHECK_NO_RET(ended);
            if (ended) {
                unreachable = create.get();
            }
        }
        IM_CHECK_NO_RET(!unreachable.Ok && unreachable.QueuedOfflineId > 0);
        // Read before the tracker is back: the queue sends the row then.
        const std::vector<PendingCreate> queued = row.App().GetPendingCreates();
        IM_CHECK_EQ_NO_RET(queued.size(), queuedBefore + 1);
        if (queued.size() > queuedBefore) {
            ctx->LogInfo("queued: %s", queued.back().Payload.c_str());
            IM_CHECK_NO_RET(Holds(queued.back().Payload, "Quick one"));
            IM_CHECK_NO_RET(!Holds(queued.back().Payload, "OTHER"));
            row.App().DeletePendingCreates({queued.back().Id}); // never leak the row into a later case
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [&row] {
            row.App().RequestTrackerProbeNow(); // the next case finds the tracker reachable again
            return row.App().GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable;
        }));
        LandQuickCreateWhileTyping(ctx, "!", unreachable);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "OTHER");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "Typed early!");

        // Typed early as above, but the window is closed before the create ends: the next open has the text.
        LandQuickCreateWhileTyping(ctx, " and more", CreatedResult(), /*closeFirst=*/true);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Typed early! and more");
        OpenQuickCreateForTest(ctx, "");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "Typed early! and more");

        // The same when the tracker refuses the issue.
        IssueCreateResult refused;
        refused.Error = "refused";
        LandQuickCreateWhileTyping(ctx, "?", refused, /*closeFirst=*/true);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Typed early! and more?");

        // A caller's text, sent and edited while that create runs, is the user's from then on and is kept.
        ImGui::ClearActiveID();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        smatchet::drafts::Put("quickcreate.summary", "popup", "Mine");
        OpenQuickCreateForTest(ctx, "From the caller");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Mine");
        LandQuickCreateWhileTyping(ctx, " too", CreatedResult());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "From the caller too");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "From the caller too");

        ImGui::ClearActiveID();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        smatchet::drafts::Erase("quickcreate.summary", "popup");
        smatchet::drafts::Erase("quickcreate.description", "popup");
    };
}

void SetSavedReadOnly(bool readOnly) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.ReadOnlyMode = readOnly;
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
}

// A create that fails after its window was closed: what was typed while it ran is kept, whichever way it failed.
void RegisterQuickCreateFailedClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_FailedCreateOfAClosedWindowKeepsText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        const AllFieldsRow fields(/*createAnother=*/true);
        const char* const surfaces[] = {"quickcreate.summary", "quickcreate.description", "quickcreate.maybe_created"};
        for (const char* surface : surfaces) {
            smatchet::drafts::Erase(surface, "popup");
        }

        // The tracker did not answer and the offline queue takes nothing in read-only mode.
        const std::size_t queuedBefore = row.App().GetPendingCreates().size();
        IssueCreateResult unreachable;
        unreachable.Error = "unreachable";
        unreachable.ErrorTransient = true;
        OpenQuickCreateForTest(ctx, "");
        ctx->KeyChars("Sent");
        SetSavedReadOnly(true);
        LandQuickCreateWhileTyping(ctx, " and more", unreachable, /*closeFirst=*/true);
        SetSavedReadOnly(false);
        IM_CHECK_EQ_NO_RET(row.App().GetPendingCreates().size(), queuedBefore);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Sent and more");

        // It may have been created: the kept text is marked.
        IssueCreateResult ambiguous;
        ambiguous.Error = "no answer";
        ambiguous.ReplayMayDuplicate = true;
        OpenQuickCreateForTest(ctx, "");
        LandQuickCreateWhileTyping(ctx, "!", ambiguous, /*closeFirst=*/true);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Sent and more!");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.maybe_created", "popup").c_str(), "1");

        // Emptied while it ran: nothing is kept, so no mark is left for a later draft.
        OpenQuickCreateForTest(ctx, "");
        {
            std::promise<IssueCreateResult> running;
            g_ui.quickCreateFuture = running.get_future();
            g_ui.quickCreateInFlight = true;
            ctx->KeyPress(ImGuiKey_End);
            ctx->KeyPress(ImGuiKey_Backspace, 20); // more than the text is long
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "");
            ImGui::ClearActiveID();
            g_ui.showQuickCreateIssue = false;
            ctx->Yield(2);
            running.set_value(ambiguous);
            ctx->Yield(3);
        }
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.maybe_created", "popup").c_str(), "");

        // A caller's text, edited while the create runs, is the user's.
        smatchet::drafts::Put("quickcreate.summary", "popup", "Mine");
        OpenQuickCreateForTest(ctx, "From the caller");
        LandQuickCreateWhileTyping(ctx, " too", ambiguous, /*closeFirst=*/true);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "From the caller too");
        for (const char* surface : surfaces) {
            smatchet::drafts::Erase(surface, "popup");
        }
        ctx->Yield(2);
    };
}

// The user types `typed`, then an open with its own summary is asked for, and the create ends before that open drew.
void LandQuickCreateBeforeWaitingOpen(ImGuiTestContext* ctx, const char* typed, const IssueCreateResult& result) {
    std::promise<IssueCreateResult> running;
    g_ui.quickCreateFuture = running.get_future();
    g_ui.quickCreateInFlight = true; // what Submit does
    ctx->KeyPress(ImGuiKey_End);
    ctx->KeyChars(typed);
    ctx->Yield(2);
    ImGui::ClearActiveID();
    g_ui.quickCreateArgSummary = "Asked for";
    g_ui.showQuickCreateIssue = true;
    g_ui.quickCreateOpenLatch = true;
    running.set_value(result);
    ctx->Yield(4);
    IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
    IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
    IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "Asked for");
}

// An open that waits while a create ends shows its own text, and what was typed for the next issue is kept. A caller's
// text that the user did not edit never replaces the kept text.
void RegisterQuickCreateWaitingOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_WaitingOpenAndCallerTextKeepTheDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        const AllFieldsRow fields(/*createAnother=*/true);
        const char* const surfaces[] = {"quickcreate.summary", "quickcreate.description", "quickcreate.maybe_created"};
        const auto eraseKept = [&surfaces] {
            for (const char* surface : surfaces) {
                smatchet::drafts::Erase(surface, "popup");
            }
        };
        IssueCreateResult refused;
        refused.Error = "refused";
        for (const IssueCreateResult& result : {CreatedResult(), refused}) {
            eraseKept();
            OpenQuickCreateForTest(ctx, "");
            LandQuickCreateBeforeWaitingOpen(ctx, "Next one", result);
            IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Next one");
        }
        g_ui.cfg.CreateAnotherIssue = false;
        eraseKept();
        OpenQuickCreateForTest(ctx, "");
        LandQuickCreateBeforeWaitingOpen(ctx, "", CreatedResult());
        g_ui.cfg.CreateAnotherIssue = true;

        // Sent for real, so the window knows what it sent; then the same text from a caller, whose create may have
        // landed or not.
        const std::size_t before = row.Fake().CreateIssueCallCount();
        OpenQuickCreateForTest(ctx, "From the caller");
        ctx->Yield(3); // ImGui gives a field its Enter key a frame after the caret
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCallCount(), before + 1);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), "");
        smatchet::drafts::Put("quickcreate.summary", "popup", "Mine");
        IssueCreateResult ambiguous;
        ambiguous.Error = "no answer";
        ambiguous.ReplayMayDuplicate = true;
        OpenQuickCreateForTest(ctx, "From the caller");
        LandQuickCreateWhileTyping(ctx, "", ambiguous, /*closeFirst=*/true);
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.summary", "popup").c_str(), "Mine");
        IM_CHECK_STR_EQ_NO_RET(KeptText("quickcreate.maybe_created", "popup").c_str(), "");

        // Asked for while the caret is in the description: the box shows the new text, not the one typed before.
        OpenQuickCreateForTest(ctx, "");
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyChars("Typed body");
        ctx->Yield(2);
        g_ui.quickCreateArgDescription = "Asked for body";
        g_ui.quickCreateOpenLatch = true;
        ctx->Yield(4);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDescBuf.data(), "Asked for body");
        g_ui.showQuickCreateIssue = false;
        eraseKept();
        ctx->Yield(2);
    };
}

// Points the session at the Jira site `domain` and waits until the focused pane is that site's and its sync has ended.
bool ShowSite(ImGuiTestContext* ctx, AppController& app, const std::string& domain) {
    const std::string before = app.FocusedCacheBackendKey();
    g_ui.cfg.Domain = domain;
    app.SyncWithBackend(&g_ui.cfg);
    ctx->Yield(10);
    return YieldUntil(ctx, [&] { return app.FocusedCacheBackendKey() != before && !app.IsSyncPendingOrActive(); }, 900);
}

// The pane shows another tracker when a create ends. The next issue goes to that one: it starts on its project and its
// people, but a project picked meanwhile stays, and so does the site of a description typed meanwhile.
void RegisterQuickCreateAfterSiteSwitch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "CreateAnother_NextIssueFollowsThePaneToAnotherSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        const AllFieldsRow fields(/*createAnother=*/true);
        AppController& app = row.App();
        const std::string firstDomain = g_ui.cfg.Domain;

        // Sent for real, so the window knows where it went and with which project.
        const std::size_t before = row.Fake().CreateIssueCallCount();
        g_ui.quickCreateArgProject = "OLD";
        g_ui.quickCreateArgIssueType = "Task";
        g_ui.quickCreateArgSummary = "Sent on the first site";
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch && GImGui->ActiveId != 0; }, 60));
        ctx->Yield(3); // ImGui gives a field its Enter key a frame after the caret
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        IM_CHECK_EQ_NO_RET(row.Fake().CreateIssueCallCount(), before + 1);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "OLD"); // same site: the project is kept
        // The fixture names no site: the issue takes the first one set up as its own.
        IM_CHECK_NO_RET(ShowSite(ctx, app, "quick-create-first-site.example.atlassian.net"));
        const std::string firstSite = app.FocusedCacheBackendKey();
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "OLD");

        // Typed and picked before the create ends, then the pane shows the other site.
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("Typed early");
        ctx->Yield(2);
        const char* const siteOfText = "quickcreate.mention_site";
        IM_CHECK_STR_EQ_NO_RET(KeptText(siteOfText, "popup").c_str(), firstSite.c_str());
        g_ui.quickCreateDraft.ProjectKey = "PICKED";
        const bool switched = ShowSite(ctx, app, "quick-create-other-site.example.atlassian.net");
        IM_CHECK_NO_RET(switched);
        const std::string secondSite = app.FocusedCacheBackendKey();
        LandQuickCreateWhileTyping(ctx, "", CreatedResult());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDescBuf.data(), "Typed early");
        IM_CHECK_STR_EQ_NO_RET(KeptText(siteOfText, "popup").c_str(), firstSite.c_str());

        // Nothing typed and the project as it was sent: both start over for the site shown now.
        g_ui.quickCreateDraft.ProjectKey = "OLD";
        g_ui.quickCreateDescUserEdited = false; // as text the engine put there
        LandQuickCreateWhileTyping(ctx, "", CreatedResult());
        const std::string ownProject = app.BuildDraftFromLastTicket(g_ui.cfg).ProjectKey;
        IM_CHECK_NO_RET(ownProject != "OLD");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), ownProject.c_str());
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("For the second site");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptText(siteOfText, "popup").c_str(), secondSite.c_str());

        ImGui::ClearActiveID();
        g_ui.showQuickCreateIssue = false;
        for (const char* surface : {"quickcreate.summary", "quickcreate.description", siteOfText}) {
            smatchet::drafts::Erase(surface, "popup");
        }
        IM_CHECK_NO_RET(ShowSite(ctx, app, firstDomain));
    };
}

// #42: a labels field offers the tracker's own list, but not the focused tracker's list to a pane of another tracker.
void RegisterLabelsOfAnotherTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Labels_AnotherTrackersListIsNotOffered");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetLabelList({"Only-On-Tracker"}, /*perProject=*/true);
        TrackerField labels;
        labels.Id = "labels";
        TrackerFieldOption fromCatalog; // Linear and Plane list their labels as the field's options
        fromCatalog.Value = "From-Catalog";
        TrackerFieldOption withComma; // would be stored as two labels, so it is left out
        withComma.Value = "a,b";
        labels.AllowedValueOptions = {fromCatalog, withComma};
        const auto offered = [&row, &labels](const std::string& backendKey) {
            const TrackerLabelsEditor::LabelOffer all =
                TrackerLabelsEditor::LabelSuggestions(row.App(), {labels, nullptr, {"OFF"}, "typed", backendKey});
            return JoinStrings(all.Labels, ",");
        };
        const std::string focused = row.App().FocusedCacheBackendKey();
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return offered(focused) == "From-Catalog,Only-On-Tracker,typed"; }, 600));
        IM_CHECK_STR_EQ_NO_RET(offered("Jira@uitest-other.invalid").c_str(), "From-Catalog,typed");
        IM_CHECK_STR_EQ_NO_RET(offered(focused).c_str(), "From-Catalog,Only-On-Tracker,typed");
    };
}

bool s_drawLabelsCue = false;
std::string s_labelsCueText; // what the open list showed, as text

// #42: when the tracker's labels could not be fetched, the open list says that they are missing.
void RegisterLabelsFetchFailureShown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Labels_FailedFetchIsShown");
    t->GuiFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!s_drawLabelsCue || app == nullptr) {
            return;
        }
        if (ImGui::Begin("SmatchetTest::LabelsCue", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            if (!ImGui::IsPopupOpen("labels_cue")) {
                ImGui::OpenPopup("labels_cue");
            }
            if (ImGui::BeginPopup("labels_cue")) {
                TrackerField labels;
                labels.Id = "labels";
                std::vector<std::string> updated;
                ImGui::LogToBuffer();
                TrackerLabelsEditor::DrawLabelsList(
                    {},
                    TrackerLabelsEditor::LabelSuggestions(
                        *app, {labels, nullptr, {"NOLIST"}, "", app->FocusedCacheBackendKey()}),
                    "uitest-labels-cue", updated);
                s_labelsCueText = GImGui->LogBuffer.c_str();
                ImGui::LogFinish();
                ImGui::EndPopup();
            }
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        row.Fake().SetLabelList({}, /*perProject=*/true);
        row.Fake().SetLabelListError("no route to the labels");
        s_drawLabelsCue = true;
        const std::string missing = DataFreshnessCue::CueText(smatchet::offline::DataFreshness::UnavailableNoCache);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [&missing] { return s_labelsCueText.find(missing) != std::string::npos; }, 600));
        IM_CHECK_STR_EQ_NO_RET(row.App().TrackerLabelsForProject("NOLIST").lastError.c_str(), "no route to the labels");
        s_drawLabelsCue = false;
        row.Fake().SetLabelList({}, /*perProject=*/true);
        ctx->Yield(2);
    };
}

} // namespace

extern "C" void SmatchetRegisterAttachmentDraftRowTests(ImGuiTestEngine* engine) {
    RegisterLabelsOfAnotherTracker(engine);
    RegisterLabelsFetchFailureShown(engine);
    RegisterBannerNamesKeyAndFile(engine);
    RegisterBannerNamesRefusedStatus(engine);
    RegisterBannerCleanCreate(engine);
    RegisterChipRemove(engine);
    RegisterCancelAsksWithFiles(engine);
    RegisterDropAddsChip(engine);
    RegisterDropUnsupported(engine);
    RegisterPasteImageAndText(engine);
    RegisterEscAsksWithFiles(engine);
    RegisterSendWaitsForPreparingFile(engine);
    RegisterLetGoFileNeverLands(engine);
    RegisterRefusedFileShowsFailedChip(engine);
    RegisterChipLabelCut(engine);
    RegisterPasteShiftInsertRepeatAndSending(engine);
    RegisterDropWhileSending(engine);
    RegisterQueueOfflineWaitsForPreparingFile(engine);
    RegisterPasteUnsupported(engine);
    RegisterDiscardAsksWhilePreparing(engine);
    RegisterRemoveAndDiscardDeleteTheCopy(engine);
    RegisterQueueOfflineKeepsTheAccount(engine);
    RegisterQueueOfflineDoesNotWaitForTheDatabase(engine);
    RegisterQueueOfflineSaysWhyItFailed(engine);
    RegisterQueueOfflineFailureNamesTheSite(engine);
    RegisterSendAgainDeletesTheCopy(engine);
    RegisterClearAllWhilePreparing(engine);
    RegisterPickerAddsChip(engine);
    RegisterContextMenuPicker(engine);
    RegisterDropZoneIsTheVisibleRow(engine);
    RegisterDropZoneIsTheWholeRowHeight(engine);
    RegisterLongTextIsNotCut(engine);
    RegisterLabelsList(engine);
    RegisterCreateAnother(engine);
    RegisterCreateAnotherQueued(engine);
    RegisterQuickCreateAnother(engine);
    RegisterCreateAnotherKeptDraft(engine);
    RegisterCreateAnotherClosedEarly(engine);
    RegisterCreateAnotherClosedSentText(engine);
    RegisterCreateAnotherUnkeptRow(engine);
    RegisterCreateAnotherCaret(engine);
    RegisterQuickCreateAnotherTypedEarly(engine);
    RegisterQuickCreateFailedClosed(engine);
    RegisterQuickCreateWaitingOpen(engine);
    RegisterQuickCreateAfterSiteSwitch(engine);
}
