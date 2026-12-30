// Bucket-E (ImGui Test Engine) for the comments window's attachments — plan input-ux-w3-attachments-drop-paste
// § Verification (S7b). The cases need the offline-first fixture backend (the script sets it): they fail when the
// fixture is asked for and its backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is unset.
//
// Run: bash scripts/dev/test-ui-attachment-comments.sh (UI_TEST_FILTER=AttachmentComments).

#include "AppController.h"
#include "ClipboardAttachmentSource.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/CacheBackendKeyPure.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "GridContextDepsAdapter.h"
#include "ITrackerCollaboration.h"
#include "MainThreadDispatcher.h"
#include "PendingActionTypes.h"
#include "SmatchetCommentsModalUi.h"
#include "ToastHistoryTestHelpers.h"
#include "Types/ConnectivityTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUiSession.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const char* kIssue = "OFF-1";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// The fixture backend, a writable profile, an online tracker and no draft left by an earlier case. Restores what it
// changed when the case ends.
class CommentsFixture {
  public:
    explicit CommentsFixture(ImGuiTestContext* ctx) : app_(SmatchetActiveUiTestAppController()) {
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
        smatchet::drafts::ResetForTests();
        online_ = WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable);
        IM_CHECK_NO_RET(online_);
    }
    ~CommentsFixture() {
        if (fake_ != nullptr) {
            fake_->SetSupportsAttachments(attachmentsBefore_);
        }
    }
    CommentsFixture(const CommentsFixture&) = delete;
    CommentsFixture& operator=(const CommentsFixture&) = delete;

    bool Ready() const { return fake_ != nullptr && online_; }
    // Probes until the app reports `want`.
    bool WaitForConnectivity(ImGuiTestContext* ctx, TrackerConnectivityState want) {
        return YieldUntil(
            ctx,
            [this, want] {
                const bool there = app_->GetLastTrackerConnectivityState() == want;
                if (!there) {
                    app_->RequestTrackerProbeNow();
                }
                return there;
            },
            600);
    }
    AppController& App() { return *app_; }
    smatchet_tests::FakeTrackerClient& Fake() { return *fake_; }
    std::string DraftScope() const { return app_->FocusedCacheBackendKey() + "|" + kIssue; }

  private:
    AppController* app_;
    std::shared_ptr<ITrackerBackend> backend_;
    smatchet_tests::FakeTrackerClient* fake_ = nullptr;
    bool attachmentsBefore_ = true;
    bool online_ = false;
    smatchet_tests::ScopedFakeNetworkReset networkReset_;
    BucketE::UiTestWriteScope writable_; // the fresh profile is read-only, which disables the post box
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

// Opens the window with the caret in the post box and `text` typed.
bool OpenAndType(ImGuiTestContext* ctx, AppController& app, const char* text) {
    OpenCommentsModal(app, kIssue, std::string(), CommentsOpenFocus::Composer);
    IM_CHECK_RETV(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60), false);
    ctx->KeyChars(text);
    ctx->Yield(2);
    return true;
}

// Closes the window from wherever a case left it: answers the discard question when it is up, else presses Esc.
void CloseComments(ImGuiTestContext* ctx) {
    for (int i = 0; i < 6 && GetFieldViewerSnapshotForTests().Active; ++i) {
        if (!ClickInTopModal(ctx, "Discard comment")) {
            ctx->KeyPress(ImGuiKey_Escape);
        }
        ctx->Yield(3);
    }
    if (GetFieldViewerSnapshotForTests().Active) {
        ctx->LogError("comments window still open after the close sequence");
    }
}

// A comment the tracker refuses keeps its text in the box and in the kept draft, so nothing typed is lost.
void RegisterRefusedPostKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_RefusedKeepsTextAndDraft");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        if (!OpenAndType(ctx, fx.App(), "refused comment")) {
            CloseComments(ctx);
            return;
        }
        fx.Fake().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Comment body is not valid"));
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       !GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "refused comment");
        smatchet::drafts::DraftEntry kept;
        IM_CHECK_NO_RET(smatchet::drafts::Get("comments", fx.DraftScope(), kept));
        IM_CHECK_STR_EQ_NO_RET(kept.Text.c_str(), "refused comment");
        CloseComments(ctx);
    };
}

// The result of the comments load ends "Loading". It must survive a UI thread that stalls long enough for the queue of
// posted work to overflow, or the window waits for ever with no Retry.
void RegisterLoadSurvivesQueueOverflow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Load_SurvivesAQueueOverflow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        MainThreadDispatcher& queue = fx.App().mainThreadDispatcher;
        const std::size_t waitingBefore = queue.QueueLen();
        OpenCommentsModal(fx.App(), kIssue, std::string(), CommentsOpenFocus::Composer);
        // No Yield from here to the overflow: nothing drains the queue, as on a stalled UI thread. The load is over
        // once the queue has grown and then stayed the same for a while: it may post a saved copy before its result.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::size_t waiting = queue.QueueLen();
        int quietPolls = 0;
        while ((waiting <= waitingBefore || quietPolls < 25) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const std::size_t now = queue.QueueLen();
            quietPolls = now == waiting ? quietPolls + 1 : 0;
            waiting = now;
        }
        IM_CHECK_NO_RET(queue.QueueLen() > waitingBefore);
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().FetchInFlight);
        const std::uint64_t droppedBefore = queue.DroppedTaskCount();
        for (std::size_t i = 0; i <= MainThreadDispatcher::kMaxQueueSize; ++i) {
            queue.PostToMainThread([] {});
        }
        IM_CHECK_NO_RET(queue.DroppedTaskCount() > droppedBefore);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().FetchInFlight; }));
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().FetchFailed);
        CloseComments(ctx);
    };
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
        const ghc::filesystem::path p = dir / ("smatchet_uitest_comment_" + std::to_string(rd()) + "_" + stem);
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

// A clipboard the test controls: the probe answers what it is told, and a read returns the set result.
class FakeClipboard : public smatchet::IClipboardAttachmentSource {
  public:
    FakeClipboard(smatchet::ClipboardAttachmentProbe probe, smatchet::ClipboardReadResult result,
                  std::shared_future<void> gate = std::shared_future<void>())
        : probe_(probe), result_(std::move(result)), gate_(std::move(gate)) {}
    smatchet::ClipboardAttachmentProbe Probe() const override { return probe_; }
    // On the staging worker: a set gate keeps the file "being prepared" until the test opens it.
    smatchet::ClipboardReadResult Read(const smatchet::ClipboardReadLimits&) override {
        if (gate_.valid()) {
            gate_.wait();
        }
        return result_;
    }

