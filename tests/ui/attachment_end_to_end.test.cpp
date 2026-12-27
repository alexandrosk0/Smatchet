// Bucket-E (ImGui Test Engine) for what the attachment surfaces share — plan input-ux-w3-attachments-drop-paste
// § Verification (S8): the outline while a file is held over a zone, a drop under a dialog, a chip removed with the
// keyboard, the window's own WM_DROPFILES path, and files queued offline that are uploaded once after reconnecting. The
// per-surface cases are in attachment_draft_row.test.cpp and attachment_comments.test.cpp.
//
// The cases need the offline-first fixture backend (the script sets it): they fail when the fixture is asked for and
// its backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is unset.
//
// Run: bash scripts/dev/test-ui-attachment-end-to-end.sh (UI_TEST_FILTER=AttachmentEndToEnd).

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "IssueDraft.h"
#include "PendingActionTypes.h"
#include "SmatchetCommentsModalUi.h"
#include "ToastHistoryTestHelpers.h"
#include "Types/ConnectivityTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUiSession.h"
#include "UiTestWriteScope.h"
#include "Win32FileDropTarget.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shlobj.h>
#endif

namespace {

constexpr const char* kIssue = "OFF-1";
constexpr const char* kGridHost = "Smatchet - Active Project";
constexpr const char* kRowCreate = "**/newissue_draft_id/Create";

// Stops at the first true: a predicate may have a one-time effect (PollStaged hands its events out once).
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 600) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// Empties the new-issue row and its kept draft.
void ClearRow(AppController& app) {
    ImGui::ClearActiveID();
    g_ui.newIssueDraftActive = false;
    g_ui.newIssueDraft = IssueDraft{};
    g_ui.newIssueDraftEditBufs.clear();
    ForgetNewIssueRowDraft();
    smatchet::drafts::Erase("newissue.row", NewIssueRowDraftScope(app));
}

void CloseComments(ImGuiTestContext* ctx);

// The fixture backend online, attachments on, a writable profile and nothing left by an earlier case. Puts all of it
// back, and closes what the case opened, when the case ends.
class SharedFixture {
  public:
    explicit SharedFixture(ImGuiTestContext* ctx) : ctx_(ctx), app_(SmatchetActiveUiTestAppController()) {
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
        attachmentsBefore_ = fake_->SupportsAttachments();
        fake_->SetSupportsAttachments(true);
        smatchet::drafts::ResetForTests();
        ClearRow(*app_);
        g_ui.showPlanDocViewer = false;
        online_ = WaitForConnectivity(TrackerConnectivityState::AuthenticatedReachable);
        IM_CHECK_NO_RET(online_);
    }
    ~SharedFixture() {
        if (fake_ == nullptr) {
            return;
        }
        smatchet::ui::PostFileDragLeave();
        CloseComments(ctx_);
        ClearRow(*app_);
        if (!g_ui.gridPanes.empty()) {
            SpreadsheetState& gs = g_ui.gridPanes.front().gridState;
            gs.ClearActiveCell();
            gs.ClearEditing();
            gs.ClearKeyEdit();
        }
        g_ui.showPlanDocViewer = false;
        SmatchetToastManager::Instance().DismissAllLive();
        fake_->SetSupportsAttachments(attachmentsBefore_);
        ctx_->Yield(2);
    }
    SharedFixture(const SharedFixture&) = delete;
    SharedFixture& operator=(const SharedFixture&) = delete;

    bool Ready() const { return fake_ != nullptr && online_; }
    AppController& App() { return *app_; }
    smatchet_tests::FakeTrackerClient& Fake() { return *fake_; }
    // Probes until the app reports `want`.
    bool WaitForConnectivity(TrackerConnectivityState want) {
        return YieldUntil(ctx_, [this, want] {
            const bool there = app_->GetLastTrackerConnectivityState() == want;
            if (!there) {
                app_->RequestTrackerProbeNow();
            }
            return there;
        });
    }

  private:
    ImGuiTestContext* ctx_;
    AppController* app_;
    std::shared_ptr<ITrackerBackend> backend_;
    smatchet_tests::FakeTrackerClient* fake_ = nullptr;
    bool attachmentsBefore_ = true;
    bool online_ = false;
    smatchet_tests::ScopedFakeNetworkReset networkReset_;
    BucketE::UiTestWriteScope writable_; // the fresh profile is read-only: no draft row, no post box, no queue
};

