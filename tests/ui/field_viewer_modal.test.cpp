// field_viewer_modal.test.cpp — bucket-E tests for the generic field-viewer modal shell (History +
// Comments), the comments post box's keyboard contract, and the long-text editor's close guard (the
// other modal the grid pane draws). Registered in the "OfflineFirst" group so scripts/dev/test-ui-offline-first.sh runs
// them against the same fixture (the modal renders only from a focused grid pane, as the Comments tests need). Under
// any other fixture they skip with an informational log.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "DictationInsertionRouter.h" // a dictation splice into the comment box
#include "SmatchetLocalizedImGui.h"   // InsertDictatedText
#include "Ui/SmatchetToast.h"         // the notice that dictated text was cut
#include "DraftStore.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h" // the posts the fixture tracker received
#include "PendingActionPolicyPure.h"
#include "Persistence/ISyncCache.h"
#include "PendingActionTypes.h" // the pane the long-text editor acts for
#include "SmatchetCommentsModalUi.h"
#include "TicketFieldEditor.h"             // what a finished Save does with its draft
#include "TicketFieldEditorLongTextPure.h" // LongTextDraftScope
#include "TicketFieldEditor_detail.h"      // OpenLongTextEditor + its test snapshot
#include "TrackerFieldSchema.h"
#include "Types/ConnectivityTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetGridUiSupport.h" // CellWriteKey
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetUiSession.h"  // g_ui: the grid edit pipeline a long-text Save goes through
#include "two_tracker_panes.h"     // a second pane on another tracker
#include "CodeScrollTestHelpers.h" // code blocks that scroll sideways
#include "FontChangeTestHelpers.h" // another font of the same size
#include "UiTestWriteScope.h"      // the fresh profile is read-only, which disables the inputs under test

#include "imgui.h"
#include "imgui_internal.h" // the popup stack: which modal is on top
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

bool OfflineFirstFixtureActive(ImGuiTestContext* ctx) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (fixture != nullptr && std::strstr(fixture, "offline-first") != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: offline-first fixture not active");
    return false;
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, int maxFrames, Pred done) {
    for (int i = 0; i < maxFrames && !done(); ++i) {
        ctx->Yield();
    }
    return done();
}

CachedTicket MakeTicketWithHistory(const char* id, const char* history) {
    CachedTicket ticket;
    ticket.id = id;
    ticket.fieldValues["history"] = history;
    return ticket;
}

// Close whatever viewer is open the way a user does (Esc); the grid pane must be focused to render it.
void CloseViewerWithEscape(ImGuiTestContext* ctx) {
    ctx->KeyPress(ImGuiKey_Escape);
    if (!YieldUntil(ctx, 30, []() { return !GetFieldViewerSnapshotForTests().Active; })) {
        ctx->LogWarning("field viewer still open after Esc (grid pane not focused?)");
    }
}

// Pull the connectivity probe forward until the tracker reads as reachable: the post box is disabled
// while it does not.
bool WaitForOnline(ImGuiTestContext* ctx, AppController& app) {
    return YieldUntil(ctx, 600, [&app]() {
        if (app.GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable) {
            return true;
        }
        app.RequestTrackerProbeNow();
        return false;
    });
}

// The topmost open popup when it is a modal (a viewer, an editor, or the confirm above one), else null.
ImGuiWindow* TopModal() {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.Size == 0) {
        return nullptr;
    }
    ImGuiWindow* top = g.OpenPopupStack.back().Window;
    return (top != nullptr && (top->Flags & ImGuiWindowFlags_Modal) != 0) ? top : nullptr;
}

// Clicks the button `label` of the topmost modal. False (and no click) when that modal has no such button.
bool ClickInTopModal(ImGuiTestContext* ctx, const char* label) {
    ImGuiWindow* top = TopModal();
    if (top == nullptr) {
        return false;
    }
    ctx->SetRef(top->ID);
    if (!ctx->ItemExists(label)) {
        return false;
    }
    ctx->ItemClick(label);
    return true;
}

bool WaitForComposerCaret(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, 60, []() { return GetCommentsModalSnapshotForTests().ComposerActive; });
}

// Closes the comments viewer from wherever a case left it: answers the discard confirm when it is up,
// otherwise presses Esc (which first leaves the post box, then asks, then closes).
void CloseCommentsViewer(ImGuiTestContext* ctx) {
    for (int i = 0; i < 6 && GetFieldViewerSnapshotForTests().Active; ++i) {
        if (!ClickInTopModal(ctx, "Discard comment")) {
            ctx->KeyPress(ImGuiKey_Escape);
        }
        ctx->Yield(3);
    }
    if (GetFieldViewerSnapshotForTests().Active) {
        ctx->LogError("comments viewer still open after the close sequence");
    }
}

// The tracker sites the long-text cases open the editor on. Neither is a live pane context of the fixture:
// the editor only keeps and restores drafts under the site it was opened for, and a Save carries that site.
constexpr const char* kLongTextSiteA = "uitest-longtext-site-a";
constexpr const char* kLongTextSiteB = "uitest-longtext-site-b";
// The pane the long-text cases open the editor from. Never the fixture's pane, so a Save that reaches the
// pipeline bound to the pane hosting the modal instead of this one is told apart (#2504).
constexpr const char* kLongTextOpenerPane = "uitest-longtext-opener-pane";

std::vector<std::string> BothLongTextSites() { return {kLongTextSiteA, kLongTextSiteB}; }

// Opens the long-text editor for OFF-1's description as a cell of `paneId` on `siteKey` would, with
// `liveSiteKeys` as the live pane contexts' sites (two sites by default). The target has no backend: a Save
// fails at the send ("No tracker backend initialized.") instead of reaching any tracker.
void OpenLongTextForTest(AppController& app, const char* seed, const char* siteKey = kLongTextSiteA,
                         const char* paneId = kLongTextOpenerPane,
                         const std::vector<std::string>& liveSiteKeys = BothLongTextSites(),
                         const std::string& richValue = std::string()) {
    TrackerField field;
    field.Id = "description";
    field.Name = "Description";
    PendingActionTarget owner;
    owner.BackendKey = siteKey;
    owner.PaneId = paneId;
    OpenLongTextEditor(app, owner, liveSiteKeys, "OFF-1", field, "Description", seed, richValue);
}

// The draft-store scope the editor keeps OFF-1's description under on `siteKey`.
std::string LongTextScopeForTest(const char* siteKey) {
    return TicketFieldEditorLongTextPure::LongTextDraftScope(siteKey, "OFF-1", "description");
}

// The scope such a draft was kept under before drafts named their site.
constexpr const char* kLegacyLongTextScope = "OFF-1|description";

// Types `text` into the long-text editor and waits until the editor reports it as an unsaved edit.
// That only happens when the editor has the keyboard, so it also proves where the caret is.
bool TypeIntoLongText(ImGuiTestContext* ctx, const char* text) {
    ctx->Yield(4); // the popup opens and hands the keyboard to the editor
    ctx->KeyChars(text);
    return YieldUntil(ctx, 30, [text]() {
        const LongTextEditorTestSnapshot snap = SmatchetTest_GetLongTextEditorSnapshot();
        return snap.Dirty && snap.Buffer.find(text) != std::string::npos;
    });
}

// Closes the long-text editor from wherever a case left it, discarding what was typed.
void CloseLongTextForTest(ImGuiTestContext* ctx) {
    for (int i = 0; i < 6 && SmatchetTest_GetLongTextEditorSnapshot().Active; ++i) {
        if (!ClickInTopModal(ctx, "Discard changes")) {
            ctx->KeyPress(ImGuiKey_Escape);
        }
        ctx->Yield(3);
    }
    if (SmatchetTest_GetLongTextEditorSnapshot().Active) {
        ctx->LogError("long-text editor still open after the close sequence");
        CloseLongTextEditor(); // never leave its state behind for the next test
    }
}

// Looks for `needle` in a file without reading it on the UI thread (Pillar 2): each poll either starts one
// read on a worker or looks at the result of the one it started on an earlier frame, and never blocks.
class FileContainsPoll {
  public:
    FileContainsPoll(std::string path, std::string needle) : path_(std::move(path)), needle_(std::move(needle)) {}

    bool operator()() {
        if (found_) {
            return true; // latched: asking again after success stays true
        }
        if (!pending_.valid()) {
            const std::string path = path_;
            const std::string needle = needle_;
            pending_ = std::async(std::launch::async, [path, needle]() {
                /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - reads one small file, off the UI thread
                std::ifstream in(path, std::ios::binary);
                const std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return body.find(needle) != std::string::npos;
            });
            return false;
        }
        if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return false;
        }
        found_ = pending_.get(); // the future is spent: the next poll starts a new read unless found
        return found_;
    }

  private:
    std::string path_;
    std::string needle_;
    std::future<bool> pending_;
    bool found_ = false;
};
} // namespace