  private:
    smatchet::ClipboardAttachmentProbe probe_;
    smatchet::ClipboardReadResult result_;
    std::shared_future<void> gate_;
};

// Puts the real clipboard back when the case ends.
struct RestoreClipboard {
    AppController& App;
    ~RestoreClipboard() { App.SetClipboardAttachmentSourceForTests(smatchet::MakePlatformClipboardAttachmentSource()); }
};

// A point inside the comments window, above the post box: on the thread, not on the composer.
bool PointOnThread(ImVec2& at) {
    ImGuiWindow* window = TopModal();
    if (window == nullptr) {
        return false;
    }
    at = ImVec2(window->Pos.x + window->Size.x * 0.5f, window->Pos.y + window->Size.y * 0.3f);
    return true;
}

// Drops `path` on the thread and waits for its chip.
bool DropOnThread(ImGuiTestContext* ctx, const std::string& path, std::size_t expectFiles) {
    ImVec2 at;
    IM_CHECK_RETV(PointOnThread(at), false);
    smatchet::ui::PostFileDrop({path}, at.x, at.y);
    IM_CHECK_RETV(YieldUntil(ctx,
                             [expectFiles] {
                                 const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
                                 return snap.AttachedFiles == expectFiles && snap.PreparingFiles == 0;
                             }),
                  false);
    return true;
}

bool KeptChips(const CommentsFixture& fx, std::string& out) {
    smatchet::drafts::DraftEntry kept;
    if (!smatchet::drafts::Get("comments_attachments", fx.DraftScope(), kept)) {
        return false;
    }
    out = kept.Text;
    return true;
}

// A drop anywhere on the window (here on the thread, away from the post box) attaches the file to the comment being
// written, keeps it with the draft, and opens nothing behind the window.
void RegisterDropOnThreadAddsChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Drop_OnThreadAddsAChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("dropped.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        g_ui.showPlanDocViewer = false;
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        ctx->Yield(2);
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("dropped.txt") != std::string::npos);
        CloseComments(ctx); // only a file: Esc asks, and the close answers Discard comment
        IM_CHECK_NO_RET(!KeptChips(fx, kept));
    };
}

// On a tracker without attachments a drop is still taken (nothing opens behind the window) and answered with a toast.
void RegisterDropUnsupported(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Drop_TrackerWithoutAttachmentsSaysSo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(false);
        g_ui.showPlanDocViewer = false;
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        ImVec2 at;
        IM_CHECK_NO_RET(PointOnThread(at));
        smatchet::ui::PostFileDrop({"C:/x/notes.md"}, at.x, at.y);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [] { return toast_ui_test::FindToast("does not accept attachments") != nullptr; }, 30));
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        toasts.DismissAllLive();
        CloseComments(ctx);
    };
}

// Ctrl+V in the post box: copied files become a chip and the text is left alone; with text on the clipboard no chip
// appears.
void RegisterPasteFiles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Paste_FilesAddAChipTextDoesNot");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile copied("copied.txt", "hello");
        IM_CHECK_NO_RET(!copied.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        RestoreClipboard restore{fx.App()};
        smatchet::ClipboardAttachmentProbe textProbe;
        textProbe.HasText = true;
        textProbe.HasFiles = true; // text wins
        fx.App().SetClipboardAttachmentSourceForTests(
            std::make_unique<FakeClipboard>(textProbe, smatchet::ClipboardReadResult{}));
        if (!OpenAndType(ctx, fx.App(), "see attached")) {
            CloseComments(ctx);
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(10);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));

        smatchet::ClipboardAttachmentProbe filesProbe;
        filesProbe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        fx.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(filesProbe, files));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().AttachedFiles == 1; }));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "see attached");
        CloseComments(ctx);
    };
}

// Posting a comment with a file uploads the file, then posts the comment; the box, the chips and both kept drafts
// are cleared.
void RegisterPostWithFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_UploadsTheFileThenTheComment");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("report.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        if (!OpenAndType(ctx, fx.App(), "with a file")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->SetRef(TopModal()->ID);
        ctx->ItemClick("**/Post Comment");
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       !GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        // The result was applied on this thread after the worker finished, so the worker's lists are settled.
        IM_CHECK_NO_RET(!fx.Fake().UploadAttachmentCalls().empty());
        if (!fx.Fake().UploadAttachmentCalls().empty()) {
            IM_CHECK_STR_EQ_NO_RET(fx.Fake().UploadAttachmentCalls().back().IssueKey.c_str(), kIssue);
        }
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(snap.PostDraft.empty());
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles, static_cast<std::size_t>(0));
        std::string kept;
        IM_CHECK_NO_RET(!KeptChips(fx, kept));
        smatchet::drafts::DraftEntry text;
        IM_CHECK_NO_RET(!smatchet::drafts::Get("comments", fx.DraftScope(), text));
        CloseComments(ctx);
    };
}

// A file the tracker refuses stops the post: the comment is not posted, the toast names the file, and the text and
// the file stay for another try.
void RegisterRefusedFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_RefusedFileKeepsTextAndChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("refused.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        if (!OpenAndType(ctx, fx.App(), "file refused")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        fx.Fake().EnqueueUploadAttachmentResult(TrackerErrorInvalidRequest("File too large", 413));
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->SetRef(TopModal()->ID);
        ctx->ItemClick("**/Post Comment");
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [] {
                return !GetCommentsModalSnapshotForTests().PostInFlight &&
                       toast_ui_test::FindToast("refused.txt") != nullptr;
            },
            600));
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "file refused");
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles, static_cast<std::size_t>(1));
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept) && kept.find("refused.txt") != std::string::npos);
        toasts.DismissAllLive();
        CloseComments(ctx);
    };
}