// A five-byte file under the OS temp folder, named uniquely per run, removed when the case ends.
class TempFile {
  public:
    explicit TempFile(const char* stem) {
        std::error_code ec;
        const ghc::filesystem::path dir = ghc::filesystem::temp_directory_path(ec);
        std::random_device rd;
        path_ = dir / ("smatchet_uitest_e2e_" + std::to_string(rd()) + "_" + stem);
        ghc::filesystem::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out << "hello";
        out.close();
        IM_CHECK_NO_RET(!ec && ghc::filesystem::exists(path_, ec));
    }
    ~TempFile() {
        std::error_code ec;
        ghc::filesystem::remove(path_, ec);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    std::string Utf8() const { return path_.u8string(); }
    std::wstring Wide() const { return path_.wstring(); }

  private:
    ghc::filesystem::path path_;
};

// The topmost open popup when it is a modal, else null.
ImGuiWindow* TopModal() {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.Size == 0) {
        return nullptr;
    }
    ImGuiWindow* top = g.OpenPopupStack.back().Window;
    return (top != nullptr && (top->Flags & ImGuiWindowFlags_Modal) != 0) ? top : nullptr;
}

void CloseComments(ImGuiTestContext* ctx) {
    for (int i = 0; i < 6 && GetFieldViewerSnapshotForTests().Active; ++i) {
        ImGuiWindow* top = TopModal();
        bool answered = false;
        if (top != nullptr) {
            ctx->SetRef(top->ID);
            answered = ctx->ItemExists("Discard comment");
        }
        if (answered) {
            ctx->ItemClick("Discard comment");
        } else {
            ctx->KeyPress(ImGuiKey_Escape);
        }
        ctx->Yield(3);
    }
    IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
}

// Opens the comments window with the caret in the post box. `at` is a point on the thread, above the box.
bool OpenComments(ImGuiTestContext* ctx, AppController& app, ImVec2& at) {
    OpenCommentsModal(app, kIssue, std::string(), CommentsOpenFocus::Composer);
    IM_CHECK_RETV(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }), false);
    const ImGuiWindow* window = TopModal();
    IM_CHECK_RETV(window != nullptr, false);
    at = ImVec2(window->Pos.x + window->Size.x * 0.5f, window->Pos.y + window->Size.y * 0.3f);
    return true;
}

// Opens the new-issue row in the grid with the caret in Summary. `at` is the middle of its Create button.
bool OpenRow(ImGuiTestContext* ctx, ImVec2& at) {
    g_ui.newIssueDraft.ProjectKey = "OFF";
    g_ui.newIssueDraft.IssueTypeName = "Task";
    g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
    g_ui.newIssueDraftActive = true;
    g_ui.newIssueScrollDraftRowIntoViewPending = true;
    ctx->SetRef(kGridHost);
    const bool shown = YieldUntil(ctx, [ctx] {
        g_ui.requestActiveProjectFocus = true;
        return ctx->ItemExists(kRowCreate);
    });
    g_ui.requestActiveProjectFocus = false;
    IM_CHECK_RETV(shown, false);
    g_ui.newIssueFocusSummaryPending = true;
    IM_CHECK_RETV(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }), false);
    ctx->Yield(2);
    const ImGuiTestItemInfo info = ctx->ItemInfo(kRowCreate, ImGuiTestOpFlags_NoError);
    IM_CHECK_RETV(info.ID != 0, false);
    at = info.RectFull.GetCenter();
    return true;
}

bool CommentHasOneFile() {
    const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
    return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
}

bool RowHasOneFile() { return g_ui.newIssueDraft.StagedAttachments.size() == 1; }

// Vertices in the drop-target colour that the last frame drew in the window at the front or, `inModal` false, in the
// grid. Nothing else uses the colour while no ImGui drag is running.
int OutlineVertices(bool inModal) {
    const ImGuiWindow* root = inModal ? TopModal() : ImGui::FindWindowByName(kGridHost);
    if (root == nullptr) {
        return -1;
    }
    const ImU32 colour = ImGui::GetColorU32(ImGuiCol_DragDropTarget);
    int count = 0;
    for (const ImGuiWindow* window : GImGui->Windows) {
        if (window->RootWindow != root->RootWindow || !window->WasActive) {
            continue;
        }
        for (const ImDrawVert& vertex : window->DrawList->VtxBuffer) {
            count += vertex.col == colour ? 1 : 0;
        }
    }
    return count;
}