// OfflineFirst/FieldViewer_HistoryOpensAndEscCloses: the History field opens the generic viewer
// window titled "History" for that issue, and Esc closes it.
static void RegisterFieldViewerHistoryOpensAndEscCloses(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "FieldViewer_HistoryOpensAndEscCloses");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "[Ana] 2026-01-02\nstatus: To Do -> Done");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "history"));
        ctx->Yield(2);
        const FieldViewerSnapshot open = GetFieldViewerSnapshotForTests();
        IM_CHECK_NO_RET(open.Active);
        IM_CHECK_NO_RET(open.FieldId == "history");
        IM_CHECK_NO_RET(open.IssueId == "OFF-1");
        IM_CHECK_NO_RET(open.Title == "History");

        CloseViewerWithEscape(ctx);
        const bool closed = !GetFieldViewerSnapshotForTests().Active;
        if (!closed) {
            // Never leave a modal open for the next test; the render path is the only closer.
            ctx->LogError("History viewer did not close on Esc");
        }
        IM_CHECK_NO_RET(closed);
    };
}

// OfflineFirst/FieldViewer_FieldWithoutViewerIsRejected: a field with no viewer opens nothing.
static void RegisterFieldViewerUnknownFieldRejected(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "FieldViewer_FieldWithoutViewerIsRejected");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(!OpenFieldViewerForField(*app, ticket, "description"));
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
    };
}

// OfflineFirst/FieldViewer_HistoryReplacesComments: opening History while Comments is open replaces
// it, and the replaced content's OnClose resets the comments state (late post-backs are dropped).
static void RegisterFieldViewerHistoryReplacesComments(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "FieldViewer_HistoryReplacesComments");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        OpenCommentsModal(*app, "OFF-1");
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().Active);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().FieldId == "comments");
        ctx->Yield(2);

        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "[Ana] 2026-01-02\nstatus: To Do -> Done");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "history"));
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().Active);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().FieldId == "history");
        ctx->Yield(2);

        CloseViewerWithEscape(ctx);
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
    };
}

// OfflineFirst/FieldViewer_HeightsFollowTheFont: comments and history keep the heights of texts out of view, and
// measure them again for another font of the same size (#3211).
static void RegisterFieldViewerHeightsFollowTheFont(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "FieldViewer_HeightsFollowTheFont");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        const std::shared_ptr<ITrackerBackend> backend = app != nullptr ? app->BackendShared() : nullptr;
        auto* const fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        if (fake == nullptr) {
            IM_CHECK_NO_RET(fake != nullptr);
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset networkReset;
        IM_CHECK_NO_RET(WaitForOnline(ctx, *app));

        std::string text;
        for (int i = 0; i < 120; ++i) {
            text += "wrapping words ";
        }
        std::vector<TrackerIssueComment> comments(20);
        std::string history;
        for (std::size_t i = 0; i < comments.size(); ++i) {
            comments[i].Id = "font-" + std::to_string(i);
            comments[i].Author = "Ana";
            comments[i].Body = text;
            history += "[Ana] 2026-01-02\nsummary: " + text + " -> x\n\n";
        }
        const std::string issue = "OFF-LONG"; // no other case reads its comments
        fake->SetIssueComments(issue, comments);
        OpenCommentsModal(*app, issue);
        font_change_test::CheckHeightsFollowFont(ctx, "##CommentsThread");
        CloseCommentsViewer(ctx);
        fake->SetIssueComments(issue, {});

        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, MakeTicketWithHistory("OFF-1", history.c_str()), "history"));
        font_change_test::CheckHeightsFollowFont(ctx, "##ActivityLogScroll");
        CloseCommentsViewer(ctx);
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
    };
}

// OfflineFirst/Comments_QueuedCodeScrollsOnItsOwn: a queued comment and the comment of the thread that has the same
// number scroll their wide code one by one (#3557).
static void RegisterQueuedCommentCodeScrolls(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_QueuedCodeScrollsOnItsOwn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        const std::shared_ptr<ITrackerBackend> backend = app != nullptr ? app->BackendShared() : nullptr;
        auto* const fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        const std::shared_ptr<ISyncCache> cache = app != nullptr ? app->SyncCacheShared() : nullptr;
        if (fake == nullptr || cache == nullptr) {
            IM_CHECK_NO_RET(fake != nullptr);
            IM_CHECK_NO_RET(cache != nullptr);
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset networkReset;
        IM_CHECK_NO_RET(WaitForOnline(ctx, *app));

        const std::string issue = "OFF-CODE"; // no other case reads its comments
        const std::int64_t id = cache->EnqueuePendingAction(
            app->FocusedCacheBackendKey(), PendingActionKindWire(PendingActionKind::CommentAdd), issue,
            smatchet::pendingaction::BuildCommentActionPayload(code_scroll_test::CodeBlock(600), 1),
            PendingActionState::kAmbiguous); // no replay sends it meanwhile
        std::vector<TrackerIssueComment> comments(static_cast<std::size_t>(id) + 1);
        for (std::size_t i = 0; i < comments.size(); ++i) {
            comments[i].Id = "code-" + std::to_string(i);
            comments[i].Author = "Ana";
            comments[i].Body = code_scroll_test::CodeBlock(64);
        }
        fake->SetIssueComments(issue, comments);
        app->RetryOfflineQueuesNow();
        OpenCommentsModal(*app, issue);
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, [] {
            const CommentsModalSnapshot shown = GetCommentsModalSnapshotForTests();
            return !shown.FetchInFlight && shown.PendingCommentCount == 1 &&
                   font_change_test::FindPane("##CommentsThread") != nullptr;
        }));
        ImGuiWindow* const pane = font_change_test::FindPane("##CommentsThread");
        IM_CHECK_NO_RET(pane != nullptr);
        if (pane != nullptr) {
            for (int i = 0; i < 3; ++i) { // the end moves while texts are measured
                ctx->Yield(3);
                ImGui::SetScrollY(pane, pane->ScrollMax.y);
            }
            ctx->Yield(3);
            const std::size_t before = code_scroll_test::KeptValues(*pane).size();
            IM_CHECK_EQ_NO_RET(code_scroll_test::WheelOverTheCode(ctx, *pane, -3.0f).size(), before + 1);
        }
        CloseCommentsViewer(ctx);
        fake->SetIssueComments(issue, {});
        cache->DeletePendingAction(id);
        app->RetryOfflineQueuesNow();
    };
}

// The cases below type into the comments post box and the long-text editor. Both are disabled or
// refuse the keyboard in read-only mode (the fresh-profile default), so each takes a write scope.
#define SMATCHET_INPUT_CASE_PREAMBLE(ctx, app)                                                                         \
    if (!OfflineFirstFixtureActive(ctx)) {                                                                             \
        return;                                                                                                        \
    }                                                                                                                  \
    smatchet::drafts::ResetForTests(); /* a draft one case leaves must not prefill the next */                         \
    smatchet_tests::ScopedFakeNetworkReset networkReset;                                                               \
    BucketE::UiTestWriteScope writeScope;                                                                              \
    AppController* app = SmatchetActiveUiTestAppController();                                                          \
    if (!app) {                                                                                                        \
        IM_CHECK_NO_RET(app != nullptr);                                                                               \
        return;                                                                                                        \
    }                                                                                                                  \
    IM_CHECK_NO_RET(WaitForOnline(ctx, *app))

