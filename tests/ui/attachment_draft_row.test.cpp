// Bucket-E (ImGui Test Engine) for the new-issue draft row's attachments — plan input-ux-w3-attachments-drop-paste
// § Verification (S7a). The banner after a create whose files did not all upload, the chip strip, and the Cancel
// question once files are attached. The cases need the offline-first fixture backend (the script sets it): they fail
// when the fixture is asked for and its backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is
// unset.
//
// Run: bash scripts/dev/test-ui-attachment-draft-row.sh (UI_TEST_FILTER=AttachmentDraftRow).

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DraftStore.h"
#include "FakeTrackerClient.h"
#include "IssueDraft.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

extern UiDrawSession g_ui;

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

void DrawRowHost(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (!s_drawRowHost || app == nullptr) {
        return;
    }
    std::vector<TicketGridColumn> cols(2);
    cols[0].ColumnKind = TicketGridColumn::Kind::Id;
    cols[0].FieldId = "id";
    cols[1].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[1].FieldId = "summary";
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
        // Today the row offers the attachment buttons whatever the tracker takes.
        ctx->SetRef(kRowHost);
        IM_CHECK_NO_RET(ctx->ItemExists("**/Add attachment..."));
        IM_CHECK_NO_RET(ctx->ItemExists("**/Clear all##clratt"));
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

} // namespace

extern "C" void SmatchetRegisterAttachmentDraftRowTests(ImGuiTestEngine* engine) {
    RegisterBannerNamesKeyAndFile(engine);
    RegisterBannerCleanCreate(engine);
    RegisterChipRemove(engine);
    RegisterCancelAsksWithFiles(engine);
}