// Two files, the first uploaded and the second refused: the comment is not posted, the uploaded file is forgotten
// (it is on the issue now), and only the refused one stays as a chip and in the kept list.
void RegisterPartlyRefused(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_SecondFileRefusedKeepsOnlyIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile first("first.txt", "one");
        const TempFile second("second.txt", "two two");
        IM_CHECK_NO_RET(!first.Path().empty() && !second.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        if (!OpenAndType(ctx, fx.App(), "two files")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, first.Path(), 1));
        IM_CHECK_NO_RET(DropOnThread(ctx, second.Path(), 2));
        fx.Fake().EnqueueUploadAttachmentResult(TrackerError::Ok());
        fx.Fake().EnqueueUploadAttachmentResult(TrackerErrorInvalidRequest("File too large", 413));
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->SetRef(TopModal()->ID);
        ctx->ItemClick("**/Post Comment");
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [] {
                return !GetCommentsModalSnapshotForTests().PostInFlight &&
                       toast_ui_test::FindToast("second.txt") != nullptr;
            },
            600));
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "two files");
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles, static_cast<std::size_t>(1));
        ctx->Yield(2);
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("second.txt") != std::string::npos);
        IM_CHECK_NO_RET(kept.find("first.txt") == std::string::npos);
        toasts.DismissAllLive();
        CloseComments(ctx);
    };
}

// Files are kept with the comment's draft: closed by another viewer replacing it and opened again, the window shows
// them again once they have been checked.
void RegisterChipsComeBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Draft_FilesComeBackOnReopen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("kept.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        if (!OpenAndType(ctx, fx.App(), "kept with a file")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        ctx->Yield(2);
        OpenCommentsModal(fx.App(), "OFF-2"); // replaces the window: the plain close keeps the draft
        ctx->Yield(3);
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "kept with a file");
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().FailedFiles, static_cast<std::size_t>(0));
        CloseComments(ctx);
    };
}

// A kept file that is no longer in the store comes back as a failed chip saying so, and the comment can still be
// posted without it.
void RegisterGoneFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Draft_GoneFileSaysSo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        smatchet::drafts::Put("comments", fx.DraftScope(), "the file went away");
        // The kept list's format is a queued create's (IssueDraftHelpers::ToJson) with only its attachments filled.
        smatchet::drafts::Put("comments_attachments", fx.DraftScope(),
                              "{\"attachments\":[{\"absPath\":\"\",\"fileName\":\"gone.txt\",\"sha256\":\"\","
                              "\"sizeBytes\":5,\"stagedId\":\"00000000000000000000000000000000\"}]}");
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.FailedFiles == 1 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        ctx->SetRef(TopModal()->ID);
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->ItemClick("**/Post Comment");
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       !GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        // A post that went through clears the failed chip with the text.
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().FailedFiles, static_cast<std::size_t>(0));
        CloseComments(ctx);
    };
}

// Esc on a comment whose only content is a file asks before discarding, as it does for typed text.
void RegisterEscAsksWithOnlyFiles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Esc_AsksWhenOnlyFilesAreAttached");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("only.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(ClickInTopModal(ctx, "Keep editing"));
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(1));
        CloseComments(ctx);
    };
}

// The newest toast whose title is `title`, or an empty string.
std::string LastToast(const char* title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        if (it->Title == title) {
            return it->Message;
        }
    }
    return std::string();
}

bool FileExists(const std::string& path) {
    std::error_code ec;
    return !path.empty() && ghc::filesystem::exists(ghc::filesystem::path(path), ec);
}

// Opens the gate of a held post, or of a held clipboard read, when the case ends, a failed check included.
struct OpenGate {
    std::promise<void>& Gate;
    bool Opened = false;
    void Open() {
        if (!Opened) {
            Opened = true;
            Gate.set_value();
        }
    }
    ~OpenGate() { Open(); }
};

// Discard throws the comment's files away: the app's staged copy is deleted (the user's own file is not touched).
void RegisterDiscardDeletesCopy(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Discard_DeletesTheStagedCopy");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("discarded.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        const std::string copy = snap.AttachedPaths.empty() ? std::string() : snap.AttachedPaths.front();
        IM_CHECK_NO_RET(FileExists(copy));
        CloseComments(ctx); // Esc asks; the close answers Discard comment
        IM_CHECK_NO_RET(YieldUntil(ctx, [&copy] { return !FileExists(copy); }));
        IM_CHECK_NO_RET(FileExists(dropped.Path()));
    };
}

// Shift+Insert pastes copied files as Ctrl+V does.
void RegisterPasteShiftInsert(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Paste_ShiftInsertAddsAChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile copied("shifted.txt", "hello");
        IM_CHECK_NO_RET(!copied.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        RestoreClipboard restore{fx.App()};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        fx.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(probe, files));
        if (!OpenAndType(ctx, fx.App(), "shift insert")) {
            CloseComments(ctx);
            return;
        }
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Insert);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().AttachedFiles == 1; }));
        CloseComments(ctx);
    };
}

// While a pasted file is being prepared the comment cannot be posted (Ctrl+Enter sends nothing); once it is ready,
// it can.
void RegisterPreparingWaits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_WaitsWhileAFileIsPrepared");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile copied("slow.txt", "hello");
        IM_CHECK_NO_RET(!copied.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        RestoreClipboard restore{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        fx.App().SetClipboardAttachmentSourceForTests(
            std::make_unique<FakeClipboard>(probe, files, gate.get_future().share()));
        if (!OpenAndType(ctx, fx.App(), "wait for it")) {
            CloseComments(ctx);
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().PreparingFiles == 1; }));
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(10);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostInFlight);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       !GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        CloseComments(ctx);
    };
}

// A drop while the comment is being posted is answered with the wait toast and adds nothing: the post has already
// taken the file list.
void RegisterDropWhilePosting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Drop_WhilePostingSaysWait");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("late.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        if (!OpenAndType(ctx, fx.App(), "held post")) {
            CloseComments(ctx);
            return;
        }
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        SmatchetToastManager::Instance().ClearHistory();
        ImVec2 at;
        IM_CHECK_NO_RET(PointOnThread(at));
        smatchet::ui::PostFileDrop({dropped.Path()}, at.x, at.y);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Attachments").empty(); }, 30));
        IM_CHECK_NO_RET(LastToast("Attachments").find("wait until the send finishes") != std::string::npos);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().PostInFlight; }, 600));
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

std::string KeptComment(const std::string& scope) {
    smatchet::drafts::DraftEntry entry;
    return smatchet::drafts::Get("comments", scope, entry) ? entry.Text : std::string();
}