// OfflineFirst/Comments_UserOpenPutsCaretInPostBox: opening Comments from a cell puts the caret in
// the post box, and Esc on the untouched box closes the viewer in one press.
static void RegisterCommentsUserOpenPutsCaretInPostBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_UserOpenPutsCaretInPostBox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return !GetFieldViewerSnapshotForTests().Active; }));
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_ProgrammaticOpenLeavesKeyboardAlone: an open nobody asked for with a click
// (a command, a deep link) does not take the keyboard.
static void RegisterCommentsProgrammaticOpenLeavesKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_ProgrammaticOpenLeavesKeyboardAlone");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenCommentsModal(*app, "OFF-1");
        ctx->Yield(10);
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().Active);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().ComposerActive);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_EscKeepsTypedText: Esc in the post box leaves the box with the comment still
// in it; the next Esc asks before discarding, and "Keep editing" keeps it.
static void RegisterCommentsEscKeepsTypedText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_EscKeepsTypedText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("draft one");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().ComposerActive);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_EscInEmptyBoxClosesInOnePress: the caret starts in the post box, and Esc with nothing
// typed closes the viewer at once (the shell's dialog scope reads it; the box no longer asks for the close).
static void RegisterCommentsEscInEmptyBoxClosesInOnePress(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_EscInEmptyBoxClosesInOnePress");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.empty());
        ctx->KeyPress(ImGuiKey_Escape);
        const bool closed = YieldUntil(ctx, 30, []() { return !GetFieldViewerSnapshotForTests().Active; });
        IM_CHECK_NO_RET(closed);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_EscOnSpacesOnlyBoxLeavesThenAsks: a box holding only spaces still holds something
// the viewer would drop, so it takes the same two presses as typed text: the first Esc leaves the box, the
// second asks before discarding.
static void RegisterCommentsEscOnSpacesOnlyBoxLeavesThenAsks(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_EscOnSpacesOnlyBoxLeavesThenAsks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ImGuiWindow* viewer = TopModal();
        IM_CHECK_NO_RET(viewer != nullptr);
        const ImGuiID viewerId = viewer != nullptr ? viewer->ID : 0;
        ctx->KeyChars("   ");
        ctx->Yield(2);

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().ComposerActive);
        ImGuiWindow* top = TopModal();
        IM_CHECK_NO_RET(top != nullptr && top->ID == viewerId); // no confirm yet: that Esc only left the box

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        top = TopModal();
        IM_CHECK_NO_RET(top != nullptr && top->ID != viewerId); // the second Esc asks
        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_DiscardConfirmKeysKeep: the discard confirm is on the dialog scope's destructive
// footer. The Esc that opens it is not its answer (it stays up); Esc then keeps writing, and so does Enter,
// since Keep editing has the keyboard. The comment survives both.
static void RegisterCommentsDiscardConfirmKeysKeep(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_DiscardConfirmKeysKeep");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ImGuiWindow* viewer = TopModal();
        IM_CHECK_NO_RET(viewer != nullptr);
        const ImGuiID viewerId = viewer != nullptr ? viewer->ID : 0;
        const auto confirmUp = [viewerId]() {
            ImGuiWindow* top = TopModal();
            return top != nullptr && top->ID != viewerId;
        };
        ctx->KeyChars("draft one");
        ctx->Yield(2);

        for (int round = 0; round < 2; ++round) {
            ctx->KeyPress(ImGuiKey_Escape); // round 0: leaves the box; round 1: nothing to leave
            ctx->Yield(3);
            if (!confirmUp()) {
                ctx->KeyPress(ImGuiKey_Escape); // asks
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, 30, confirmUp));
            ctx->Yield(3);
            IM_CHECK_NO_RET(confirmUp()); // the Esc that opened it did not answer it

            ctx->KeyPress(round == 0 ? ImGuiKey_Escape : ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, 30, [&confirmUp]() { return !confirmUp(); }));
            IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
            IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");
        }
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_TitleBarCloseKeepsDraft: the title-bar X with a comment typed does not lose it:
// the viewer comes back with the comment and the question that Close and Esc ask.
static void RegisterCommentsTitleBarCloseKeepsDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_TitleBarCloseKeepsDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("draft one");
        ctx->Yield(2);

        ImGuiWindow* viewer = TopModal();
        IM_CHECK_NO_RET(viewer != nullptr);
        if (viewer != nullptr) {
            const ImGuiID viewerId = viewer->ID;
            ctx->WindowClose(viewerId);
            // Back, with the question above it: the topmost modal is no longer the viewer itself.
            IM_CHECK_NO_RET(YieldUntil(ctx, 30, [viewerId]() {
                ImGuiWindow* top = TopModal();
                return GetFieldViewerSnapshotForTests().Active && top != nullptr && top->ID != viewerId;
            }));
            IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");

            IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
            ctx->Yield(3);
            IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
            IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "draft one");
        }
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_BlankBoxCannotPost: a box holding only spaces posts nothing, by the button or
// by Ctrl+Enter, and Ctrl+Enter gives the caret back.
static void RegisterCommentsBlankBoxCannotPost(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_BlankBoxCannotPost");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(app->BackendShared().get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostEnabled);
        ctx->KeyChars("   ");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "   ");
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostEnabled);

        const std::size_t postsBefore = fake->AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostInFlight);
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(20); // a post would have reached the fake tracker by now
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_CtrlEnterPosts: Ctrl+Enter in the post box sends the comment once, clears the
// box and gives the caret back for the next one.
static void RegisterCommentsCtrlEnterPosts(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_CtrlEnterPosts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(app->BackendShared().get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        const std::size_t postsBefore = fake->AddCommentCalls().size();
        ctx->KeyChars("sent from the keyboard");
        ctx->Yield(2);
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PostEnabled);

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        // The post is over when the box is empty again (cleared by the result on this thread).
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, []() {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return !snap.PostInFlight && snap.PostDraft.empty();
        }));
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore + 1);
        if (fake->AddCommentCalls().size() == postsBefore + 1) {
            IM_CHECK_STR_EQ_NO_RET(fake->AddCommentCalls().back().IssueKey.c_str(), "OFF-1");
            IM_CHECK_STR_EQ_NO_RET(fake->AddCommentCalls().back().Body.c_str(), "sent from the keyboard");
        }
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_EscOnFilledBoxNobodyTypedIn: Esc in a box that holds text the user has not
// typed into since the caret arrived (a template, or a draft the caret was put back into) only
// leaves the box. It must not ask to close: that would put "Discard comment" one key away.
static void RegisterCommentsEscOnFilledBoxOnlyLeaves(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_EscOnFilledBoxNobodyTypedIn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenCommentsModal(*app, "OFF-1", "template text", CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().ComposerActive);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "template text");
        IM_CHECK_NO_RET(!ClickInTopModal(ctx, "Keep editing")); // no discard question came up
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_TemplateOpenKeepsPrefill: a template opens Comments with its text in the box
// and the caret there; typing adds to the template instead of replacing it.
static void RegisterCommentsTemplateOpenKeepsPrefill(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_TemplateOpenKeepsPrefill");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenCommentsModal(*app, "OFF-1", "template text", CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "template text");
        ctx->KeyChars("!");
        ctx->Yield(2);
        const std::string draft = GetCommentsModalSnapshotForTests().PostDraft;
        IM_CHECK_NO_RET(draft.find("template text") != std::string::npos);
        IM_CHECK_NO_RET(draft.size() == std::strlen("template text") + 1);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_OtherIssueStartsWithEmptyBox: opening another issue's comments while typing
// starts that issue with an empty box. The text being typed must not follow the caret across.
static void RegisterCommentsOtherIssueStartsEmpty(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_OtherIssueStartsWithEmptyBox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket first = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, first, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("for the first issue");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "for the first issue");

        const CachedTicket second = MakeTicketWithHistory("OFF-2", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, second, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(4);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "");
        ctx->KeyChars("b");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "b");
        IM_CHECK_STR_EQ_NO_RET(GetFieldViewerSnapshotForTests().IssueId.c_str(), "OFF-2");
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/LongText_UntouchedEscCloses: with nothing typed, Esc closes the editor at once.
static void RegisterLongTextUntouchedEscCloses(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_UntouchedEscCloses");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "seed text");
        ctx->Yield(4);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Active);
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().Dirty);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return !SmatchetTest_GetLongTextEditorSnapshot().Active; }));
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_CtrlBMarksTheSelection: Ctrl+B and Ctrl+I mark the text in the long-text editor too, the
// change counts as an edit, and Ctrl+Z takes it back.
static void RegisterLongTextFormatKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_CtrlBMarksTheSelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const auto text = []() { return std::string(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str()); };
        OpenLongTextForTest(*app, "seed text");
        ctx->Yield(4);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, [&]() { return text() == "**seed text**"; }));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Dirty);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_I);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, [&]() { return text() == "***seed text***"; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, [&]() { return text() == "**seed text**"; }));
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_EscWithTextAsksAndKeeps: the editor opens with the caret in it; Esc with typed
// text asks first, Esc again keeps editing, and the caret is back where it was.
static void RegisterLongTextEscWithTextAsksAndKeeps(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_EscWithTextAsksAndKeeps");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "seed text");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen; }));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Active);

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 30, []() { return !SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen; }));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Active);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Dirty);

        ctx->Yield(3);
        ctx->KeyChars("d");
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() {
            return SmatchetTest_GetLongTextEditorSnapshot().Buffer.find("abcd") != std::string::npos;
        }));
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().Active);
    };
}