// A file held over a zone outlines it; moving off it, leaving the window and dropping each take the outline away.
void CheckOutline(ImGuiTestContext* ctx, bool inModal, const ImVec2& at) {
    ctx->Yield(2);
    IM_CHECK_EQ_NO_RET(OutlineVertices(inModal), 0);
    smatchet::ui::PostFileDragOver(at.x, at.y);
    ctx->Yield(2);
    IM_CHECK_GT_NO_RET(OutlineVertices(inModal), 0);
    smatchet::ui::PostFileDragOver(-50.0f, -50.0f);
    ctx->Yield(2);
    IM_CHECK_EQ_NO_RET(OutlineVertices(inModal), 0);
    smatchet::ui::PostFileDragOver(at.x, at.y);
    ctx->Yield(2);
    IM_CHECK_GT_NO_RET(OutlineVertices(inModal), 0);
    smatchet::ui::PostFileDragLeave();
    ctx->Yield(2);
    IM_CHECK_EQ_NO_RET(OutlineVertices(inModal), 0);
}

void RegisterHoverOutlinesRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Hover_OutlinesTheNewIssueRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        ImVec2 at;
        if (fx.Ready() && OpenRow(ctx, at)) {
            CheckOutline(ctx, false, at);
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty()); // a hover attaches nothing
        }
    };
}

// Over the comments window only that window is outlined, although the new-issue row is open under the same point's
// grid.
void RegisterHoverOutlinesComments(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Hover_OutlinesTheCommentsWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        ImVec2 rowAt;
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, rowAt) || !OpenComments(ctx, fx.App(), at)) {
            return;
        }
        CheckOutline(ctx, true, at);
        smatchet::ui::PostFileDragOver(rowAt.x, rowAt.y);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(OutlineVertices(false), 0); // the row is behind the dialog
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
    };
}

// While a dialog is open, a file dropped on the new-issue row behind it is not attached to the row. The same drop is
// taken once the dialog is closed.
void RegisterDropUnderModal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Drop_UnderADialogIsNotTheRows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("behind.txt");
        ImVec2 rowAt;
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, rowAt) || !OpenComments(ctx, fx.App(), at)) {
            return;
        }
        // The dialog may cover the row or leave it visible: the file is then the comment's or nobody's, never the
        // row's.
        const bool covered = TopModal()->Rect().Contains(rowAt);
        ctx->Yield(5); // a toast on its way from the setup lands before the history is cleared
        SmatchetToastManager::Instance().ClearHistory();
        smatchet::ui::PostFileDrop({dropped.Utf8()}, rowAt.x, rowAt.y);
        IM_CHECK_NO_RET(YieldUntil(ctx, [covered] {
            return covered ? CommentHasOneFile() : toast_ui_test::FindToast("File not opened") != nullptr;
        }));
        ctx->Yield(30); // longer than staging this file takes
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        CloseComments(ctx);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        smatchet::ui::PostFileDrop({dropped.Utf8()}, rowAt.x, rowAt.y);
        IM_CHECK_NO_RET(YieldUntil(ctx, RowHasOneFile));
    };
}

// Presses `tab` until the keyboard is on a chip's remove button (the only items in the strip). The strip may start
// scrolled out of view, so it is recognised by its window, not looked up.
bool TabToChip(ImGuiTestContext* ctx, ImGuiKeyChord tab, const char* strip) {
    const auto onChip = [strip] {
        const ImGuiWindow* window = GImGui->NavWindow;
        return window != nullptr && GImGui->NavId != 0 && std::strstr(window->Name, strip) != nullptr;
    };
    for (int i = 0; i < 60 && !onChip(); ++i) {
        ctx->KeyPress(tab);
        ctx->Yield(2);
    }
    return onChip();
}

SpreadsheetState& Grid() { return g_ui.gridPanes.front().gridState; }

// Whether a cell has an editor or a list open, or is about to.
bool CellEditOpen() {
    const SpreadsheetState& gs = Grid();
    return !gs.EditingId.empty() || !gs.EditArmedKey.empty() || gs.KeyEditKind != GridEditStart::None;
}