// The pane's site key becomes more precise while a comment from an earlier open is being posted: its result still finds
// the kept text it was sent from, so nothing invites posting it twice. The draft follows the key afterwards, but never
// over another one that waits there.
void RegisterKeyChangeWhilePosting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "SiteKeyChange_WhilePostingKeepsTheDraftWithIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        GridContextDepsAdapter deps(fx.App());
        const std::string before = deps.CacheBackendKey();
        const std::string known = smatchet::cache_keys::CacheBackendKeyKind(before) + "@known.example.com";
        const std::string early = smatchet::cache_keys::CacheBackendKeyKind(before);
        const std::string earlyScope = early + "|" + kIssue;
        const std::string knownScope = known + "|" + kIssue;
        deps.SetCacheBackendKey(early);
        ctx->Yield(2);
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        if (OpenAndType(ctx, fx.App(), "held post")) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return fx.Fake().AddCommentCallCount() == postsBefore + 1; }, 600));
            OpenCommentsModal(fx.App(), "OFF-2"); // closes it while the post runs
            ctx->Yield(3);
            OpenCommentsModal(fx.App(), kIssue);
            ctx->Yield(3);
            deps.SetCacheBackendKey(known);
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PaneKey.c_str(), known.c_str());
            IM_CHECK_STR_EQ_NO_RET(KeptComment(earlyScope).c_str(), "held post");
            IM_CHECK_STR_EQ_NO_RET(KeptComment(knownScope).c_str(), "");
        }
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return KeptComment(earlyScope).empty(); }, 600));
        fx.Fake().HoldAddComment(std::shared_future<void>());
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptComment(knownScope).c_str(), "");
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);

        // No post runs any more: the text typed next moves along.
        for (const bool otherWaits : {false, true}) {
            deps.SetCacheBackendKey(early);
            ctx->Yield(2);
            if (OpenAndType(ctx, fx.App(), "next one")) {
                const std::string other = otherWaits ? "another draft" : "";
                smatchet::drafts::Put("comments", knownScope, other);
                deps.SetCacheBackendKey(known);
                ctx->Yield(3);
                IM_CHECK_STR_EQ_NO_RET(KeptComment(knownScope).c_str(), otherWaits ? other.c_str() : "next one");
                IM_CHECK_STR_EQ_NO_RET(KeptComment(earlyScope).c_str(), otherWaits ? "next one" : "");
            }
            CloseComments(ctx);
            smatchet::drafts::Erase("comments", knownScope);
            smatchet::drafts::Erase("comments", earlyScope);
        }
        deps.SetCacheBackendKey(before);
        ctx->Yield(2);
    };
}

// Posts the comment with one dropped file and holds it in flight after the upload; returns the staged copy's path.
std::string PostHeldWithFile(ImGuiTestContext* ctx, CommentsFixture& fx, const std::string& path,
                             bool heldAtUpload = false) {
    if (!OpenAndType(ctx, fx.App(), "posting while closed")) {
        return std::string();
    }
    IM_CHECK_RETV(DropOnThread(ctx, path, 1), std::string());
    const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
    const std::string copy = snap.AttachedPaths.empty() ? std::string() : snap.AttachedPaths.front();
    const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
    const std::size_t uploadsBefore = fx.Fake().UploadAttachmentCallCount();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    // Held at the upload (the file still in flight) or at the comment (the file already sent).
    IM_CHECK_RETV(YieldUntil(
                      ctx,
                      [&fx, postsBefore, uploadsBefore, heldAtUpload] {
                          return heldAtUpload ? fx.Fake().UploadAttachmentCallCount() == uploadsBefore + 1
                                              : fx.Fake().AddCommentCallCount() == postsBefore + 1;
                      },
                      600),
                  std::string());
    // Closed by another viewer while the post runs (the draft is kept), then opened again on this issue.
    OpenCommentsModal(fx.App(), "OFF-2");
    ctx->Yield(3);
    OpenCommentsModal(fx.App(), kIssue);
    IM_CHECK_RETV(YieldUntil(ctx,
                             [] {
                                 const CommentsModalSnapshot reopened = GetCommentsModalSnapshotForTests();
                                 return reopened.PreparingFiles == 0 && reopened.HeldByPostFiles == 1;
                             }),
                  std::string());
    IM_CHECK_RETV(GetCommentsModalSnapshotForTests().AttachedFiles == 0, std::string());
    return copy;
}

// Reopened while its post is still running, the comment does not offer the post's file again; when the post lands,
// the file is gone from the window and from the kept list.
void RegisterReopenWhilePosting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Reopen_WhilePostingHoldsItsFiles");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("inflight.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        SmatchetToastManager::Instance().ClearHistory();
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        const std::string copy = PostHeldWithFile(ctx, fx, dropped.Path());
        IM_CHECK_NO_RET(!copy.empty());
        // The box holds the posted text again: Ctrl+Enter must not post it a second time.
        OpenCommentsModal(fx.App(), kIssue, std::string(), CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "posting while closed");
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostEnabled);
        const std::size_t posts = fx.Fake().AddCommentCallCount();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(10);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostInFlight);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), posts);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Posted").empty(); }, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().HeldByPostFiles == 0; }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        ctx->Yield(2);
        std::string kept;
        IM_CHECK_NO_RET(!KeptChips(fx, kept));
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Opening the window only reads the thread, so a sync's newer row may still replace the ticket's; the read after the
// user's own post counts as an edit, so a sync answered before the post does not take the comment out of the grid.
void RegisterOwnPostCountsAsEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_OwnCommentCountsAsAnEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        TrackerIssueComment comment;
        comment.Id = "own-post-1";
        comment.Body = "from a colleague";
        fx.Fake().SetIssueComments(kIssue, {comment}); // new to the ticket, so the load below writes it to the row
        SmatchetToastManager::Instance().ClearHistory();
        const std::uint64_t mark = fx.App().MarkUserEditsForTest();
        if (!OpenAndType(ctx, fx.App(), "my own comment")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return !snap.FetchInFlight && !snap.FetchFailed && snap.CommentCount == 1;
        }));
        IM_CHECK_NO_RET(!fx.App().UserEditedSinceForTest(kIssue, mark));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Posted").empty(); }, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().FetchInFlight; }, 600));
        IM_CHECK_NO_RET(fx.App().UserEditedSinceForTest(kIssue, mark));
        // The next load is a plain read again.
        CloseComments(ctx);
        const std::uint64_t later = fx.App().MarkUserEditsForTest();
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GetCommentsModalSnapshotForTests().FetchInFlight; }, 600));
        IM_CHECK_NO_RET(!fx.App().UserEditedSinceForTest(kIssue, later));
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Discarding the reopened comment while its post still runs lets the post finish: the post owns its files, and its
// result lands on a closed window without harm.
void RegisterDiscardWhilePosting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Reopen_DiscardLetsThePostFinish");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("owned.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        SmatchetToastManager::Instance().ClearHistory();
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, dropped.Path()).empty());
        CloseComments(ctx); // the held file counts as unsaved: Esc asks, the close answers Discard comment
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Posted").empty(); }, 600));
        IM_CHECK_NO_RET(LastToast("Comment Failed").empty());
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// The staged-copy folders under the staging root (`<root>/<stagedId>/`).
std::vector<std::string> StagedDirs(const ghc::filesystem::path& root) {
    std::vector<std::string> dirs;
    std::error_code ec;
    for (ghc::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        dirs.push_back(it->path().filename().string());
    }
    return dirs;
}