#if defined(SMATCHET_WITH_WHISPER)
// OfflineFirst/LongText_DictationGoesInAtTheCaret: dictated text goes into the long-text editor at its caret or over
// its selection, as one undo step that keeps what was typed before it. In Preview, which has no caret, it goes to the
// end. The AI Assistant's input, registered while its panel is hidden, never gets it.
static void RegisterLongTextDictationGoesInAtTheCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DictationGoesInAtTheCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        static char hiddenAiInput[64];
        hiddenAiInput[0] = '\0';
        g_dictationRouter.RegisterInputTextWithItemId(hiddenAiInput, sizeof(hiddenAiInput), nullptr, 0x5A17u);

        const auto bufferIs = [ctx](const char* expected) {
            YieldUntil(ctx, 30, [expected]() { return SmatchetTest_GetLongTextEditorSnapshot().Buffer == expected; });
            IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), expected);
        };
        const auto dictate = [](const char* text) { SmatchetLocalizedImGui::InsertDictatedText(text); };
        OpenLongTextForTest(*app, "seed text\nlast line");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc "));
        dictate("said ");
        bufferIs("abc said seed text\nlast line");
        ctx->KeyChars("on ");
        bufferIs("abc said on seed text\nlast line"); // the caret follows the dictated text

        for (int i = 0; i < 3; ++i) {
            ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_LeftArrow);
        }
        dictate("over\ntwo lines ");
        bufferIs("abc said over\ntwo lines seed text\nlast line");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
        bufferIs("abc said on seed text\nlast line"); // one step back, not the whole text
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Y);
        bufferIs("abc said over\ntwo lines seed text\nlast line");

        // Ctrl+B and dictated text in one frame: the text replaces the selection inside the marks.
        ctx->KeyPress(ImGuiKey_LeftArrow);
        for (int i = 0; i < 5; ++i) {
            ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_LeftArrow); // "lines"
        }
        dictate("rows");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        bufferIs("abc said over\ntwo **rows** seed text\nlast line");

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P); // Edit -> Split
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P); // Split -> Preview
        ctx->Yield(2);
        dictate(" end");
        bufferIs("abc said over\ntwo **rows** seed text\nlast line end");

        IM_CHECK_STR_EQ_NO_RET(hiddenAiInput, "");
        CloseLongTextForTest(ctx);
        dictate("later");
        IM_CHECK_STR_EQ_NO_RET(hiddenAiInput, "later"); // closed: the editor no longer claims it
        g_dictationRouter.UnregisterInputText(hiddenAiInput);
    };
}

// OfflineFirst/LongText_DictationNeverPushesTextOut: dictated text that does not fit the editor is cut short, at a
// whole character. The text already there stays, up to its last byte, and the edit can still be undone.
static void RegisterLongTextDictationKeepsTheEnd(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DictationNeverPushesTextOut");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::size_t limit = 64 * 1024 - 1; // what the editor's buffer holds
        std::string seed;
        while (seed.size() + 80 < limit) {
            seed += std::string(79, 'x') + "\n";
        }
        seed += std::string(limit - 4 - 3 - seed.size(), 'y') + "END"; // room for four more bytes
        OpenLongTextForTest(*app, seed.c_str());
        ctx->Yield(4);

        SmatchetLocalizedImGui::InsertDictatedText("abc\xC3\xA9 more"); // e-acute: bytes 4 and 5
        ctx->Yield(3);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer == "abc" + seed);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
        ctx->Yield(3);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer == seed);

        // Over a selection, the room of the selected text counts too.
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_DownArrow); // the first line: 80 bytes
        ctx->Yield(2);
        const std::string spoken(100, 'z');
        SmatchetLocalizedImGui::InsertDictatedText(spoken);
        ctx->Yield(3);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer == std::string(84, 'z') + seed.substr(80));
        const char* const title = SmatchetLocalization::T("longtext.dictation_cut.title", "Dictated text cut short");
        const char* const body =
            SmatchetLocalization::T("longtext.dictation_cut.body", "The text has reached the editor's size limit.");
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().HasLive(title, body));
        SmatchetToastManager::Instance().DismissAllLive();
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_DictationIgnoresTheLastFieldsSelection: one text editor serves every field. The selection the
// last field left behind is not what dictated text replaces in the next one, which may be shorter.
static void RegisterLongTextDictationIgnoresLastSelection(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DictationIgnoresTheLastFieldsSelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "one\ntwo\nthree\nfour");
        ctx->Yield(4);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->Yield(2);
        CloseLongTextForTest(ctx);

        OpenLongTextForTest(*app, "short");
        ctx->Yield(4);
        SmatchetLocalizedImGui::InsertDictatedText("said ");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), "said short");
        CloseLongTextForTest(ctx);
    };
}

// Keeps the worker task a long value is parsed on until the case runs it.
class HeldBackgroundTask : public IAppThreading {
  public:
    explicit HeldBackgroundTask(AppController& app) : app_(app) {}
    bool IsOnUiThread() const override { return app_.IsOnUiThread(); }
    void PostToMainThread(std::function<void()> task) override { app_.PostToMainThread(std::move(task)); }
    void LaunchBackgroundTask(std::function<void()> task) override { held_ = std::move(task); }
    bool Run() {
        if (!held_) {
            return false;
        }
        held_();
        held_ = nullptr;
        return true;
    }

  private:
    AppController& app_;
    std::function<void()> held_;
};

// OfflineFirst/LongText_DictationWaitsForTheValue: text dictated while a long value is still loading goes into the
// loaded text, not into the placeholder it replaces. While "Discard changes?" is up it waits for the answer.
static void RegisterLongTextDictationWaits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DictationWaitsForTheValue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::string words(40000, 'w'); // over the size that is parsed on a worker
        const std::string rich =
            R"({"type":"doc","version":1,"content":[{"type":"paragraph","content":[{"type":"text","text":")" + words +
            R"("}]}]})";
        TrackerField field;
        field.Id = "description";
        field.Name = "Description";
        PendingActionTarget owner;
        owner.BackendKey = kLongTextSiteA;
        owner.PaneId = kLongTextOpenerPane;
        HeldBackgroundTask held(*app);
        OpenLongTextEditor(held, owner, BothLongTextSites(), "OFF-1", field, "Description", words, rich);
        ctx->Yield(4);
        const std::string placeholder = SmatchetTest_GetLongTextEditorSnapshot().Buffer;
        IM_CHECK_NO_RET(placeholder.size() < words.size());
        SmatchetLocalizedImGui::InsertDictatedText("said ");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), placeholder.c_str());

        IM_CHECK_NO_RET(held.Run());
        IM_CHECK_NO_RET(YieldUntil(
            ctx, 30, [&words]() { return SmatchetTest_GetLongTextEditorSnapshot().Buffer.size() > words.size(); }));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.compare(0, 6, "said w") == 0);

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen; }));
        SmatchetLocalizedImGui::InsertDictatedText("more ");
        ctx->Yield(3);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() {
            return SmatchetTest_GetLongTextEditorSnapshot().Buffer.compare(0, 11, "said more w") == 0;
        }));
        CloseLongTextForTest(ctx);
    };
}
#endif

// OfflineFirst/LongText_CancelAsks_DiscardCloses: Cancel with typed text asks first; Ctrl+Enter while
// the question is up saves nothing and answers nothing, even with the keyboard cursor on Discard;
// "Discard changes" closes the editor.
static void RegisterLongTextCancelAsksDiscardCloses(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_CancelAsks_DiscardCloses");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "seed text");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));

        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Cancel"));
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen; }));

        // A save would close the editor. It must stay open, with the text still unsaved.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Active);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Dirty);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen);

        // The same with the keyboard cursor shown on Discard: ImGui's nav must not press it on Ctrl+Enter.
        ImGuiWindow* confirm = TopModal();
        IM_CHECK_NO_RET(confirm != nullptr);
        if (confirm != nullptr) {
            ctx->SetRef(confirm->ID);
            ctx->NavMoveTo("Discard changes");
            IM_CHECK_NO_RET(ImGui::GetFocusID() == ctx->GetID("Discard changes"));
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(4);
            IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Active);
            IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Dirty);
            IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().DiscardConfirmOpen);
        }

        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Discard changes"));
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return !SmatchetTest_GetLongTextEditorSnapshot().Active; }));
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_TitleBarCloseKeepsText: the title-bar X with typed text does not lose it: the
// editor comes back with the text and the same question.
static void RegisterLongTextTitleBarCloseKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_TitleBarCloseKeepsText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "seed text");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));

        ImGuiWindow* editor = TopModal();
        IM_CHECK_NO_RET(editor != nullptr);
        if (editor != nullptr) {
            ctx->WindowClose(editor->ID);
            IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() {
                const LongTextEditorTestSnapshot snap = SmatchetTest_GetLongTextEditorSnapshot();
                return snap.Active && snap.DiscardConfirmOpen;
            }));
            IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.find("abc") != std::string::npos);

            IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
            ctx->Yield(3);
            const LongTextEditorTestSnapshot kept = SmatchetTest_GetLongTextEditorSnapshot();
            IM_CHECK_NO_RET(kept.Active);
            IM_CHECK_NO_RET(!kept.DiscardConfirmOpen);
            IM_CHECK_NO_RET(kept.Dirty);
        }
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/Comments_PostButtonNamesItsKey_PlaceholderInsideBox: the Post Comment button prints
// Ctrl+Enter, and the placeholder is drawn inside the empty box (not on a line under it) and goes once
// something is typed (INPUT_UX_AUDIT.md #6 / #59).
static void RegisterCommentsPostButtonNamesKey(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_PostButtonNamesItsKey_PlaceholderInsideBox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyHintDrawnForTest("Post Comment").c_str(), "Ctrl+Enter");
        IM_CHECK_NO_RET(smatchet::ui::PlaceholderDrawnForTest("##CommentsPostBox"));

        ctx->KeyChars("typed");
        ctx->Yield(3); // the last placeholder draw ages out of the seam's two-frame window
        IM_CHECK_NO_RET(!smatchet::ui::PlaceholderDrawnForTest("##CommentsPostBox"));
        IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyHintDrawnForTest("Post Comment").c_str(), "Ctrl+Enter");
        CloseCommentsViewer(ctx);
    };
}

