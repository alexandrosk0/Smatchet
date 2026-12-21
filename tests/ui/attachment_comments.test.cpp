// Bucket-E (ImGui Test Engine) for the comments window's attachments — plan input-ux-w3-attachments-drop-paste
// § Verification (S7b). The cases need the offline-first fixture backend (the script sets it): they fail when the
// fixture is asked for and its backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is unset.
//
// Run: bash scripts/dev/test-ui-attachment-comments.sh (UI_TEST_FILTER=AttachmentComments).

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "SmatchetCommentsModalUi.h"
#include "Types/ConnectivityTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetToast.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdlib>
#include <memory>
#include <string>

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
        online_ = YieldUntil(
            ctx,
            [this] {
                if (app_->GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable) {
                    return true;
                }
                app_->RequestTrackerProbeNow();
                return false;
            },
            600);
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
        const std::size_t postsBefore = fx.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(
            ctx,
            [&fx, postsBefore] {
                return fx.Fake().AddCommentCalls().size() == postsBefore + 1 &&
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

} // namespace

extern "C" void SmatchetRegisterAttachmentCommentsTests(ImGuiTestEngine* engine) {
    RegisterRefusedPostKeepsText(engine);
}