// Moves the active cell to the first row's `fieldId` with the arrow keys. Does not touch the mouse.
bool ArrowToCell(ImGuiTestContext* ctx, const char* fieldId) {
    const std::string wanted = std::string("field:") + fieldId;
    const std::vector<std::string>& columns = g_ui.gridPanes.front().lastDrawnColumnKeys;
    const auto column = std::find(columns.begin(), columns.end(), wanted);
    IM_CHECK_RETV(column != columns.end(), false);
    const int col = static_cast<int>(column - columns.begin());
    ctx->KeyPress(ImGuiKey_DownArrow);
    ctx->Yield(2);
    for (int i = 0; i < 40 && Grid().ActiveCol != col; ++i) {
        ctx->KeyPress(Grid().ActiveCol < col ? ImGuiKey_RightArrow : ImGuiKey_LeftArrow);
        ctx->Yield(2);
    }
    IM_CHECK_RETV(Grid().ActiveCol == col, false);
    return true;
}

bool PutCaretInSummary(ImGuiTestContext* ctx) {
    g_ui.newIssueFocusSummaryPending = true;
    const bool there = YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; });
    ctx->Yield(2);
    return there;
}

// Drops a file on the row at `at` and tabs back from Summary to its chip.
bool RowChipWithKeyboard(ImGuiTestContext* ctx, const TempFile& file, const ImVec2& at) {
    IM_CHECK_RETV(PutCaretInSummary(ctx), false);
    smatchet::ui::PostFileDrop({file.Utf8()}, at.x, at.y);
    IM_CHECK_RETV(YieldUntil(ctx, RowHasOneFile), false);
    ctx->Yield(2);
    IM_CHECK_RETV(TabToChip(ctx, ImGuiMod_Shift | ImGuiKey_Tab, "##newissueattstrip"), false);
    return true;
}

// Enter, keypad Enter and Space each remove the chip the keyboard is on, and none of them reaches the active cell. A
// Space still held after that types nothing into the cell either, and Delete on a chip leaves the cell alone.
void RegisterRowChipByKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_RemovesARowChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("row.txt");
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at)) {
            return;
        }
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space}) {
            // An active cell that could be edited, so a key the grid also took would show.
            if (!RowChipWithKeyboard(ctx, dropped, at) || !ArrowToCell(ctx, "summary")) {
                return;
            }
            g_ui.newIssueDraft.StagedAttachments.clear();
            if (!RowChipWithKeyboard(ctx, dropped, at)) {
                return;
            }
            SmatchetToastManager::Instance().ClearHistory();
            ctx->KeyPress(ImGuiKey_Delete); // on the summary cell this would say that it cannot be emptied
            ctx->Yield(3);
            IM_CHECK_NO_RET(toast_ui_test::FindToast("Clear cells") == nullptr);
            ctx->KeyDown(key);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
            if (key == ImGuiKey_Space) {
                ctx->KeyChars(" "); // the held key's repeat
                ctx->Yield(3);
            }
            IM_CHECK_NO_RET(!CellEditOpen());
            ctx->KeyUp(key);
            ctx->Yield(3);
            IM_CHECK_NO_RET(!CellEditOpen());
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive); // the key pressed the chip, not Create
            IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        }
    };
}

// From a chip an arrow key goes back to the cells: Enter then edits the active cell and the chip stays.
void RegisterArrowGivesEnterBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_ArrowGivesEnterBackToTheCells");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("row.txt");
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at) || !RowChipWithKeyboard(ctx, dropped, at) ||
            !ArrowToCell(ctx, "summary")) {
            return;
        }
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(!Grid().EditingId.empty());
        IM_CHECK_NO_RET(RowHasOneFile());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!CellEditOpen());
    };
}

// Tabs back from Summary to the row's Create button, with a draft that would be submitted.
bool TabToCreate(ImGuiTestContext* ctx) {
    g_ui.newIssueDraft.FieldValues["summary"] = "must not be created";
    ctx->SetRef(kGridHost);
    const ImGuiID create = ctx->ItemInfo(kRowCreate, ImGuiTestOpFlags_NoError).ID;
    IM_CHECK_RETV(create != 0 && PutCaretInSummary(ctx), false);
    for (int i = 0; i < 60 && GImGui->NavId != create; ++i) {
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Tab);
        ctx->Yield(2);
    }
    IM_CHECK_RETV(GImGui->NavId == create && GImGui->NavCursorVisible, false);
    return true;
}