// The draft store key the comments box uses for `issueId` on the focused tracker.
static std::string CommentsDraftScopeForTest(AppController& app, const char* issueId) {
    return app.FocusedCacheBackendKey() + "|" + issueId;
}

// OfflineFirst/Comments_DraftSurvivesReplaceAndComesBack: what is typed in the comment box is kept as it
// is typed. Opening another issue's comments (which replaces the viewer) does not lose it, and opening
// the first issue again brings it back with a line that says so.
static void RegisterCommentsDraftSurvivesReplace(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_DraftSurvivesReplaceAndComesBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket first = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, first, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("kept across a close");
        ctx->Yield(2);

        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "kept across a close");

        const CachedTicket second = MakeTicketWithHistory("OFF-2", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, second, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "");
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().DraftRestored);

        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, first, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "kept across a close");
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().DraftRestored);
        CloseCommentsViewer(ctx); // discards: the box is not empty
    };
}

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper
// OfflineFirst/Comments_DictatedTextIsKeptAsDraft: text dictated into the comment box is kept like typed
// text. The router writes the buffer without an edit event, so a draft kept only on IsItemEdited would
// miss it, and a stale draft would come back after the comment was posted. A key typed after the splice
// keeps the dictated text: the frame's one drain (#2458) has the box re-read its buffer, and the box has
// no drain of its own, so without it ImGui's own copy of the text would be written back. Dictated text lands at
// the caret, or over the selection.
static void RegisterCommentsDictatedTextIsKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_DictatedTextIsKeptAsDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("typed");
        ctx->Yield(2);
        g_dictationRouter.InsertIntoFocusedInputText(" and dictated", GImGui->ActiveId);
        ctx->Yield(3);
        ctx->KeyChars("!");
        ctx->Yield(2);

        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "typed and dictated!");

        // At a caret inside the text the words land there, and typing goes on right after them.
        ctx->KeyPress(ImGuiKey_Home);
        ctx->KeyPress(ImGuiKey_RightArrow, 5);
        ctx->Yield(2);
        g_dictationRouter.InsertIntoFocusedInputText(", said", GImGui->ActiveId);
        ctx->Yield(3);
        ctx->KeyChars(",");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "typed, said, and dictated!");

        // Over a selection they replace it.
        ctx->KeyPress(ImGuiKey_LeftArrow | ImGuiMod_Shift, 7);
        ctx->Yield(2);
        g_dictationRouter.InsertIntoFocusedInputText(" words", GImGui->ActiveId);
        ctx->Yield(3);

        const std::string box = GetCommentsModalSnapshotForTests().PostDraft;
        IM_CHECK_STR_EQ_NO_RET(box.c_str(), "typed words and dictated!");
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), box.c_str());
        CloseCommentsViewer(ctx); // discards: the box is not empty
    };
}
#endif

// OfflineFirst/Comments_ReopenWhilePostingClearsPostedDraft (#2459): open another issue and come back
// while a comment is still posting, and the box restores the stored draft, which is the comment being
// posted. Once the post goes through, that box is cleared and no longer marked restored, so the same
// comment is not offered for posting twice.
static void RegisterCommentsReopenWhilePostingClears(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_ReopenWhilePostingClearsPostedDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(app->BackendShared().get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        std::promise<void> release;
        fake->HoldAddComment(release.get_future().share());
        struct ReleaseOnExit { // a failed check must not leave the post worker waiting
            std::promise<void>* p;
            smatchet_tests::FakeTrackerClient* f;
            ~ReleaseOnExit() {
                f->HoldAddComment(std::shared_future<void>());
                try {
                    p->set_value();
                } catch (const std::future_error&) {
                    // already released by the case
                }
            }
        } releaseOnExit{&release, fake};

        const CachedTicket first = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, first, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        const std::size_t postsBefore = fake->AddCommentCallCount();
        ctx->KeyChars("posted once");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [&]() { return fake->AddCommentCallCount() == postsBefore + 1; }));
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PostInFlight);

        const CachedTicket second = MakeTicketWithHistory("OFF-2", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, second, "comments"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, first, "comments"));
        // The caret is in the box, so ImGui holds its own copy of the text: the clear must reach it too.
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "posted once");
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().DraftRestored);

        fake->HoldAddComment(std::shared_future<void>());
        release.set_value();
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, []() { return GetCommentsModalSnapshotForTests().PostDraft.empty(); }));
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().DraftRestored);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(!smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));
        ctx->Yield(3); // the box stays empty on the frames after the clear
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "");
        IM_CHECK_NO_RET(fake->AddCommentCallCount() == postsBefore + 1);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/Comments_DiscardErasesTheKeptDraft: Esc asks, and choosing "Discard comment" throws the
// text away for good: nothing is kept, and the next open starts with an empty box.
static void RegisterCommentsDiscardErasesDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_DiscardErasesTheKeptDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const CachedTicket ticket = MakeTicketWithHistory("OFF-1", "x");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->KeyChars("to be thrown away");
        ctx->Yield(2);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));

        ctx->KeyPress(ImGuiKey_Escape); // leaves the box
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Escape); // asks
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));

        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Discard comment"));
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return !GetFieldViewerSnapshotForTests().Active; }));
        IM_CHECK_NO_RET(!smatchet::drafts::Get("comments", CommentsDraftScopeForTest(*app, "OFF-1"), stored));

        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, ticket, "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "");
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().DraftRestored);
        CloseCommentsViewer(ctx);
    };
}

// OfflineFirst/LongText_DraftComesBackOnReopen: the edit typed in the long-text editor is kept per issue
// and field. Closing the editor without answering the question (here the way a replace or an exit does,
// by dropping its state) leaves it, and the next open puts it back with the dirty guard armed; "Discard
// changes" erases it.
static void RegisterLongTextDraftComesBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DraftComesBackOnReopen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        OpenLongTextForTest(*app, "seed text");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
        IM_CHECK_NO_RET(stored.Text.find("abc") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(stored.Base.c_str(), "seed text");

        CloseLongTextEditor(); // not a discard: the draft stays
        ctx->Yield(3);
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));

        OpenLongTextForTest(*app, "seed text");
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().Active; }));
        ctx->Yield(3);
        const LongTextEditorTestSnapshot restored = SmatchetTest_GetLongTextEditorSnapshot();
        IM_CHECK_NO_RET(restored.DraftRestored);
        IM_CHECK_NO_RET(restored.Dirty);
        IM_CHECK_NO_RET(restored.Buffer.find("abc") != std::string::npos);

        // Esc asks (the restored text is unsaved), and discarding erases the draft.
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().Active);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));

        OpenLongTextForTest(*app, "seed text");
        ctx->Yield(4);
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().DraftRestored);
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().Dirty);
        CloseLongTextForTest(ctx);
    };
}

// Opens the editor and waits until it has drawn, so the snapshot describes this open.
static bool OpenLongTextAndWait(ImGuiTestContext* ctx, AppController& app, const char* seed, const char* siteKey,
                                const std::vector<std::string>& liveSiteKeys = BothLongTextSites()) {
    OpenLongTextForTest(app, seed, siteKey, kLongTextOpenerPane, liveSiteKeys);
    const bool active = YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().Active; });
    ctx->Yield(3);
    return active;
}

// OfflineFirst/LongText_DraftStaysOnItsTrackerSite (#2504): two tracker sites can have an issue with the
// same key. An edit kept on one site does not come back when the same field opens on the other, and the
// other site's open does not touch it; it comes back on its own site.
static void RegisterLongTextDraftStaysOnItsTrackerSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DraftStaysOnItsTrackerSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
        IM_CHECK_NO_RET(stored.Text.find("abc") != std::string::npos);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", kLegacyLongTextScope, stored));

        CloseLongTextEditor(); // not a discard: the draft stays
        ctx->Yield(3);

        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteB));
        const LongTextEditorTestSnapshot otherSite = SmatchetTest_GetLongTextEditorSnapshot();
        IM_CHECK_NO_RET(!otherSite.DraftRestored);
        IM_CHECK_NO_RET(!otherSite.Dirty);
        IM_CHECK_STR_EQ_NO_RET(otherSite.Buffer.c_str(), "seed text");
        IM_CHECK_STR_EQ_NO_RET(otherSite.DraftScope.c_str(), LongTextScopeForTest(kLongTextSiteB).c_str());
        CloseLongTextForTest(ctx); // untouched: closes at once
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));

        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        const LongTextEditorTestSnapshot ownSite = SmatchetTest_GetLongTextEditorSnapshot();
        IM_CHECK_NO_RET(ownSite.DraftRestored);
        IM_CHECK_NO_RET(ownSite.Buffer.find("abc") != std::string::npos);
        CloseLongTextForTest(ctx); // discards: the draft is erased
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
    };
}