// A file still being prepared when the window closes is not kept: once its copy lands it is deleted, and the next open
// shows no chip for it.
void RegisterCloseWhilePreparing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Close_WhilePreparingDropsTheFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile known("known.txt", "hello");
        const TempFile slow("closed.txt", "hello");
        IM_CHECK_NO_RET(!known.Path().empty() && !slow.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        RestoreClipboard restore{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(slow.Path());
        fx.App().SetClipboardAttachmentSourceForTests(
            std::make_unique<FakeClipboard>(probe, files, gate.get_future().share()));
        if (!OpenAndType(ctx, fx.App(), "closed while preparing")) {
            CloseComments(ctx);
            return;
        }
        // A landed file shows where the staging root is.
        IM_CHECK_NO_RET(DropOnThread(ctx, known.Path(), 1));
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(!snap.AttachedPaths.empty());
        if (snap.AttachedPaths.empty()) {
            CloseComments(ctx);
            return;
        }
        const ghc::filesystem::path root =
            ghc::filesystem::path(snap.AttachedPaths.front()).parent_path().parent_path();
        const std::vector<std::string> before = StagedDirs(root);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().PreparingFiles == 1; }));
        OpenCommentsModal(fx.App(), "OFF-2"); // replaces the window: the plain close keeps the draft
        ctx->Yield(3);
        open.Open();
        ctx->Yield(30);
        // Every folder the copy made is gone again (folders other cases left may go too).
        IM_CHECK_NO_RET(YieldUntil(ctx, [&root, &before] {
            for (const std::string& dir : StagedDirs(root)) {
                if (std::find(before.begin(), before.end(), dir) == before.end()) {
                    return false;
                }
            }
            return true;
        }));
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot reopened = GetCommentsModalSnapshotForTests();
            return reopened.AttachedFiles == 1 && reopened.PreparingFiles == 0;
        }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().FailedFiles, static_cast<std::size_t>(0));
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept) && kept.find("closed.txt") == std::string::npos);
        CloseComments(ctx);
    };
}

// Read-only mode for the case, then back to writable (the fixture's write scope).
struct ReadOnlyForCase {
    ReadOnlyForCase() { g_ui.cfg.ReadOnlyMode = true; }
    ~ReadOnlyForCase() { g_ui.cfg.ReadOnlyMode = false; }
};

// In read-only mode a drop on the window is still taken (nothing opens behind it) and stages nothing.
void RegisterDropReadOnly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Drop_ReadOnlyStagesNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("readonly.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        g_ui.showPlanDocViewer = false;
        {
            ReadOnlyForCase readOnly;
            OpenCommentsModal(fx.App(), kIssue);
            ctx->Yield(3);
            ImVec2 at;
            IM_CHECK_NO_RET(PointOnThread(at));
            smatchet::ui::PostFileDrop({dropped.Path()}, at.x, at.y);
            ctx->Yield(10);
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            IM_CHECK_EQ_NO_RET(snap.AttachedFiles, static_cast<std::size_t>(0));
            IM_CHECK_EQ_NO_RET(snap.PreparingFiles, static_cast<std::size_t>(0));
            IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        }
        CloseComments(ctx);
    };
}

// Ctrl+V with copied files on a tracker without attachments says so and stages nothing; the text stays.
void RegisterPasteUnsupported(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Paste_TrackerWithoutAttachmentsSaysSo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile copied("unsupported.txt", "hello");
        IM_CHECK_NO_RET(!copied.Path().empty());
        fx.Fake().SetSupportsAttachments(false);
        RestoreClipboard restore{fx.App()};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        fx.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(probe, files));
        if (!OpenAndType(ctx, fx.App(), "no files here")) {
            CloseComments(ctx);
            return;
        }
        SmatchetToastManager::Instance().ClearHistory();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Attachments").empty(); }, 30));
        IM_CHECK_NO_RET(LastToast("Attachments").find("does not accept attachments") != std::string::npos);
        ctx->Yield(5);
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles + snap.PreparingFiles, static_cast<std::size_t>(0));
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "no files here");
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Reopened while its post is held, the comment keeps a file added meanwhile in the kept list beside the held one;
// when the comment is refused after its file went out, the sent file is dropped and the new one stays.
void RegisterHeldPostRefused(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Reopen_RefusedCommentKeepsTheNewFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile sent("sentfirst.txt", "hello");
        const TempFile added("addedlater.txt", "hello again");
        IM_CHECK_NO_RET(!sent.Path().empty() && !added.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        SmatchetToastManager::Instance().ClearHistory();
        fx.Fake().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Comment rejected", 400));
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, sent.Path()).empty());
        ctx->Yield(3); // the window the reopen replaced still takes the pointer for a frame
        IM_CHECK_NO_RET(DropOnThread(ctx, added.Path(), 1));
        ctx->Yield(2);
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("sentfirst.txt") != std::string::npos);
        IM_CHECK_NO_RET(kept.find("addedlater.txt") != std::string::npos);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Failed").empty(); }, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().HeldByPostFiles == 0; }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(1));
        ctx->Yield(2);
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("sentfirst.txt") == std::string::npos);
        IM_CHECK_NO_RET(kept.find("addedlater.txt") != std::string::npos);
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Reopened while the post's upload is held, a file the tracker then refuses comes back as a chip and stays in the kept
// list: the comment is not posted, and nothing the user attached disappears.
void RegisterHeldUploadRefused(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Reopen_RefusedUploadComesBackAsChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile refused("heldrefused.txt", "hello");
        IM_CHECK_NO_RET(!refused.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        SmatchetToastManager::Instance().ClearHistory();
        fx.Fake().EnqueueUploadAttachmentResult(TrackerErrorInvalidRequest("File too large", 413));
        std::promise<void> gate;
        fx.Fake().HoldUploadAttachment(gate.get_future().share());
        OpenGate open{gate};
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, refused.Path(), /*heldAtUpload=*/true).empty());
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(
            ctx, [] { return LastToast("Comment Failed").find("heldrefused.txt") != std::string::npos; }, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().HeldByPostFiles == 0; }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(1));
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);
        ctx->Yield(2);
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept) && kept.find("heldrefused.txt") != std::string::npos);
        fx.Fake().HoldUploadAttachment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// A drop on the title bar or on the Close row (outside the body the shell draws) is attached too, and opens nothing
