// Bucket-E (ImGui Test Engine) for the new-issue draft row's attachments — plan input-ux-w3-attachments-drop-paste
// § Verification (S7a). The banner after a create whose files did not all upload, the chip strip, the Cancel
// question once files are attached, a drop on the row, a paste in a row field, and a tracker without attachments. The
// cases need the offline-first fixture backend (the script sets it): they fail when the fixture is asked for and its
// backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is unset.
//
// Run: bash scripts/dev/test-ui-attachment-draft-row.sh (UI_TEST_FILTER=AttachmentDraftRow).

#include "AppController.h"
#include "AttachmentStagingPure.h"
#include "ClipboardAttachmentSource.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DraftStore.h"
#include "FakeTrackerClient.h"
#include "GridContextDepsAdapter.h"
#include "IssueDraft.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Ui/SmatchetAttachmentChips.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetToast.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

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
        IM_CHECK_NO_RET(YieldUntil(ctx, [&toasts] { return !toasts.History().empty(); }, 30));
        if (!toasts.History().empty()) {
            IM_CHECK_NO_RET(toasts.History().back().Message.find("does not accept attachments") != std::string::npos);
        }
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
            IM_CHECK_NO_RET(YieldUntil(ctx, [&toasts] { return !toasts.History().empty(); }, 30));
            if (!toasts.History().empty()) {
                IM_CHECK_NO_RET(toasts.History().back().Message.find("wait until the send finishes") !=
                                std::string::npos);
            }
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
        IM_CHECK_NO_RET(YieldUntil(ctx, [&toasts] { return !toasts.History().empty(); }, 30));
        if (!toasts.History().empty()) {
            IM_CHECK_NO_RET(toasts.History().back().Message.find("wait until the send finishes") != std::string::npos);
        }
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
            IM_CHECK_NO_RET(YieldUntil(ctx, [&toasts] { return !toasts.History().empty(); }, 30));
            if (!toasts.History().empty()) {
                IM_CHECK_NO_RET(toasts.History().back().Message.find("does not accept attachments") !=
                                std::string::npos);
            }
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
void FailRowCreate(AppController& app, const std::string& stagedId) {
    IssueCreateResult failed;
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
                const std::size_t before = row.Fake().CreateIssueCalls().size();
                ctx->SetRef(kRowHost);
                ctx->ItemClick("**/Create");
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

std::string SentText(RowFixture& row, const char* fieldId) {
    const auto& sent = row.Fake().LastCreateFieldValues();
    const auto it = sent.find(fieldId);
    return it == sent.end() ? std::string() : it->second;
}

void PasteText(ImGuiTestContext* ctx, const std::string& text) {
    ImGui::SetClipboardText(text.c_str());
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
    ctx->Yield(2);
}

// How the row's text fields work today: a text over 511 bytes is cut without a word (#3259), and the labels field is a
// plain text box.
void RegisterRowTextFieldsToday(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentDraftRow", "Fields_CutAt511AndPlainLabels");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RowFixture row(ctx);
        if (!row.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        ClearRow(row.App());
        s_rowHostMoreFields = true;
        if (OpenRow(ctx, "")) {
            PasteText(ctx, std::string(900, 's'));
            ctx->KeyPress(ImGuiKey_Tab); // summary -> environment
            PasteText(ctx, std::string(1500, 'e'));
            ctx->KeyPress(ImGuiKey_Tab); // environment -> labels
            ctx->KeyChars("typed-by-hand");
            ctx->Yield(2);
            IM_CHECK_NO_RET(CreateWithCtrlEnter(ctx));
            IM_CHECK_EQ_NO_RET(SentText(row, "summary").size(), 511u);
            IM_CHECK_EQ_NO_RET(SentText(row, "environment").size(), 511u);
            IM_CHECK_STR_EQ_NO_RET(SentText(row, "labels").c_str(), "typed-by-hand");
        }
        s_rowHostMoreFields = false;
        CloseRow(ctx, row.App());
    };
}

} // namespace

extern "C" void SmatchetRegisterAttachmentDraftRowTests(ImGuiTestEngine* engine) {
    RegisterRowTextFieldsToday(engine);
    RegisterBannerNamesKeyAndFile(engine);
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
    RegisterSendAgainDeletesTheCopy(engine);
    RegisterClearAllWhilePreparing(engine);
    RegisterPickerAddsChip(engine);
    RegisterContextMenuPicker(engine);
    RegisterDropZoneIsTheVisibleRow(engine);
    RegisterDropZoneIsTheWholeRowHeight(engine);
}