// OfflineFirst/LongText_DraftKeepsItsMode (#3314): a kept edit comes back in the mode it was typed in, whichever mode
// the field opens in now. HTML text switches the editor to raw mode until "Use saved text"; Markdown text in a raw
// editor becomes the HTML it stands for. Closing and opening again changes nothing.
static void RegisterLongTextDraftKeepsItsMode(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_DraftKeepsItsMode");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::string scope = LongTextScopeForTest(kLongTextSiteA);
        const auto openWith = [&](const char* html) {
            OpenLongTextForTest(*app, "seed", kLongTextSiteA, kLongTextOpenerPane, BothLongTextSites(), html);
            IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return SmatchetTest_GetLongTextEditorSnapshot().Active; }));
            ctx->Yield(3);
            return SmatchetTest_GetLongTextEditorSnapshot();
        };

        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext_html", scope, "Note: <b>a</b>", "<video></video>"));
        LongTextEditorTestSnapshot snap = openWith("<p>new</p>");
        IM_CHECK_NO_RET(snap.DraftRestored);
        IM_CHECK_NO_RET(snap.RawMode);
        IM_CHECK_STR_EQ_NO_RET(snap.Buffer.c_str(), "Note: <b>a</b>");
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "xyz")); // the edit is kept again
        CloseLongTextEditor();
        ctx->Yield(3);
        snap = openWith("<p>new</p>");
        IM_CHECK_NO_RET(snap.RawMode);
        IM_CHECK_NO_RET(snap.Buffer.find("xyz") != std::string::npos);
        CloseLongTextForTest(ctx); // discards the edit
        IM_CHECK_NO_RET(!openWith("<p>new</p>").RawMode);
        CloseLongTextForTest(ctx);

        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", scope, "a\n\n**b**", "old"));
        snap = openWith("<video></video>");
        IM_CHECK_NO_RET(snap.DraftRestored);
        IM_CHECK_NO_RET(snap.RawMode);
        IM_CHECK_STR_EQ_NO_RET(snap.Buffer.c_str(), "<p>a</p><p><strong>b</strong></p>");
        smatchet::drafts::DraftEntry stored; // moved to the raw drafts, as the text that a save would send
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", scope, stored));
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext_html", scope, stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), snap.Buffer.c_str());
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext_html", scope, stored));

        // Underline is lost when Markdown is saved, and Save waits for the user. HTML keeps it: nothing to confirm.
        IM_CHECK_NO_RET(openWith("<p><u>new</u></p>").NeedsLossAck);
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext_html", scope, "<p><u>mine</u></p>", "<video></video>"));
        snap = openWith("<p><u>new</u></p>");
        IM_CHECK_NO_RET(snap.RawMode);
        IM_CHECK_NO_RET(!snap.NeedsLossAck);
        CloseLongTextForTest(ctx);

        // Markdown that shows markup as text looks like HTML. It stays Markdown.
        const char* literal = "<img src=x> see </b>";
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", scope, (std::string("Hello ") + literal).c_str(), literal));
        snap = openWith("<p>new</p>");
        IM_CHECK_NO_RET(snap.DraftRestored);
        IM_CHECK_NO_RET(!snap.RawMode);
        CloseLongTextForTest(ctx);

        // A raw edit kept before raw edits had a surface of their own, over an unchanged field.
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", scope, "x <b>a</b>", "<video></video>"));
        snap = openWith("<video></video>");
        IM_CHECK_NO_RET(snap.RawMode);
        IM_CHECK_STR_EQ_NO_RET(snap.Buffer.c_str(), "x <b>a</b>");
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_LegacyDraftComesBackOnlyWhenOneSiteIsOpen (#2504): a draft kept before drafts named
// their tracker site could belong to any site. With two sites open it is offered on neither and stays in the
// store. With only one site open it comes back there (still saying the saved text changed when it did), and
// moves under that site, so no other site gets it later.
static void RegisterLongTextLegacyDraftOnlyWhenOneSiteIsOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_LegacyDraftComesBackOnlyWhenOneSiteIsOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", kLegacyLongTextScope, "old edit", "seed text"));
        smatchet::drafts::DraftEntry stored;

        // Two sites open: not offered, not lost.
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteB));
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().DraftRestored);
        IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), "seed text");
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", kLegacyLongTextScope, stored));

        // Only site A open: it comes back, and the saved text changed since it was typed.
        const std::vector<std::string> onlySiteA{kLongTextSiteA};
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "other text", kLongTextSiteA, onlySiteA));
        const LongTextEditorTestSnapshot adopted = SmatchetTest_GetLongTextEditorSnapshot();
        IM_CHECK_NO_RET(adopted.DraftRestored);
        IM_CHECK_NO_RET(adopted.DraftBaseChanged);
        IM_CHECK_STR_EQ_NO_RET(adopted.Buffer.c_str(), "old edit");
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "old edit");
        IM_CHECK_STR_EQ_NO_RET(stored.Base.c_str(), "seed text");
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", kLegacyLongTextScope, stored)); // moved
        CloseLongTextEditor(); // not a discard: the draft stays under site A
        ctx->Yield(3);

        // Site B alone later: the draft belongs to site A now.
        const std::vector<std::string> onlySiteB{kLongTextSiteB};
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "other text", kLongTextSiteB, onlySiteB));
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().DraftRestored);
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
        smatchet::drafts::Erase("longtext", LongTextScopeForTest(kLongTextSiteA));
    };
}

// The long-text Save of OFF-1's description, while the grid pipeline still holds it: queued, or the edit
// dispatched last. Null when neither is that Save.
static const PendingFieldEdit* LongTextSaveInPipeline() {
    for (const PendingFieldEdit& edit : g_ui.queuedFieldEdits) {
        if (edit.IssueId == "OFF-1" && edit.Field->Id == "description") {
            return &edit;
        }
    }
    if (g_ui.inFlightEdit.IssueId == "OFF-1" && g_ui.inFlightEdit.Field->Id == "description") {
        return &g_ui.inFlightEdit;
    }
    return nullptr;
}

// Leaves no trace of the case's failed Save for later cases: nothing queued or kept for the fake site, no
// banner, no cell feedback. Returns how many offline rows the Save left for the fake site (expected none).
static std::size_t ClearLongTextSaveTraces(AppController& app) {
    g_ui.queuedFieldEdits.erase(
        std::remove_if(g_ui.queuedFieldEdits.begin(), g_ui.queuedFieldEdits.end(),
                       [](const PendingFieldEdit& edit) { return edit.Target.PaneId == kLongTextOpenerPane; }),
        g_ui.queuedFieldEdits.end());
    std::vector<std::int64_t> rows;
    for (const PendingFieldEditRecord& row : app.GetPendingFieldEdits()) {
        if (row.BackendKey == kLongTextSiteA) {
            rows.push_back(row.Id);
        }
    }
    if (!rows.empty()) {
        app.DeletePendingFieldEdits(rows);
    }
    g_ui.gridEditError.clear();
    g_ui.gridEditSuccess.clear();
    g_ui.cellFeedbackByKey.erase(CellWriteKey(kLongTextSiteA, "OFF-1", "description"));
    return rows.size();
}