// behind the window.
void RegisterDropOnFrame(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Drop_OnTitleAndCloseRowAddsChips");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile onTitle("ontitle.txt", "hello");
        const TempFile onFooter("onfooter.txt", "hello again");
        IM_CHECK_NO_RET(!onTitle.Path().empty() && !onFooter.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        g_ui.showPlanDocViewer = false;
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        ImGuiWindow* window = TopModal();
        IM_CHECK_NO_RET(window != nullptr);
        if (window == nullptr) {
            return;
        }
        const float midX = window->Pos.x + window->Size.x * 0.5f;
        smatchet::ui::PostFileDrop({onTitle.Path()}, midX, window->Pos.y + window->TitleBarHeight * 0.5f);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        smatchet::ui::PostFileDrop({onFooter.Path()}, midX, window->Pos.y + window->Size.y - 4.0f);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 2 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
        CloseComments(ctx);
    };
}

// Discard comment while this open's own post is still uploading forgets the files without deleting them: the post
// owns the copies, sends both and posts the comment.
void RegisterDiscardOwnPost(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Discard_WhilePostingLetsThePostFinish");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile first("first.txt", "hello");
        const TempFile second("second.txt", "hello again");
        IM_CHECK_NO_RET(!first.Path().empty() && !second.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        SmatchetToastManager::Instance().ClearHistory();
        if (!OpenAndType(ctx, fx.App(), "discarded while posting")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, first.Path(), 1));
        IM_CHECK_NO_RET(DropOnThread(ctx, second.Path(), 2));
        std::promise<void> gate;
        fx.Fake().HoldUploadAttachment(gate.get_future().share());
        OpenGate open{gate};
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        const std::size_t uploadsBefore = fx.Fake().UploadAttachmentCallCount();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx, [&fx, uploadsBefore] { return fx.Fake().UploadAttachmentCallCount() == uploadsBefore + 1; }, 600));
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PostInFlight);
        CloseComments(ctx); // Esc asks; the close answers Discard comment while the first upload is held
        IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Posted").empty(); }, 600));
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore + 2);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore + 1);
        IM_CHECK_NO_RET(LastToast("Comment Failed").empty());
        fx.Fake().HoldUploadAttachment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// Stops holding the check of kept files when a case ends.
struct ReleaseResolveHold {
    AppController& App;
    ~ReleaseResolveHold() { App.HoldStagedResolveForTests(std::shared_future<void>()); }
};

// Attaches `path`, leaves the window for another issue (the draft and its file are kept) and opens it again with the
// check of the kept file held on `gate`. Returns the staged copy's path, or an empty string when a step failed.
std::string ReopenHeldAtCheck(ImGuiTestContext* ctx, CommentsFixture& fx, const std::string& path,
                              std::shared_future<void> gate) {
    if (!OpenAndType(ctx, fx.App(), "kept while checked")) {
        return std::string();
    }
    IM_CHECK_RETV(DropOnThread(ctx, path, 1), std::string());
    ctx->Yield(2);
    const CommentsModalSnapshot before = GetCommentsModalSnapshotForTests();
    const std::string copy = before.AttachedPaths.empty() ? std::string() : before.AttachedPaths.front();
    IM_CHECK_RETV(FileExists(copy), std::string());
    OpenCommentsModal(fx.App(), "OFF-2");
    IM_CHECK_RETV(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ClosedTickets == 0; }), std::string());
    fx.App().HoldStagedResolveForTests(std::move(gate));
    OpenCommentsModal(fx.App(), kIssue, std::string(), CommentsOpenFocus::Composer);
    IM_CHECK_RETV(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60), std::string());
    const CommentsModalSnapshot held = GetCommentsModalSnapshotForTests();
    IM_CHECK_RETV(held.PreparingFiles == 1 && held.AttachedFiles == 0, std::string());
    return copy;
}

// Discard comment while the kept file is still being checked deletes its staged copy and forgets the draft.
void RegisterDiscardWhileChecking(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Discard_WhileCheckingDeletesTheCopy");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("checkeddiscard.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        ReleaseResolveHold release{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        const std::string copy = ReopenHeldAtCheck(ctx, fx, dropped.Path(), gate.get_future().share());
        IM_CHECK_NO_RET(!copy.empty());
        CloseComments(ctx); // Esc asks; the close answers Discard comment while the check is held
        IM_CHECK_NO_RET(YieldUntil(ctx, [&copy] { return !FileExists(copy); }));
        IM_CHECK_NO_RET(FileExists(dropped.Path()));
        std::string kept;
        IM_CHECK_NO_RET(!KeptChips(fx, kept) || kept.empty());
        open.Open();
    };
}

// Ctrl+Enter while the kept file is still being checked posts nothing; once it is checked the file goes with the post.
void RegisterPostWaitsForCheck(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_WaitsWhileKeptFilesAreChecked");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("checkedpost.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        ReleaseResolveHold release{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        IM_CHECK_NO_RET(!ReopenHeldAtCheck(ctx, fx, dropped.Path(), gate.get_future().share()).empty());
        const std::size_t postsBefore = fx.Fake().AddCommentCallCount();
        const std::size_t uploadsBefore = fx.Fake().UploadAttachmentCallCount();
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostEnabled);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(10);
        IM_CHECK_EQ_NO_RET(fx.Fake().AddCommentCallCount(), postsBefore);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().PostInFlight);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0 && snap.PostEnabled;
        }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCallCount() == postsBefore + 1 &&
                       !GetCommentsModalSnapshotForTests().PostInFlight;
            },
            600));
        IM_CHECK_EQ_NO_RET(fx.Fake().UploadAttachmentCallCount(), uploadsBefore + 1);
        CloseComments(ctx);
    };
}