// Tab to Create, arrow to a cell, open its list and close it by keyboard: ImGui puts its cursor back on Create, but the
// next Enter is still the cell's and creates nothing.
void RegisterEnterAfterAPopup(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_EnterAfterACellListCreatesNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at) || !TabToCreate(ctx) || !ArrowToCell(ctx, "status")) {
            return;
        }
        const ImGuiID create = GImGui->NavId; // an arrow only hid the cursor
        const std::size_t createsBefore = fx.Fake().CreateIssueCallCount();
        const auto listOpen = [] { return !Grid().EditArmedKey.empty(); };
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, listOpen, 30));
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [listOpen] { return !listOpen(); }, 30));
        ImGui::SetNavCursorVisible(true); // what moving through a list or a date picker leaves
        ctx->Yield(3);
        IM_CHECK_NO_RET(GImGui->NavId == create); // the danger: ImGui is on Create again
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, listOpen, 30));
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [listOpen] { return !listOpen(); }, 30));
        ImGui::SetNavCursorVisible(true);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!GImGui->NavCursorVisible); // no ring on Create while Enter is the cell's
        ctx->Yield(30);
        IM_CHECK_EQ_NO_RET(fx.Fake().CreateIssueCallCount(), createsBefore);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
    };
}

// After an arrow, ImGui's first Tab shows the cursor on the control the user had left: that control takes Enter again.
void RegisterTabBackToTheControl(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_TabBackToAChipPressesItAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("row.txt");
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at) || !RowChipWithKeyboard(ctx, dropped, at)) {
            return;
        }
        const ImGuiID chip = GImGui->NavId;
        if (!ArrowToCell(ctx, "summary")) {
            return;
        }
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GImGui->NavId == chip && GImGui->NavCursorVisible);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
        IM_CHECK_NO_RET(!CellEditOpen());
    };
}

// The caret reaches Summary while the modifier of the key that sent it there is still held (Ctrl+N, Shift+Tab), and
// what is typed next goes there, not into the active cell.
void RegisterCaretWithModifierHeld(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_CaretLandsWithAModifierHeld");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at)) {
            return;
        }
        const ImGuiID summary = GImGui->ActiveId;
        if (!TabToCreate(ctx) || !ArrowToCell(ctx, "summary")) {
            return;
        }
        ctx->KeyDown(ImGuiMod_Ctrl);
        ctx->Yield(2);
        g_ui.newIssueFocusSummaryPending = true;
        ctx->Yield(8);
        IM_CHECK_NO_RET(GImGui->ActiveId == summary);
        ctx->KeyUp(ImGuiMod_Ctrl);
        ctx->Yield(2);
        ctx->KeyChars("x");
        ctx->Yield(3);
        IM_CHECK_NO_RET(!CellEditOpen());
        IM_CHECK_NO_RET(GImGui->ActiveId == summary);

        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GImGui->ActiveId != summary);
        ctx->KeyDown(ImGuiMod_Shift);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(8);
        IM_CHECK_NO_RET(GImGui->ActiveId == summary);
        ctx->KeyUp(ImGuiMod_Shift);
        ctx->Yield(2);
        ctx->KeyChars("y");
        ctx->Yield(3);
        IM_CHECK_NO_RET(!CellEditOpen());
        IM_CHECK_NO_RET(GImGui->ActiveId == summary);
    };
}

// With Ctrl or Shift held, Enter and Space do not press the row's focused control, whether the modifier came first or
// in the same frame; Ctrl+Space still selects the column. A plain Enter then does press it.
void RegisterChordsPressNothing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_ChordsDoNotPressARowControl");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("row.txt");
        ImVec2 at;
        if (!fx.Ready() || !OpenRow(ctx, at) || !RowChipWithKeyboard(ctx, dropped, at) ||
            !ArrowToCell(ctx, "summary")) {
            return;
        }
        g_ui.newIssueDraft.StagedAttachments.clear();
        if (!RowChipWithKeyboard(ctx, dropped, at)) {
            return;
        }
        const ImGuiID chip = GImGui->NavId;
        for (const ImGuiKey mod : {ImGuiMod_Ctrl, ImGuiMod_Shift}) {
            for (const ImGuiKey key : {ImGuiKey_Space, ImGuiKey_Enter, ImGuiKey_KeypadEnter}) {
                for (const bool modFirst : {false, true}) {
                    Grid().RectSel.ClearAll();
                    if (modFirst) {
                        ctx->KeyDown(mod);
                        ctx->Yield(2);
                        ctx->KeyPress(key);
                        ctx->KeyUp(mod);
                    } else {
                        ctx->KeyPress(mod | key);
                    }
                    ctx->Yield(4);
                    IM_CHECK_NO_RET(RowHasOneFile());
                    IM_CHECK_NO_RET(GImGui->NavId == chip);
                    if (mod == ImGuiMod_Ctrl && key == ImGuiKey_Space) {
                        IM_CHECK_NO_RET(Grid().RectSel.HasAnySelection());
                    }
                }
            }
        }
        Grid().RectSel.ClearAll();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments.empty());
    };
}

void RegisterCommentChipByKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Keyboard_RemovesACommentChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("comment.txt");
        ImVec2 at;
        if (!fx.Ready() || !OpenComments(ctx, fx.App(), at)) {
            return;
        }
        smatchet::ui::PostFileDrop({dropped.Utf8()}, at.x, at.y);
        IM_CHECK_NO_RET(YieldUntil(ctx, CommentHasOneFile));
        ctx->Yield(2);
        IM_CHECK_NO_RET(TabToChip(ctx, ImGuiKey_Tab, "##CommentChips"));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
    };
}

#if defined(_WIN32)

// Whether the drop-files case wants the OLE drop target off the window. Its TestFunc runs on the test engine's own
// thread, and a drop target can only be removed and installed on the window's: DropFilesGui does that, once a frame.
bool s_wantOleOff = false;
bool s_oleTakenOff = false;

void DropFilesGui(ImGuiTestContext* ctx) {
    void* window = ImGui::GetMainViewport()->PlatformHandleRaw;
    if (s_wantOleOff && !s_oleTakenOff && smatchet::FileDropTargetActive()) {
        smatchet::RemoveFileDropTarget(window);
        s_oleTakenOff = !smatchet::FileDropTargetActive();
    } else if (!s_wantOleOff && s_oleTakenOff) {
        smatchet::FileDropTargetSink sink; // the standalone host's
        sink.Drop = smatchet::ui::PostFileDrop;
        sink.Over = smatchet::ui::PostFileDragOver;
        sink.Leave = smatchet::ui::PostFileDragLeave;
        sink.Text = smatchet::ui::PostLinkTextDrop;
        sink.TextBlocked = [] { return !smatchet::ui::LinkTextDropAcceptable() || smatchet::ui::LinkTextPending(); };
        s_oleTakenOff = false;
        if (!smatchet::InstallFileDropTarget(window, std::move(sink))) {
            ctx->LogError("the OLE drop target could not be put back");
            IM_CHECK_NO_RET(smatchet::FileDropTargetActive());
        }
    }
}

// WM_DROPFILES is the live path (what an elevated process has) until the case ends.
class WithoutOleTarget {
  public:
    explicit WithoutOleTarget(ImGuiTestContext* ctx) : ctx_(ctx) {
        s_wantOleOff = true;
        ctx_->Yield(2);
        IM_CHECK_NO_RET(!smatchet::FileDropTargetActive());
    }
    ~WithoutOleTarget() {
        s_wantOleOff = false;
        ctx_->Yield(2);
    }
    WithoutOleTarget(const WithoutOleTarget&) = delete;
    WithoutOleTarget& operator=(const WithoutOleTarget&) = delete;

  private:
    ImGuiTestContext* ctx_;
};

// Posts what Explorer posts for one file released at `at`. The receiver frees the block.
bool PostDropFiles(HWND window, const std::wstring& path, const ImVec2& at) {
    const std::size_t pathBytes = path.size() * sizeof(wchar_t);
    HGLOBAL block = ::GlobalAlloc(GHND, sizeof(DROPFILES) + pathBytes + 2 * sizeof(wchar_t)); // zeroed: ends the list
    if (block == nullptr) {
        return false;
    }
    auto* drop = static_cast<DROPFILES*>(::GlobalLock(block));
    if (drop == nullptr) {
        ::GlobalFree(block);
        return false;
    }
    drop->pFiles = sizeof(DROPFILES);
    drop->pt.x = static_cast<LONG>(at.x);
    drop->pt.y = static_cast<LONG>(at.y);
    drop->fWide = TRUE;
    std::memcpy(reinterpret_cast<unsigned char*>(drop) + sizeof(DROPFILES), path.data(), pathBytes);
    ::GlobalUnlock(block);
    if (::PostMessageW(window, WM_DROPFILES, reinterpret_cast<WPARAM>(block), 0) == 0) {
        ::GlobalFree(block);
        return false;
    }
    return true;
}