// OfflineFirst/LongText_SaveBindsToTheOpeningPane (#2504): the editor is hosted by the focused pane, but a
// Save goes to the pane whose cell opened it, the same site its draft was kept for. The edit that reaches
// the grid pipeline names the opener pane and its site, not the hosting pane. The target has no backend, so
// the send fails ("No tracker backend initialized.") and nothing is queued.
static void RegisterLongTextSaveBindsToTheOpeningPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_SaveBindsToTheOpeningPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        IM_CHECK_NO_RET(g_ui.focusedPane().id != kLongTextOpenerPane);
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, []() { return !g_ui.hasInFlightEdit; }));
        g_ui.inFlightEdit = PendingFieldEdit(); // only this case's Save may match below

        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return !SmatchetTest_GetLongTextEditorSnapshot().Active; }));
        const LongTextEditorTestSnapshot saved = SmatchetTest_GetLongTextEditorSnapshot();
        IM_CHECK_STR_EQ_NO_RET(saved.LastCommitTargetBackendKey.c_str(), kLongTextSiteA);
        IM_CHECK_STR_EQ_NO_RET(saved.LastCommitTargetPaneId.c_str(), kLongTextOpenerPane);

        // Kept from the Save on, not only once it fails: closing the app before the answer loses nothing (#3003).
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));

        // What reached the pipeline, past the grid loop that binds unbound edits to the hosting pane.
        IM_CHECK_NO_RET(YieldUntil(ctx, 30, []() { return LongTextSaveInPipeline() != nullptr; }));
        const PendingFieldEdit* reached = LongTextSaveInPipeline();
        if (reached != nullptr) {
            IM_CHECK_STR_EQ_NO_RET(reached->Target.PaneId.c_str(), kLongTextOpenerPane);
            IM_CHECK_STR_EQ_NO_RET(reached->Target.BackendKey.c_str(), kLongTextSiteA);
        }

        // The send fails for want of a backend; wait for it to settle, then leave nothing behind.
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, []() {
            return !g_ui.hasInFlightEdit &&
                   std::none_of(g_ui.queuedFieldEdits.begin(), g_ui.queuedFieldEdits.end(),
                                [](const PendingFieldEdit& edit) { return edit.Target.PaneId == kLongTextOpenerPane; });
        }));
        IM_CHECK_NO_RET(ClearLongTextSaveTraces(*app) == 0);

        // The text was not saved, so it is kept (#3003) and the next open of the field puts it back.
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));
        IM_CHECK_NO_RET(stored.Text.find("abc") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(stored.Base.c_str(), "seed text");
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().DraftRestored);
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.find("abc") != std::string::npos);
        CloseLongTextForTest(ctx);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", LongTextScopeForTest(kLongTextSiteA), stored));

        // A save that went through erases its own text only, not one typed since.
        PendingFieldEdit done;
        done.LongTextDraftScope = LongTextScopeForTest(kLongTextSiteA);
        done.Values = {"first"};
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", done.LongTextDraftScope, "second", "seed text"));
        EraseSavedLongTextDraft(done);
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", done.LongTextDraftScope, stored));
        KeepUnsavedLongTextEdit(done); // refused: the newer text stays
        IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", done.LongTextDraftScope, stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "second");
        done.Values = {"second"};
        EraseSavedLongTextDraft(done);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", done.LongTextDraftScope, stored));

        // A kept text that the field holds by now is done with: it must not come back over a later change.
        IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", done.LongTextDraftScope, "seed text", "older text"));
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().DraftRestored);
        IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", done.LongTextDraftScope, stored));
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_WindowsLineEndingsAreNoEdit (#3001): text with "\r\n" line ends is loaded once and is not an
// edit by itself; what is typed goes in where the caret is.
static void RegisterLongTextWindowsLineEndings(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_WindowsLineEndingsAreNoEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "one\r\ntwo", kLongTextSiteA));
        IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), "one\ntwo");
        IM_CHECK_NO_RET(!SmatchetTest_GetLongTextEditorSnapshot().Dirty);
        ctx->Yield(4);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End); // the start of the last line
        ctx->KeyPress(ImGuiKey_End);
        ctx->Yield(2);
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));
        IM_CHECK_STR_EQ_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.c_str(), "one\ntwoabc");
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_TypingDoesNotConvertPerKey (#3004): the round trip through the tracker's format, which takes
// 15-28 ms for a long text, runs when typing pauses and not for every key; the pause does bring it up to date.
static void RegisterLongTextTypingDoesNotConvertPerKey(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_TypingDoesNotConvertPerKey");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, "seed text", kLongTextSiteA));
        ctx->Yield(4);
        const int runsAtOpen = SmatchetTest_GetLongTextEditorSnapshot().RoundTripRuns;
        IM_CHECK_NO_RET(runsAtOpen >= 1);
        constexpr int kKeys = 20;
        for (int i = 0; i < kKeys; ++i) {
            ctx->KeyChars("a");
        }
        const int whileTyping = SmatchetTest_GetLongTextEditorSnapshot().RoundTripRuns - runsAtOpen;
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.find(std::string(kKeys, 'a')) !=
                        std::string::npos);
        IM_CHECK_NO_RET(whileTyping < kKeys / 2);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        IM_CHECK_NO_RET(YieldUntil(ctx, 100000, [&]() {
            return SmatchetTest_GetLongTextEditorSnapshot().RoundTripRuns > runsAtOpen + whileTyping ||
                   std::chrono::steady_clock::now() > deadline;
        }));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().RoundTripRuns > runsAtOpen + whileTyping);
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/LongText_TooLongPasteIsRefusedWhole (#3002): a paste that does not fit the editor changes nothing,
// instead of cutting the end of the text, which Save would then write.
static void RegisterLongTextTooLongPaste(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "LongText_TooLongPasteIsRefusedWhole");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        std::string seed;
        while (seed.size() < 40 * 1024) {
            seed += "a line of the saved text\n";
        }
        seed += "the end";
        IM_CHECK_NO_RET(OpenLongTextAndWait(ctx, *app, seed.c_str(), kLongTextSiteA));
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "abc"));
        const std::string before = SmatchetTest_GetLongTextEditorSnapshot().Buffer;

        const char* const kept = ImGui::GetClipboardText();
        const std::string clipboard = kept != nullptr ? kept : "";
        ImGui::SetClipboardText(seed.c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(4);
        ImGui::SetClipboardText(clipboard.c_str());
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer == before);

        // The editor still takes a change that fits.
        IM_CHECK_NO_RET(TypeIntoLongText(ctx, "xyz"));
        IM_CHECK_NO_RET(SmatchetTest_GetLongTextEditorSnapshot().Buffer.size() == before.size() + 3);
        CloseLongTextForTest(ctx);
    };
}

// OfflineFirst/DraftStore_PersistsWithoutStopAndReloads: the draft store writes a draft to its file on its
// own worker while the app runs (so a crash keeps it), and a restart (Stop, then Start on the same file)
// brings it back. This is the worker half of the store; the map's rules (isolation, bounds, eviction, the
// file format) are doctest cases in OfflineFirstPure.test.cpp. Needs no fixture: the profile is isolated.
static void RegisterDraftStorePersistsAndReloads(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "DraftStore_PersistsWithoutStopAndReloads");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string path = smatchet::drafts::DefaultPath();
        FileContainsPoll fileHasText(path, "kept by the worker");
        // The store works on wall-clock time (a write debounce, a worker start), and the test engine runs
        // frames unthrottled, so every wait here is a deadline in seconds, not a frame count.
        const auto waitFor = [ctx](const std::function<bool()>& done) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            bool ok = done();
            while (!ok && std::chrono::steady_clock::now() < deadline) {
                ctx->Yield();
                ok = done();
            }
            return ok; // the last answer: a stateful predicate is not asked once more after the loop
        };
        IM_CHECK_NO_RET(waitFor([]() { return smatchet::drafts::IsLoaded(); }));
        smatchet::drafts::ResetForTests();
        IM_CHECK_NO_RET(smatchet::drafts::Put("comments", "UITEST|OFF-9", "kept by the worker", "its base"));

        // It reaches the disk with no Stop: the debounce is under a second, the cap two seconds.
        IM_CHECK_NO_RET(waitFor([&fileHasText]() { return fileHasText(); }));

        // A restart: nothing in memory, the file is read at Start.
        smatchet::drafts::Stop();
        smatchet::drafts::ResetForTests();
        smatchet::drafts::DraftEntry entry;
        IM_CHECK_NO_RET(!smatchet::drafts::Get("comments", "UITEST|OFF-9", entry));
        smatchet::drafts::Start(path);
        IM_CHECK_NO_RET(waitFor([]() { return smatchet::drafts::IsLoaded(); }));
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", "UITEST|OFF-9", entry));
        IM_CHECK_STR_EQ_NO_RET(entry.Text.c_str(), "kept by the worker");
        IM_CHECK_STR_EQ_NO_RET(entry.Base.c_str(), "its base");

        smatchet::drafts::ResetForTests(); // the worker is running again: it writes the empty store
    };
}

// What a script's pane.focus does (Commands/PaneCommands.cpp).
static void FocusPaneAsScriptDoes(const std::string& paneId) {
    g_ui.focusedPaneId = paneId;
    g_ui.gridPaneFocusReassigned = true;
    g_ui.requestActiveProjectFocus = true;
}