// The window is left while the kept file is still being checked: the late result is taken and dropped, and the file
// is still there at the next open.
void RegisterCloseWhileChecking(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Close_WhileCheckingKeepsTheFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("checkedclose.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        ReleaseResolveHold release{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        const std::string copy = ReopenHeldAtCheck(ctx, fx, dropped.Path(), gate.get_future().share());
        IM_CHECK_NO_RET(!copy.empty());
        OpenCommentsModal(fx.App(), "OFF-2");
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().ClosedTickets, static_cast<std::size_t>(1));
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ClosedTickets == 0; }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(0));
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_NO_RET(FileExists(copy));
        CloseComments(ctx);
    };
}

// The comment is refused while the window shows another issue: its file already went out, so it leaves the kept list
// and never comes back as a chip (a second post would upload it twice). The text comes back.
void RegisterRefusedElsewhere(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Elsewhere_RefusedCommentForgetsTheSentFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile sent("sentelsewhere.txt", "hello");
        IM_CHECK_NO_RET(!sent.Path().empty());
        SmatchetToastManager::Instance().ClearHistory();
        fx.Fake().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Comment rejected", 400));
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, sent.Path()).empty());
        OpenCommentsModal(fx.App(), "OFF-2");
        ctx->Yield(3);
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept) && kept.find("sentelsewhere.txt") != std::string::npos);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Failed").empty(); }, 600));
        kept.clear();
        IM_CHECK_NO_RET(!KeptChips(fx, kept) || kept.empty());
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().PreparingFiles == 0; }));
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "posting while closed");
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles + snap.FailedFiles + snap.HeldByPostFiles, static_cast<std::size_t>(0));
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// The comment is posted while the window shows another issue: its text and file leave the kept draft, and a file added
// after the post went out stays.
void RegisterAcceptedElsewhere(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Elsewhere_PostedCommentKeepsTheLaterFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile sent("postedelsewhere.txt", "hello");
        const TempFile later("laterfile.txt", "hello again");
        IM_CHECK_NO_RET(!sent.Path().empty() && !later.Path().empty());
        SmatchetToastManager::Instance().ClearHistory();
        std::promise<void> gate;
        fx.Fake().HoldAddComment(gate.get_future().share());
        OpenGate open{gate};
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, sent.Path()).empty());
        ctx->Yield(3); // the window the reopen replaced still takes the pointer for a frame
        IM_CHECK_NO_RET(DropOnThread(ctx, later.Path(), 1));
        ctx->Yield(2);
        OpenCommentsModal(fx.App(), "OFF-2");
        ctx->Yield(3);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Posted").empty(); }, 600));
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("postedelsewhere.txt") == std::string::npos);
        IM_CHECK_NO_RET(kept.find("laterfile.txt") != std::string::npos);
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "");
        fx.Fake().HoldAddComment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Opened with a template while a file is kept: the template replaces only the text, and the file comes back.
void RegisterTemplateKeepsFiles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Draft_TemplateKeepsTheFiles");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile dropped("withtemplate.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        if (!OpenAndType(ctx, fx.App(), "typed before")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        ctx->Yield(2);
        OpenCommentsModal(fx.App(), "OFF-2");
        ctx->Yield(3);
        OpenCommentsModal(fx.App(), kIssue, "template text");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "template text");
        CloseComments(ctx);
    };
}

// A kept file list that cannot be read is skipped: the text still comes back, and the comment can be posted.
void RegisterUnreadableList(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Draft_UnreadableListKeepsTheText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        smatchet::drafts::Put("comments", fx.DraftScope(), "text beside a bad list");
        smatchet::drafts::Put("comments_attachments", fx.DraftScope(), "{\"attachments\":[{");
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "text beside a bad list");
        IM_CHECK_EQ_NO_RET(snap.AttachedFiles + snap.PreparingFiles + snap.FailedFiles, static_cast<std::size_t>(0));
        IM_CHECK_NO_RET(snap.PostEnabled);
        CloseComments(ctx);
    };
}

// A chip's remove button takes that one file off the comment and off the kept list, and deletes its staged copy.
void RegisterRemoveChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Chip_RemoveForgetsOneFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile first("removeme.txt", "hello");
        const TempFile second("keepme.txt", "hello again");
        IM_CHECK_NO_RET(!first.Path().empty() && !second.Path().empty());
        OpenCommentsModal(fx.App(), kIssue);
        ctx->Yield(3);
        IM_CHECK_NO_RET(DropOnThread(ctx, first.Path(), 1));
        IM_CHECK_NO_RET(DropOnThread(ctx, second.Path(), 2));
        const CommentsModalSnapshot before = GetCommentsModalSnapshotForTests();
        const std::string copy = before.AttachedPaths.empty() ? std::string() : before.AttachedPaths.front();
        IM_CHECK_NO_RET(FileExists(copy));
        ctx->SetRef(TopModal()->ID);
        ctx->ItemClick("**/x##rma"); // the first chip's
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().AttachedFiles, static_cast<std::size_t>(1));
        std::string kept;
        IM_CHECK_NO_RET(KeptChips(fx, kept));
        IM_CHECK_NO_RET(kept.find("removeme.txt") == std::string::npos);
        IM_CHECK_NO_RET(kept.find("keepme.txt") != std::string::npos);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&copy] { return !FileExists(copy); }));
        CloseComments(ctx);
    };
}

// The upload is refused while the window shows another issue: at the next open the file is the composer's again, as a
// chip, and the comment can be posted.
void RegisterUploadRefusedElsewhere(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Elsewhere_RefusedUploadIsTheComposersAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile refused("refusedelsewhere.txt", "hello");
        IM_CHECK_NO_RET(!refused.Path().empty());
        SmatchetToastManager::Instance().ClearHistory();
        fx.Fake().EnqueueUploadAttachmentResult(TrackerErrorInvalidRequest("File too large", 413));
        std::promise<void> gate;
        fx.Fake().HoldUploadAttachment(gate.get_future().share());
        OpenGate open{gate};
        IM_CHECK_NO_RET(!PostHeldWithFile(ctx, fx, refused.Path(), /*heldAtUpload=*/true).empty());
        OpenCommentsModal(fx.App(), "OFF-2");
        ctx->Yield(3);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(
            ctx, [] { return LastToast("Comment Failed").find("refusedelsewhere.txt") != std::string::npos; }, 600));
        OpenCommentsModal(fx.App(), kIssue);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0 && snap.PostEnabled;
        }));
        IM_CHECK_EQ_NO_RET(GetCommentsModalSnapshotForTests().HeldByPostFiles, static_cast<std::size_t>(0));
        fx.Fake().HoldUploadAttachment(std::shared_future<void>());
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
    };
}