// A WM_DROPFILES message goes through GLFW and the standalone host's callback with its drop point: the file lands on
// the zone at that point.
void RegisterDropFilesMessage(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "DropFilesMessage_LandsAtItsPoint");
    t->GuiFunc = DropFilesGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile dropped("message.txt");
        HWND window = static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
        IM_CHECK_NO_RET(window != nullptr);
        ImVec2 at;
        if (!fx.Ready() || window == nullptr || !OpenRow(ctx, at)) {
            return;
        }
        const WithoutOleTarget messagePath(ctx);
        IM_CHECK_NO_RET(PostDropFiles(window, dropped.Wide(), at));
        IM_CHECK_NO_RET(YieldUntil(ctx, RowHasOneFile));
        if (RowHasOneFile()) {
            IM_CHECK_NO_RET(g_ui.newIssueDraft.StagedAttachments[0].FileName.find("message.txt") != std::string::npos);
        }
    };
}

#endif // _WIN32

// Stages `path` as a drop does and returns the app's copy. An empty id means it was refused.
StagedAttachment StageOne(ImGuiTestContext* ctx, AppController& app, const std::string& path) {
    StagedAttachment file;
    const std::uint64_t ticket = app.StageFilesAsync({path}, smatchet::staging::StageOrigin::Drop);
    std::vector<StagedAttachmentEvent> events;
    IM_CHECK_NO_RET(YieldUntil(ctx, [&app, ticket, &events] { return app.PollStaged(ticket, events); }));
    IM_CHECK_NO_RET(events.size() == 1);
    if (events.size() == 1 && events[0].Ok) {
        file.StagedId = events[0].StagedId;
        file.AbsPath = events[0].AbsPath;
        file.FileName = events[0].FileName;
        file.SizeBytes = events[0].SizeBytes;
        file.Sha256 = events[0].Sha256;
    }
    IM_CHECK_NO_RET(!file.StagedId.empty());
    return file;
}

bool GoOffline(SharedFixture& fx) {
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    return fx.WaitForConnectivity(TrackerConnectivityState::TransportDown);
}

bool GoOnlineAndRetry(SharedFixture& fx) {
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
    const bool online = fx.WaitForConnectivity(TrackerConnectivityState::AuthenticatedReachable);
    fx.App().RetryOfflineQueuesNow();
    return online;
}

// A comment with a file, submitted offline, sends nothing. After reconnecting the file is uploaded once and the comment
// posted once.
void RegisterOfflineCommentReplays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Offline_CommentWithAFileReplaysOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile source("replayed.txt");
        if (!fx.Ready()) {
            return;
        }
        IM_CHECK_NO_RET(fx.App().GetPendingActionsSnapshot()->Pending.empty());
        const std::size_t deadBefore = fx.App().GetPendingActionsSnapshot()->Dead.size();
        const std::size_t uploadsBefore = fx.Fake().UploadAttachmentCallCount();
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        const StagedAttachment file = StageOne(ctx, fx.App(), source.Utf8());
        IM_CHECK_NO_RET(GoOffline(fx));
        PendingAttachmentRef ref;
        ref.StagedId = file.StagedId;
        ref.FileName = file.FileName;
        ref.SizeBytes = file.SizeBytes;
        ref.Sha256 = file.Sha256;
        const PendingActionSubmitResult queued = fx.App().SubmitOrQueueCommentWithAttachments(
            fx.App().LatchPendingActionTarget(), kIssue, "sent later with a file", {ref}, nullptr);
        IM_CHECK_NO_RET(queued.K == PendingActionSubmitResult::Kind::Queued);
        IM_CHECK_EQ_NO_RET(fx.App().GetPendingActionsSnapshot()->Pending.size(), static_cast<std::size_t>(2));
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);

        IM_CHECK_NO_RET(GoOnlineAndRetry(fx));
        const bool drained =
            YieldUntil(ctx, [&fx] { return fx.App().GetPendingActionsSnapshot()->Pending.empty(); }, 1200);
        IM_CHECK_NO_RET(drained);
        if (!drained) {
            std::vector<std::int64_t> left; // never leak rows into a later case
            for (const PendingActionRecord& row : fx.App().GetPendingActionsSnapshot()->Pending) {
                ctx->LogError("still queued: %s state='%s' error='%s'", row.Kind.c_str(), row.State.c_str(),
                              row.LastError.c_str());
                left.push_back(row.Id);
            }
            fx.App().DiscardPendingActions(left);
            return;
        }
        ctx->Yield(30); // a second send would show here
        IM_CHECK_EQ_NO_RET(fx.App().GetPendingActionsSnapshot()->Dead.size(), deadBefore);
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore + 1);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore + 1);
        const auto uploads = fx.Fake().UploadAttachmentCalls();
        const auto posts = fx.Fake().AddCommentCalls();
        if (uploads.empty() || posts.empty()) {
            return; // reported by the counts above
        }
        IM_CHECK_STR_EQ_NO_RET(uploads.back().IssueKey.c_str(), kIssue);
        IM_CHECK_STR_EQ_NO_RET(posts.back().Body.c_str(), "sent later with a file");
    };
}