// OfflineFirst/Comments_PostBindsToTheOpeningPane (#3176): a comment typed in the Jira pane, then another tracker's
// pane takes the focus. The window comes back in that pane with the text; Post still goes to Jira.
static void RegisterCommentsPostBindsToTheOpeningPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_PostBindsToTheOpeningPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::shared_ptr<ITrackerBackend> keepJira = app->BackendShared(); // `jira` points into it
        auto* jira = dynamic_cast<smatchet_tests::FakeTrackerClient*>(keepJira.get());
        IM_CHECK_NO_RET(jira != nullptr);
        if (!jira) {
            return;
        }
        const std::string home = g_ui.focusedPaneId;
        two_tracker::GitHubPane gitHub;
        const bool opened = gitHub.Open(ctx, *app) && gitHub.LoadCatalog(ctx, *app);
        IM_CHECK_NO_RET(opened);
        const GridPane* homePane = FindGridPaneById(g_ui.gridPanes, home);
        IM_CHECK_NO_RET(homePane != nullptr);
        if (opened && homePane != nullptr) {
            ctx->WindowFocus((std::string("//") + homePane->cachedWindowName).c_str());
            const bool front = YieldUntil(ctx, 600, [&]() {
                return g_ui.focusedPaneId == home && g_ui.cfg.TrackerType == "Jira" && !app->IsSyncPendingOrActive();
            });
            const auto rows = app->GetActiveTicketsSnapshot();
            IM_CHECK_NO_RET(rows != nullptr && !rows->empty());
            const std::string issue = rows && !rows->empty() ? rows->front().id : std::string("OFF-1");
            TrackerIssueComment answer;
            answer.Id = "c-3176";
            answer.Body = "from the jira thread";
            jira->SetIssueComments(issue, {answer});
            IM_CHECK_NO_RET(front && WaitForOnline(ctx, *app));
            ctx->Yield(5);
            IM_CHECK_NO_RET(OpenFieldViewerForField(*app, MakeTicketWithHistory(issue.c_str(), "x"), "comments"));
            IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
            ctx->KeyChars("for the jira issue");
            ctx->Yield(2);
            const std::size_t jiraBefore = jira->AddCommentCallCount();
            const std::size_t jiraLoadsBefore = jira->FetchIssueCommentsCalls();

            gitHub.Client()->EnableCollaboration(true); // it would take the comment
            FocusPaneAsScriptDoes(gitHub.Id());
            answer.Body = "after the focus change"; // the load at open saved the first body already
            jira->SetIssueComments(issue, {answer});
            gitHub.Client()->SetSupportsAttachments(false);
            IM_CHECK_NO_RET(YieldUntil(ctx, 120, [&]() { return ctx->ItemExists("//$FOCUSED/Keep editing"); }));
            IM_CHECK_NO_RET(g_ui.focusedPaneId == gitHub.Id());
            IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
            ctx->Yield(3);
            const CommentsModalSnapshot kept = GetCommentsModalSnapshotForTests();
            IM_CHECK_STR_EQ_NO_RET(kept.PostDraft.c_str(), "for the jira issue");
            IM_CHECK_NO_RET(kept.PostEnabled);
            IM_CHECK_NO_RET(kept.TakesFiles); // asked of the opening pane's tracker
            const ImGuiWindow* viewer = TopModal();
            IM_CHECK_NO_RET(viewer != nullptr);
            if (viewer != nullptr) {
                ctx->SetRef(viewer->ID);
                ctx->ItemClick("**/##CommentsPostBox");
            }
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, 600, []() {
                const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
                return !snap.PostInFlight && snap.PostDraft.empty();
            }));
            IM_CHECK_NO_RET(jira->AddCommentCallCount() == jiraBefore + 1);
            IM_CHECK_NO_RET(gitHub.Client()->AddCommentCallCount() == 0);
            // The reload that follows the post asks the opening pane's tracker too.
            IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&]() {
                return jira->FetchIssueCommentsCalls() > jiraLoadsBefore &&
                       !GetCommentsModalSnapshotForTests().FetchInFlight;
            }));
            IM_CHECK_NO_RET(gitHub.Client()->FetchIssueCommentsCalls() == 0);
            // ...and saves the thread with the opening pane's ticket.
            const PendingActionTarget homeTarget = app->LatchPendingActionTargetForPane(home);
            IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&]() {
                const auto saved = app->TicketsSnapshotForTarget(homeTarget);
                return saved && std::any_of(saved->begin(), saved->end(), [&issue](const CachedTicket& ticket) {
                           return ticket.id == issue &&
                                  ticket.GetFieldRichValue(kCommentThreadRichKey).find("after the focus change") !=
                                      std::string::npos;
                       });
            }));
            if (jira->AddCommentCallCount() == jiraBefore + 1) {
                IM_CHECK_STR_EQ_NO_RET(jira->AddCommentCalls().back().IssueKey.c_str(), issue.c_str());
                IM_CHECK_STR_EQ_NO_RET(jira->AddCommentCalls().back().Body.c_str(), "for the jira issue");
            }
            CloseCommentsViewer(ctx);
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

// OfflineFirst/Comments_DiscardedTemplateLeavesTheKeptDraft (#3242): a comment opened from a template does not show the
// kept draft, so discarding the template's text must not throw that draft away.
static void RegisterCommentsDiscardedTemplateLeavesDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_DiscardedTemplateLeavesTheKeptDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::string scope = CommentsDraftScopeForTest(*app, "OFF-1");
        smatchet::drafts::Put("comments", scope, "typed yesterday");
        OpenCommentsModal(*app, "OFF-1", "template text", CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "template text");
        CloseCommentsViewer(ctx); // discards
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", scope, stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "typed yesterday");
        smatchet::drafts::Erase("comments", scope);
    };
}

// OfflineFirst/Comments_ClosingWhilePostingKeepsTheText (#3241): while a post runs, Esc closes the window without
// asking to discard a comment that is already on its way. The post then fails: the text is there at the next open.
static void RegisterCommentsCloseWhilePosting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_ClosingWhilePostingKeepsTheText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SMATCHET_INPUT_CASE_PREAMBLE(ctx, app);
        const std::shared_ptr<ITrackerBackend> keep = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(keep.get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        const std::string scope = CommentsDraftScopeForTest(*app, "OFF-1");
        smatchet::drafts::Erase("comments", scope);
        std::promise<void> release;
        fake->EnqueueAddCommentResult(TrackerErrorInvalidRequest("comment refused"));
        fake->HoldAddComment(release.get_future().share());
        const std::size_t before = fake->AddCommentCallCount();
        // A template sent as it is: nothing typed, so nothing was kept yet.
        OpenCommentsModal(*app, "OFF-1", "template text", CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        ctx->Yield(2);
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PostEnabled);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        const bool posting = YieldUntil(ctx, 600, [&]() { return fake->AddCommentCallCount() == before + 1; });
        IM_CHECK_NO_RET(posting);
        ctx->KeyPress(ImGuiKey_Escape); // leaves the box, if it still has the caret
        ctx->Yield(2);
        if (GetFieldViewerSnapshotForTests().Active) {
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
        fake->HoldAddComment(std::shared_future<void>());
        release.set_value();
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&]() { return smatchet::drafts::Get("comments", scope, stored); }));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "template text");
        IM_CHECK_NO_RET(OpenFieldViewerForField(*app, MakeTicketWithHistory("OFF-1", "x"), "comments"));
        IM_CHECK_NO_RET(WaitForComposerCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "template text");
        CloseCommentsViewer(ctx);
        smatchet::drafts::Erase("comments", scope);
    };
}

#undef SMATCHET_INPUT_CASE_PREAMBLE

extern "C" void SmatchetRegisterFieldViewerModalTests(ImGuiTestEngine* engine) {
    RegisterFieldViewerHistoryOpensAndEscCloses(engine);
    RegisterFieldViewerUnknownFieldRejected(engine);
    RegisterFieldViewerHistoryReplacesComments(engine);
    RegisterFieldViewerHeightsFollowTheFont(engine);
    RegisterQueuedCommentCodeScrolls(engine);
    RegisterCommentsUserOpenPutsCaretInPostBox(engine);
    RegisterCommentsProgrammaticOpenLeavesKeyboard(engine);
    RegisterCommentsEscKeepsTypedText(engine);
    RegisterCommentsDiscardConfirmKeysKeep(engine);
    RegisterCommentsTitleBarCloseKeepsDraft(engine);
    RegisterCommentsBlankBoxCannotPost(engine);
    RegisterCommentsEscInEmptyBoxClosesInOnePress(engine);
    RegisterCommentsEscOnSpacesOnlyBoxLeavesThenAsks(engine);
    RegisterCommentsCtrlEnterPosts(engine);
    RegisterCommentsEscOnFilledBoxOnlyLeaves(engine);
    RegisterCommentsTemplateOpenKeepsPrefill(engine);
    RegisterCommentsOtherIssueStartsEmpty(engine);
    RegisterCommentsPostButtonNamesKey(engine);
    RegisterLongTextUntouchedEscCloses(engine);
    RegisterLongTextEscWithTextAsksAndKeeps(engine);
    RegisterLongTextFormatKeys(engine);
    RegisterLongTextCancelAsksDiscardCloses(engine);
    RegisterLongTextTitleBarCloseKeepsText(engine);
    RegisterCommentsDraftSurvivesReplace(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterLongTextDictationGoesInAtTheCaret(engine);
    RegisterLongTextDictationKeepsTheEnd(engine);
    RegisterLongTextDictationIgnoresLastSelection(engine);
    RegisterLongTextDictationWaits(engine);
    RegisterCommentsDictatedTextIsKept(engine);
#endif
    RegisterCommentsReopenWhilePostingClears(engine);
    RegisterCommentsDiscardErasesDraft(engine);
    RegisterCommentsPostBindsToTheOpeningPane(engine);
    RegisterCommentsDiscardedTemplateLeavesDraft(engine);
    RegisterCommentsCloseWhilePosting(engine);
    RegisterLongTextDraftComesBack(engine);
    RegisterLongTextDraftStaysOnItsTrackerSite(engine);
    RegisterLongTextDraftKeepsItsMode(engine);
    RegisterLongTextLegacyDraftOnlyWhenOneSiteIsOpen(engine);
    RegisterLongTextSaveBindsToTheOpeningPane(engine);
    RegisterLongTextWindowsLineEndings(engine);
    RegisterLongTextTooLongPaste(engine);
    RegisterLongTextTypingDoesNotConvertPerKey(engine);
    RegisterDraftStorePersistsAndReloads(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