// Ctrl+V with an image on the clipboard (a screenshot) attaches it as a PNG.
void RegisterPasteImage(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Paste_ImageAddsAPngChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        RestoreClipboard restore{fx.App()};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasImage = true;
        smatchet::ClipboardReadResult image;
        image.K = smatchet::ClipboardReadResult::Kind::Image;
        image.PngBytes = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}; // stored as given, never decoded here
        fx.App().SetClipboardAttachmentSourceForTests(std::make_unique<FakeClipboard>(probe, image));
        if (!OpenAndType(ctx, fx.App(), "with a screenshot")) {
            CloseComments(ctx);
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(!snap.AttachedPaths.empty() && snap.AttachedPaths.front().find(".png") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(snap.PostDraft.c_str(), "with a screenshot");
        CloseComments(ctx);
    };
}

// Esc with an empty box asks while the only file is still being prepared, and Keep editing keeps it.
void RegisterEscWhilePreparing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Esc_AsksWhileAFileIsPrepared");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        fx.Fake().SetSupportsAttachments(true);
        const TempFile copied("preparingonly.txt", "hello");
        IM_CHECK_NO_RET(!copied.Path().empty());
        RestoreClipboard restore{fx.App()};
        std::promise<void> gate;
        OpenGate open{gate};
        smatchet::ClipboardAttachmentProbe probe;
        probe.HasFiles = true;
        smatchet::ClipboardReadResult files;
        files.K = smatchet::ClipboardReadResult::Kind::Files;
        files.FilePaths.push_back(copied.Path());
        fx.App().SetClipboardAttachmentSourceForTests(
            std::make_unique<FakeClipboard>(probe, files, gate.get_future().share()));
        if (!OpenAndType(ctx, fx.App(), "")) {
            CloseComments(ctx);
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().PreparingFiles == 1; }));
        bool asked = false;
        for (int i = 0; i < 2 && !asked; ++i) { // the first Esc may only leave the box
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(3);
            asked = ClickInTopModal(ctx, "Keep editing");
        }
        IM_CHECK_NO_RET(asked);
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        open.Open();
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return snap.AttachedFiles == 1 && snap.PreparingFiles == 0;
        }));
        CloseComments(ctx);
    };
}

// Offline, a comment with a file is queued: the file's upload and the comment wait in the queue, the toast says so,
// and the box, the chips and both kept drafts are cleared.
void RegisterOfflinePostQueues(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AttachmentComments", "Post_OfflineQueuesFileAndComment");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        CommentsFixture fx(ctx);
        if (!fx.Ready()) {
            return;
        }
        const TempFile dropped("queued.txt", "hello");
        IM_CHECK_NO_RET(!dropped.Path().empty());
        fx.Fake().SetSupportsAttachments(true);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(fx.WaitForConnectivity(ctx, TrackerConnectivityState::TransportDown));
        SmatchetToastManager::Instance().ClearHistory();
        if (!OpenAndType(ctx, fx.App(), "queued with a file")) {
            CloseComments(ctx);
            return;
        }
        IM_CHECK_NO_RET(DropOnThread(ctx, dropped.Path(), 1));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !LastToast("Comment Queued").empty(); }, 600));
        std::vector<std::int64_t> queuedIds;
        bool commentQueued = false;
        bool fileQueued = false;
        const std::shared_ptr<const PendingActionsSnapshot> snap = fx.App().GetPendingActionsSnapshot();
        if (snap) {
            for (const PendingActionRecord& r : snap->Pending) {
                if (r.IssueKey != kIssue) {
                    continue;
                }
                queuedIds.push_back(r.Id); // discarded below, so nothing replays into the next case
                commentQueued = commentQueued || r.Kind == "comment_add";
                fileQueued = fileQueued || r.Kind == "attachment_add";
            }
        }
        fx.App().DiscardPendingActions(queuedIds);
        IM_CHECK_NO_RET(commentQueued);
        IM_CHECK_NO_RET(fileQueued);
        const CommentsModalSnapshot after = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(after.PostDraft.empty());
        IM_CHECK_EQ_NO_RET(after.AttachedFiles, static_cast<std::size_t>(0));
        std::string kept;
        IM_CHECK_NO_RET(!KeptChips(fx, kept));
        SmatchetToastManager::Instance().DismissAllLive();
        CloseComments(ctx);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(fx.WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable));
    };
}

} // namespace

extern "C" void SmatchetRegisterAttachmentCommentsTests(ImGuiTestEngine* engine) {
    RegisterRefusedPostKeepsText(engine);
    RegisterOwnPostCountsAsEdit(engine);
    RegisterLoadSurvivesQueueOverflow(engine);
    RegisterDropOnThreadAddsChip(engine);
    RegisterDropUnsupported(engine);
    RegisterPasteFiles(engine);
    RegisterPostWithFile(engine);
    RegisterRefusedFile(engine);
    RegisterPartlyRefused(engine);
    RegisterChipsComeBack(engine);
    RegisterGoneFile(engine);
    RegisterEscAsksWithOnlyFiles(engine);
    RegisterDiscardDeletesCopy(engine);
    RegisterPasteShiftInsert(engine);
    RegisterPreparingWaits(engine);
    RegisterDropWhilePosting(engine);
    RegisterKeyChangeWhilePosting(engine);
    RegisterReopenWhilePosting(engine);
    RegisterDiscardWhilePosting(engine);
    RegisterOfflinePostQueues(engine);
    RegisterCloseWhilePreparing(engine);
    RegisterDropReadOnly(engine);
    RegisterPasteUnsupported(engine);
    RegisterHeldPostRefused(engine);
    RegisterHeldUploadRefused(engine);
    RegisterDropOnFrame(engine);
    RegisterDiscardOwnPost(engine);
    RegisterDiscardWhileChecking(engine);
    RegisterPostWaitsForCheck(engine);
    RegisterCloseWhileChecking(engine);
    RegisterRefusedElsewhere(engine);
    RegisterAcceptedElsewhere(engine);
    RegisterTemplateKeepsFiles(engine);
    RegisterUnreadableList(engine);
    RegisterRemoveChip(engine);
    RegisterUploadRefusedElsewhere(engine);
    RegisterPasteImage(engine);
    RegisterEscWhilePreparing(engine);
}