// A new issue with a file, queued offline, is created once after reconnecting (as OFF-99, the fixture's one scripted
// create), and its file goes to the new issue once.
void RegisterOfflineCreateReplays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentEndToEnd", "Offline_CreateWithAFileReplaysOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SharedFixture fx(ctx);
        const TempFile source("created.txt");
        if (!fx.Ready()) {
            return;
        }
        IM_CHECK_NO_RET(fx.App().GetPendingCreates().empty());
        const std::size_t uploadsBefore = fx.Fake().UploadAttachmentCallCount();
        const std::size_t createsBefore = fx.Fake().CreateIssueCallCount();
        IssueDraft draft;
        draft.ProjectKey = "OFF";
        draft.IssueTypeName = "Task";
        draft.FieldValues["issuetype"] = "Task";
        draft.FieldValues["summary"] = "Created later with a file";
        draft.StagedAttachments.push_back(StageOne(ctx, fx.App(), source.Utf8()));
        IM_CHECK_NO_RET(GoOffline(fx));
        std::string refusal;
        const std::int64_t row = fx.App().QueueCreateOffline(draft, refusal);
        IM_CHECK_NO_RET(row > 0);
        IM_CHECK_STR_EQ_NO_RET(refusal.c_str(), "");
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore);

        IM_CHECK_NO_RET(GoOnlineAndRetry(fx));
        const bool drained = YieldUntil(ctx, [&fx] { return fx.App().GetPendingCreates().empty(); }, 1200);
        IM_CHECK_NO_RET(drained);
        if (!drained) {
            for (const PendingCreate& left : fx.App().GetPendingCreates()) {
                ctx->LogError("create still queued: attempts=%d error='%s'", left.Attempts, left.LastError.c_str());
            }
            fx.App().DeletePendingCreates({row}); // never leak the row into a later case
            return;
        }
        ctx->Yield(30); // a second send would show here
        IM_CHECK_EQ_NO_RET(fx.Fake().CreateIssueCallCount(), createsBefore + 1);
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore + 1);
        const auto uploads = fx.Fake().UploadAttachmentCalls();
        if (!uploads.empty()) {
            IM_CHECK_STR_EQ_NO_RET(uploads.back().IssueKey.c_str(), "OFF-99");
        }
    };
}

} // namespace

extern "C" void SmatchetRegisterAttachmentEndToEndTests(ImGuiTestEngine* engine) {
    RegisterHoverOutlinesRow(engine);
    RegisterHoverOutlinesComments(engine);
    RegisterDropUnderModal(engine);
    RegisterRowChipByKeyboard(engine);
    RegisterArrowGivesEnterBack(engine);
    RegisterEnterAfterAPopup(engine);
    RegisterChordsPressNothing(engine);
    RegisterTabBackToTheControl(engine);
    RegisterCaretWithModifierHeld(engine);
    RegisterCommentChipByKeyboard(engine);
#if defined(_WIN32)
    RegisterDropFilesMessage(engine);
#endif
    RegisterOfflineCommentReplays(engine);
    RegisterOfflineCreateReplays(engine);
}
