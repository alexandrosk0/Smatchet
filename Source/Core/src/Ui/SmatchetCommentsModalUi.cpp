#include "SmatchetCommentsModalUi.h"

#include "AiChatTimestamp.h"
#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DataFreshnessCue.h"
#include "DictationInsertionRouter.h"
#include "DraftStore.h"
#include "ITrackerCollaboration.h"
#include "Logger.h"
#include "MarkdownPreviewRender.h"
#include "OfflineFirstPure.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "ScopeExit.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "SmatchetLocalization.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Ui/SmatchetCommentsModalGenPure.h"
#include "Ui/SmatchetCommentsModalSeedPure.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetHeightCulledList.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

/// A comment on this issue that sits in the pending-action queue instead of on the tracker.
struct PendingCommentView {
    std::int64_t QueueId = 0;
    std::string Body;
    bool Failed = false; ///< in the failed list: it will not be retried automatically
    MarkdownPreviewRender::PreviewPlanPtr Plan;
};

/// Singleton state for the comments read/post modal. Decoupled from the grid cell so the modal
/// survives the originating cell scrolling out of view: the cell opens the field-viewer shell
/// (`OpenFieldViewer`), whose top-level render owns the popup lifecycle and draws
/// `CommentsViewerContent`. Mirrors the long-text modal's file-static state choice
/// (`ActiveLongTextEditorState`).
struct CommentsModalState {
    std::string IssueId;
    std::vector<TrackerIssueComment> Comments;
    /// Parsed Markdown per comment body, index-aligned with `Comments`; rebuilt when the sizes
    /// diverge or the font size changes (a plan caches word widths), so the thread is not
    /// re-parsed every frame the modal is open.
    std::vector<MarkdownPreviewRender::PreviewPlanPtr> BodyPlans;
    float BodyPlansFontSize = 0.0f;
    /// Last drawn height of each comment (header + body + separator, incl. trailing item
    /// spacing), or <= 0 when not yet measured at `BodyHeightsWidth`. Off-screen comments with a
    /// known height draw as a spacer instead of re-emitting every word each frame (Pillar 1).
    std::vector<float> BodyHeights;
    float BodyHeightsWidth = 0.0f;
    bool FetchInFlight = false;
    bool PostInFlight = false;
    /// `Comments` came from the copy saved with the ticket, not from a live fetch in this open.
    bool Seeded = false;
    /// The saved copy is the tooltip summary (latest 20 comments, dates to the day).
    bool SeedPartial = false;
    /// The last load failed, or skipped the network because the tracker is offline.
    bool FetchFailed = false;
    TrackerErrorKind FetchErrorKind = TrackerErrorKind::None;
    /// Detail of the last failed load, shown as the freshness cue's tooltip.
    std::string Error;
    bool Active = false;
    /// Generation token of the in-flight dispatch. Workers compare against the current Gen on
    /// post-back and discard on mismatch (re-open / issue-switch / a newer re-fetch). Sourced from
    /// the file-static `s_genCounter` (NOT reset with this struct) so it is genuinely monotonic
    /// across opens — see SmatchetCommentsModalGenPure.h (#1713).
    int Gen = 0;
    /// Generation of this open, fixed until the modal closes. A post is guarded by it rather than by
    /// Gen: a reload (Retry) bumps Gen, and must not orphan a post that is still in flight.
    int OpenGen = 0;

    /// This issue's queued comments (Pillar 6), rebuilt only when the published queue snapshot
    /// changes (a pointer compare per frame); their Markdown plans are built for PendingPlansFontSize.
    std::shared_ptr<const PendingActionsSnapshot> PendingSource;
    std::vector<PendingCommentView> PendingComments;
    float PendingPlansFontSize = 0.0f;

    static constexpr size_t kPostBufferSize = 16 * 1024;
    std::vector<char> PostBuf;
    /// Put the caret in the post box on its next enabled draw: set by an open the user asked for,
    /// by Ctrl+Enter on a blank box, and when a post sent from the keyboard comes back.
    bool FocusComposerPending = false;
    /// The post in flight was sent with Ctrl+Enter, so the caret returns to the box afterwards.
    bool PostSentFromKeyboard = false;
    /// Where keyboard focus was when that post went out (0 = not tracked). The caret returns only
    /// if focus is still there: a user who moved to a button while waiting keeps their place.
    ImGuiID FocusIdAtKeyboardPost = 0;
    /// The caret is in the post box (as of the last draw).
    bool ComposerActive = false;
    /// The Post button would act on a click (as of the last draw).
    bool PostEnabled = false;
    /// The draft store scope of this open: tracker site and issue. Empty = no draft is kept.
    std::string DraftScope;
    /// The post box was filled from a draft kept by an earlier open, and nothing was typed since.
    bool DraftRestored = false;
    /// The post box text as of the last draft hand-over (or as filled at open / cleared by a post).
    /// Compared with PostBuf each frame so a dictation splice, which raises no edit event, is kept too.
    std::string DraftSynced;
    /// The post box's ImGui id, as of the last draw: a clear from outside the draw reloads its text state.
    ImGuiID PostBoxId = 0;
};

/// The draft store surface of the post box (DraftStore.h).
constexpr const char* kCommentsDraftSurface = "comments";

/// Tracker site and issue: two sites never share a draft for the same key.
std::string CommentsDraftScope(const std::string& backendKey, const std::string& issueId) {
    return backendKey + "|" + issueId;
}

CommentsModalState s_CommentsState;

/// The post box's composer (Ctrl+P preview, people popup). Session-only; reset with s_CommentsState.
smatchet::ui::composer::ComposerAssistState s_commentsComposer;

/// Monotonic generation counter, deliberately OUTSIDE CommentsModalState so it survives the
/// `s_CommentsState = CommentsModalState{}` reset on every open/close — the reset is exactly what
/// pinned Gen to 1 and made the stale-guard inert (#1713). Each dispatch takes the next value.
int s_genCounter = 0;

/// Resets the comments state. The post box registers PostBuf with the dictation router while it has the
/// caret, and the router keeps that pointer past blur as its sticky target, so the buffer is unregistered
/// before the reset frees it (the long-text editor's CloseLongTextEditor does the same).
void ResetCommentsState() {
    smatchet::ui::composer::Reset(s_commentsComposer);
    if (!s_CommentsState.PostBuf.empty()) {
        g_dictationRouter.UnregisterInputText(s_CommentsState.PostBuf.data());
    }
    s_CommentsState = CommentsModalState{};
}

void CloseCommentsModal() { ResetCommentsState(); }

/// Where one comments load starts: the copies saved with the ticket (parsed on the worker) and
/// whether to ask the tracker even while the last probe says it is unreachable (an explicit Retry).
struct CommentsLoadRequest {
    std::string IssueId;
    int Gen = 0;
    std::string SeedThread;
    std::string SeedBlob;
    bool ForceNetwork = false;
};

/// One post-back from the load worker. `Seed` shows the saved copy while the load continues;
/// `Loaded` and `Failed` end the load and release FetchInFlight.
struct CommentsLoadUpdate {
    enum class Kind : unsigned char { Seed, Loaded, Failed };
    Kind What = Kind::Failed;
    std::vector<TrackerIssueComment> Comments;
    bool SeedPartial = false;
    /// Failed: a request actually went out (false when it was skipped offline).
    bool Attempted = false;
    TrackerErrorKind ErrorKind = TrackerErrorKind::None;
    std::string Error;
};

void ResetCommentBodyLayout() {
    s_CommentsState.BodyPlans.clear();
    s_CommentsState.BodyHeights.clear();
}

void ApplyCommentsLoadUpdate(AppController& app, const std::string& issueId, CommentsLoadUpdate& update) {
    CommentsModalState& st = s_CommentsState;
    switch (update.What) {
    case CommentsLoadUpdate::Kind::Seed:
        // A saved copy never replaces comments a live fetch already delivered.
        if (st.Seeded || st.Comments.empty()) {
            st.Comments = std::move(update.Comments);
            st.Seeded = true;
            st.SeedPartial = update.SeedPartial;
            ResetCommentBodyLayout();
        }
        return;
    case CommentsLoadUpdate::Kind::Loaded:
        st.FetchInFlight = false;
        st.Comments = std::move(update.Comments);
        st.Seeded = false;
        st.SeedPartial = false;
        st.FetchFailed = false;
        st.FetchErrorKind = TrackerErrorKind::None;
        st.Error.clear();
        ResetCommentBodyLayout();
        // issue-comments fix (#1291, extended) — runs on every fetch: modal-open AND the
        // post-success re-fetch. Pushes the observed thread into the cached ticket (count, tooltip
        // blob and the structured thread shown offline) so the grid Comments cell and its tooltip
        // reflect a just-posted comment without a full re-sync. UI thread (post-back).
        app.UpdateCachedCommentsFromThread(issueId, st.Comments);
        return;
    case CommentsLoadUpdate::Kind::Failed:
        st.FetchInFlight = false;
        st.FetchFailed = true;
        st.FetchErrorKind = update.ErrorKind;
        st.Error = update.Error;
        // A live request failing at the transport level means connectivity just changed: probe now
        // rather than waiting out the interval (the probe schedule is UI-thread state).
        if (update.Attempted && update.ErrorKind == TrackerErrorKind::Transport) {
            app.RequestTrackerProbeNow();
        }
        return;
    }
}

void PostCommentsLoadUpdate(AppController* appPtr, int gen, const std::string& issueId, CommentsLoadUpdate update) {
    appPtr->PostToMainThread([appPtr, gen, issueId, update = std::move(update)]() mutable {
        if (SmatchetCommentsModalGen::CallbackIsStale(s_CommentsState.Active, s_CommentsState.Gen, gen,
                                                      s_CommentsState.IssueId, issueId)) {
            return;
        }
        ApplyCommentsLoadUpdate(*appPtr, issueId, update);
    });
}

/// Worker body. Pillar 2: the saved copy is parsed here, never on the UI thread. Pillar 6: the saved
/// copy is posted first; offline the network is skipped (a request would only spend the retry
/// window), otherwise the live list replaces it. Every exit path, a throw included, posts the final
/// update so the modal can never stay on "Loading".
void RunCommentsLoad(AppController* appPtr, const CommentsLoadRequest& req) {
    bool finalPosted = false;
    smatchet::ScopeExit endLoad([appPtr, &req, &finalPosted]() {
        if (finalPosted) {
            return;
        }
        try {
            CommentsLoadUpdate failed;
            failed.ErrorKind = TrackerErrorKind::Unknown;
            PostCommentsLoadUpdate(appPtr, req.Gen, req.IssueId, std::move(failed));
        } catch (const std::exception& ex) {
            LOG_ERROR("CommentsModal: could not end the comments load for %s: %s", req.IssueId.c_str(), ex.what());
        }
    });
    CommentsLoadUpdate seed;
    if (SmatchetCommentsModalSeed::PickCommentsSeed(req.SeedThread, req.SeedBlob, seed.Comments, seed.SeedPartial)) {
        seed.What = CommentsLoadUpdate::Kind::Seed;
        PostCommentsLoadUpdate(appPtr, req.Gen, req.IssueId, std::move(seed));
    }
    CommentsLoadUpdate result;
    if (!req.ForceNetwork && appPtr->IsTrackerOffline()) {
        result.ErrorKind = TrackerErrorKind::Transport;
    } else {
        Result<std::vector<TrackerIssueComment>, TrackerError> fetched = appPtr->FetchIssueCommentsTyped(req.IssueId);
        if (fetched.has_value()) {
            result.What = CommentsLoadUpdate::Kind::Loaded;
            result.Comments = std::move(fetched.value());
        } else {
            result.Attempted = true;
            result.ErrorKind = fetched.error().Kind;
            result.Error = fetched.error().Detail;
        }
    }
    PostCommentsLoadUpdate(appPtr, req.Gen, req.IssueId, std::move(result));
    finalPosted = true;
}

/// Start a load for the current open (req.Gen). The in-flight latch is published only after the
/// launch returned: a launch that throws (no thread available) leaves a failed, retryable state.
void KickCommentsLoad(AppController& app, const CommentsLoadRequest& req) {
    AppController* appPtr = &app;
    try {
        app.LaunchBackgroundTask([appPtr, req]() { RunCommentsLoad(appPtr, req); });
        s_CommentsState.FetchInFlight = true;
    } catch (const std::exception& ex) {
        LOG_WARN("CommentsModal: could not start loading comments for %s: %s", req.IssueId.c_str(), ex.what());
        s_CommentsState.FetchInFlight = false;
        s_CommentsState.FetchFailed = true;
        s_CommentsState.FetchErrorKind = TrackerErrorKind::Unknown;
        s_CommentsState.Error = ex.what();
    }
}

/// Reload the open issue's thread under a fresh generation, so a slower earlier load that lands
/// afterwards is discarded (#1713). The comments on screen stay until the new list arrives.
void ReloadComments(AppController& app, bool forceNetwork) {
    CommentsModalState& st = s_CommentsState;
    st.Gen = SmatchetCommentsModalGen::AllocGen(s_genCounter);
    st.FetchFailed = false;
    st.FetchErrorKind = TrackerErrorKind::None;
    st.Error.clear();
    CommentsLoadRequest req;
    req.IssueId = st.IssueId;
    req.Gen = st.Gen;
    req.ForceNetwork = forceNetwork;
    KickCommentsLoad(app, req);
}

void EnsureCommentBodyPlans(float fontSize, float width) {
    CommentsModalState& st = s_CommentsState;
    if (st.BodyPlans.size() != st.Comments.size() || st.BodyPlansFontSize != fontSize) {
        st.BodyPlans.clear();
        st.BodyPlans.reserve(st.Comments.size());
        for (const TrackerIssueComment& c : st.Comments) {
            MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
            MarkdownPreviewRender::BuildPlan(smatchet::tracker::CommentBodyDisplayMarkdown(c.Body), *plan);
            st.BodyPlans.push_back(std::move(plan));
        }
        st.BodyPlansFontSize = fontSize;
        st.BodyHeightsWidth = -1.0f;
    }
    if (st.BodyHeightsWidth != width || st.BodyHeights.size() != st.Comments.size()) {
        st.BodyHeights.assign(st.Comments.size(), 0.0f);
        st.BodyHeightsWidth = width;
    }
}

void DrawCommentHeader(const TrackerIssueComment& c, std::int64_t nowMs) {
    // Author (emphasised) • relative time, absolute on hover.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.7f, 0.85f, 1.0f, 1.0f));
    ImGui::TextUnformatted(c.Author.empty() ? SmatchetLocalization::T("comments.unknown_author", "(unknown)")
                                            : c.Author.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    const std::int64_t thenMs = c.CreatedAtSec * 1000;
    const std::string rel = smatchet::ai::FormatRelativeTime(nowMs, thenMs);
    ImGui::TextDisabled("\xe2\x80\xa2 %s", rel.c_str());
    if (ImGui::IsItemHovered()) {
        const std::string abs = smatchet::ai::FormatAbsoluteTime(thenMs);
        if (!abs.empty()) {
            ImGui::SetTooltip("%s", abs.c_str());
        }
    }
}

/// How every comment body renders, whether posted or still queued.
MarkdownPreviewRender::Options CommentBodyRenderOptions() {
    MarkdownPreviewRender::Options bodyOpts;
    bodyOpts.mode = MarkdownPreviewRender::Mode::Full;
    // Comment bodies are other people's text, so links here are shown, not followed. (A clicked
    // preview link now passes the http/https/mailto policy in ExternalUrlOpen.)
    bodyOpts.clickableLinks = false;
    return bodyOpts;
}

/// Rebuild this issue's queued comments when the published queue changed. A queued comment that left
/// the queue without moving to the failed list was sent by replay (or discarded), so the thread
/// reloads to show the tracker's copy.
void SyncPendingComments(AppController& app) {
    CommentsModalState& st = s_CommentsState;
    const std::shared_ptr<const PendingActionsSnapshot> snap = app.GetPendingActionsSnapshot();
    if (snap == st.PendingSource) {
        return;
    }
    const bool firstSync = !st.PendingSource;
    const std::string commentKind = PendingActionKindWire(PendingActionKind::CommentAdd);
    std::vector<PendingCommentView> views;
    const auto addIfThisIssue = [&](const PendingActionRecord& row, bool failed) {
        PendingCommentView view;
        std::int64_t queuedAt = 0;
        if (row.Kind == commentKind && row.IssueKey == st.IssueId &&
            smatchet::pendingaction::ParseCommentActionPayload(row.PayloadJson, view.Body, queuedAt)) {
            view.QueueId = row.Id;
            view.Failed = failed;
            views.push_back(std::move(view));
        }
    };
    for (const PendingActionRecord& row : snap->Pending) {
        addIfThisIssue(row, false);
    }
    for (const DeadPendingAction& dead : snap->Dead) {
        addIfThisIssue(dead.Row, true);
    }
    bool sentByReplay = false;
    for (const PendingCommentView& before : st.PendingComments) {
        const bool stillListed = std::any_of(
            views.begin(), views.end(), [&before](const PendingCommentView& v) { return v.QueueId == before.QueueId; });
        sentByReplay = sentByReplay || (!before.Failed && !stillListed);
    }
    st.PendingComments = std::move(views);
    st.PendingSource = snap;
    st.PendingPlansFontSize = 0.0f;
    if (!firstSync && sentByReplay) {
        ReloadComments(app, /*forceNetwork=*/false);
    }
}

/// This issue's queued comments, after the thread: body plus a "waiting to sync" or "failed" badge.
void DrawPendingComments() {
    CommentsModalState& st = s_CommentsState;
    if (st.PendingComments.empty()) {
        return;
    }
    const float fontSize = ImGui::GetFontSize();
    if (st.PendingPlansFontSize != fontSize) {
        for (PendingCommentView& view : st.PendingComments) {
            view.Plan = MarkdownPreviewRender::MakePlan();
            MarkdownPreviewRender::BuildPlan(smatchet::tracker::CommentBodyDisplayMarkdown(view.Body), *view.Plan);
        }
        st.PendingPlansFontSize = fontSize;
    }
    const MarkdownPreviewRender::Options bodyOpts = CommentBodyRenderOptions();
    for (const PendingCommentView& view : st.PendingComments) {
        ImGui::PushID(static_cast<int>(view.QueueId));
        if (view.Failed) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
            ImGui::TextUnformatted(
                SmatchetLocalization::T("comments.failed_badge", "(failed \xE2\x80\x94 see Offline Queue)"));
            ImGui::PopStyleColor();
        } else {
            ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.pending_badge", "(waiting to sync)"));
        }
        MarkdownPreviewRender::RenderPlan(*view.Plan, bodyOpts);
        ImGui::Separator();
        ImGui::PopID();
    }
}

/// Draws the scrollable read-only comment thread. Each comment: author • formatted time • Markdown
/// body (same renderer as the description preview, Full mode). Time formatting reuses
/// smatchet::ai::FormatRelativeTime / FormatAbsoluteTime (both take unix-epoch milliseconds;
/// TrackerIssueComment times are seconds → ×1000).
void DrawCommentsThread() {
    // Only reached with data to show (ShouldRenderContent): an empty list is then known to be empty —
    // a fetch returned none or the saved comment count is 0.
    if (s_CommentsState.Comments.empty()) {
        if (s_CommentsState.PendingComments.empty()) {
            ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.none", "No comments yet."));
        }
        DrawPendingComments();
        return;
    }
    const float width = ImGui::GetContentRegionAvail().x;
    EnsureCommentBodyPlans(ImGui::GetFontSize(), width);
    const MarkdownPreviewRender::Options bodyOpts = CommentBodyRenderOptions();
    const std::int64_t nowMs = smatchet::ai::NowUnixMs();
    smatchet::ui::DrawHeightCulledItems(s_CommentsState.BodyHeights, width, [&](size_t i) {
        DrawCommentHeader(s_CommentsState.Comments[i], nowMs);
        MarkdownPreviewRender::RenderPlan(*s_CommentsState.BodyPlans[i], bodyOpts);
        ImGui::Separator();
    });
    DrawPendingComments();
}

/// Pillar 6 freshness of what the thread pane shows.
smatchet::offline::DataFreshness CurrentCommentsFreshness(const AppController& app) {
    const CommentsModalState& st = s_CommentsState;
    smatchet::offline::FreshnessInputs in;
    // An empty list is data only when it is known: the saved count is 0 (Seeded) or a load
    // finished without failing.
    in.HasCache = !st.Comments.empty() || st.Seeded || (!st.FetchInFlight && !st.FetchFailed);
    in.Live = !st.Seeded && !st.FetchFailed;
    in.InFlight = st.FetchInFlight;
    in.LastAttemptFailed = st.FetchFailed;
    in.Connectivity = app.GetLastTrackerConnectivityState();
    return smatchet::offline::ClassifyFreshness(in);
}

/// Above the thread: the freshness cue (last error on hover), Retry after a failed load, and the
/// summary hint when the saved copy is the tooltip blob.
void DrawCommentsStatusLine(AppController& app, smatchet::offline::DataFreshness freshness) {
    const CommentsModalState& st = s_CommentsState;
    if (!smatchet::offline::ShouldRenderContent(freshness)) {
        return; // the thread pane explains the no-data states itself
    }
    const bool hasCue = freshness != smatchet::offline::DataFreshness::Fresh;
    DataFreshnessCue::Draw(freshness, st.Error.empty() ? nullptr : st.Error.c_str());
    if (st.FetchFailed && !st.FetchInFlight) {
        if (hasCue) {
            ImGui::SameLine();
        }
        if (ImGui::SmallButton("Retry")) {
            app.RequestTrackerProbeNow();
            ReloadComments(app, /*forceNetwork=*/true);
        }
    }
    if (st.SeedPartial) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("comments.cached_partial", "Showing a saved summary (latest 20 comments)"));
    }
}

/// Thread pane body: the comments (saved or live), else why there are none yet.
void DrawCommentsThreadPane(AppController& app, smatchet::offline::DataFreshness freshness) {
    CommentsModalState& st = s_CommentsState;
    if (smatchet::offline::ShouldRenderContent(freshness)) {
        DrawCommentsThread();
        return;
    }
    if (freshness == smatchet::offline::DataFreshness::LoadingNoCache) {
        // Nothing saved for this issue: loading-only is the honest state (Pillar 6 LoadingNoCache).
        ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.loading", "Loading comments..."));
    } else if (st.FetchErrorKind == TrackerErrorKind::Transport) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("comments.unavailable_offline", "Comments are not available offline yet."));
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.fetch_failed", "Failed to load comments."));
        if (!st.Error.empty()) {
            ImGui::TextWrapped("%s", st.Error.c_str());
        }
    }
    if (!st.FetchInFlight && ImGui::SmallButton("Retry")) { // never while LoadingNoCache: a load is running
        app.RequestTrackerProbeNow();
        ReloadComments(app, /*forceNetwork=*/true);
    }
    DrawPendingComments(); // the user's own queued comments show whatever the tracker's thread state
}

/// UI-thread end of a post: toast what actually happened (posted, saved offline, or failed). A posted
/// or queued comment clears the box — a queued one shows in the thread from the queue snapshot — and a
/// posted one reloads the thread. Only the same open of this issue's modal is touched (OpenGen).
void ApplyCommentPostResult(AppController& app, const std::string& issueId, int openGen, const std::string& draftScope,
                            const std::string& postedBody, const PendingActionSubmitResult& result) {
    if (result.K != PendingActionSubmitResult::Kind::Failed && !draftScope.empty()) {
        // Sent or saved to the queue: the draft is done, whether or not the modal is still open. Only
        // while it still holds what was posted: text typed since stays.
        smatchet::drafts::EraseIfText(kCommentsDraftSurface, draftScope, postedBody);
    }
    switch (result.K) {
    case PendingActionSubmitResult::Kind::Sent:
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.comment_posted", "Comment Posted"),
                                              SmatchetLocalization::T("comments.posted_body", "Comment added."),
                                              ToastType::Success);
        break;
    case PendingActionSubmitResult::Kind::Queued:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("comments.queued_title", "Comment Queued"),
            SmatchetLocalization::T("comments.queued_body", "Saved offline; it will be posted when the tracker is "
                                                            "reachable."),
            ToastType::Info);
        break;
    case PendingActionSubmitResult::Kind::Failed:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.comment_failed", "Comment Failed"),
            result.Error.empty()
                ? std::string(SmatchetLocalization::T("comments.post_failed", "Failed to post comment."))
                : result.Error,
            ToastType::Error);
        break;
    }
    if (SmatchetCommentsModalGen::CallbackIsStale(s_CommentsState.Active, s_CommentsState.OpenGen, openGen,
                                                  s_CommentsState.IssueId, issueId)) {
        // A later open of this issue restored the comment being posted as a draft: now that it went
        // through, clear it, or the box invites posting it twice (#2459).
        if (SmatchetCommentsModalGen::PostedBodyRestoredAsDraft(
                result.K != PendingActionSubmitResult::Kind::Failed, s_CommentsState.Active, s_CommentsState.DraftScope,
                draftScope, s_CommentsState.DraftRestored, s_CommentsState.PostBuf.data(), postedBody)) {
            s_CommentsState.PostBuf.assign(CommentsModalState::kPostBufferSize, '\0');
            s_CommentsState.DraftSynced.clear(); // the draft was settled above
            s_CommentsState.DraftRestored = false;
            // With the caret in the box ImGui edits its own copy and would write the posted text back.
            if (ImGuiInputTextState* box = ImGui::GetInputTextState(s_CommentsState.PostBoxId)) {
                box->ReloadUserBufAndMoveToEnd();
            }
        }
        return;
    }
    s_CommentsState.PostInFlight = false;
    if (s_CommentsState.PostSentFromKeyboard) {
        // Typed and sent without the mouse: the next comment, or a retry, starts without it too.
        s_CommentsState.PostSentFromKeyboard = false;
        s_CommentsState.FocusComposerPending = true;
    }
    if (result.K != PendingActionSubmitResult::Kind::Failed) {
        s_CommentsState.PostBuf.assign(CommentsModalState::kPostBufferSize, '\0');
        s_CommentsState.DraftSynced.clear(); // the draft was settled by ApplyCommentPostResult
    }
    if (result.K == PendingActionSubmitResult::Kind::Sent) {
        ReloadComments(app, /*forceNetwork=*/false);
    }
}

/// Post on a worker (Pillar 2): sent now, or saved to the pending-action queue when the tracker is
/// unreachable (Pillar 6). As with the load, PostInFlight is published only after the launch returned
/// and the worker always posts a result, a throw included, so Post can never stay disabled.
void KickCommentPost(AppController& app, const std::string& issueId, const std::string& body, int openGen,
                     const std::string& draftScope) {
    AppController* appPtr = &app;
    // Latched at Post: the comment goes to this pane's tracker even if focus moves before the worker runs.
    const PendingActionTarget target = app.LatchPendingActionTarget();
    // Mentions go out as mentions only to the site whose people were listed (checked on the worker: reading the
    // configuration can mean a disk read). `body` stays what the box held: the kept draft is compared against it.
    const bool mentionsSupported = s_commentsComposer.mention.Supported;
    const std::string latchedKey = s_commentsComposer.mention.BackendKey;
    try {
        smatchet::ui::SubmitPendingActionAsync(
            app,
            [appPtr, target, issueId, body, mentionsSupported, latchedKey]() {
                /* PILLAR2_WORKER_ONLY */ // est-latency: <1ms cached config, a config file read after a Save
                const std::string sendBody = smatchet::ui::composer::MentionTextForSend(
                    body, mentionsSupported, latchedKey, target.BackendKey,
                    smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load()));
                return appPtr->SubmitOrQueueComment(target, issueId, sendBody);
            },
            [appPtr, issueId, openGen, draftScope, body](const PendingActionSubmitResult& result) {
                ApplyCommentPostResult(*appPtr, issueId, openGen, draftScope, body, result);
            });
        s_CommentsState.PostInFlight = true;
    } catch (const std::exception& ex) {
        LOG_WARN("CommentsModal: could not start posting a comment on %s: %s", issueId.c_str(), ex.what());
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.comment_failed", "Comment Failed"),
            SmatchetLocalization::T("comments.post_failed", "Failed to post comment."), ToastType::Error);
        return;
    }
    // Truthful state (Pillar 6): online the request is being sent now; offline the result toast says
    // "Comment Queued" as soon as the comment is saved, with no request.
    if (!app.IsTrackerOffline()) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("comments.posting_title", "Posting comment"),
                                              issueId.c_str(), ToastType::Info);
    }
}

/// True when the post box holds something worth posting (not blank, not only whitespace).
bool PostBufHasText() {
    for (const char* p = s_CommentsState.PostBuf.data(); *p != '\0'; ++p) {
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            return true;
        }
    }
    return false;
}

/// The post box itself, with its keyboard contract. Returns true on Ctrl+Enter.
/// - A pending focus request lands here (never while the box is disabled).
/// - Esc is the field viewer shell's (it reads it before this box draws, through the dialog scope): it leaves
///   the box with the typed text intact, since ImGui's own Esc would put back the text from before the caret
///   entered and silently drop the comment, and in a box with no text it closes the viewer, so a caret
///   placed on open does not cost an extra key press.
/// - The id carries this open's generation: a box that was being typed in when another issue's
///   comments replaced it must not carry its text over into the new box.
bool DrawCommentsPostInput(AppController& app, bool disabled, bool readOnlyMode) {
    namespace composer = smatchet::ui::composer;
    CommentsModalState& st = s_CommentsState;
    ImGui::PushID(st.OpenGen);
    composer::ComposerOptions opts;
    opts.preview = true;
    opts.mentions = true;
    static const std::vector<CommentTemplate> kNoTemplates; // the quick comment templates have their own menu
    composer::DrawBar(s_commentsComposer, opts, kNoTemplates, st.PostBuf.data(), CommentsModalState::kPostBufferSize,
                      std::string());
    const ImVec2 boxSize(-FLT_MIN, 80.0f);
    if (composer::PreviewActive(s_commentsComposer)) {
        composer::DrawPreview(s_commentsComposer, st.PostBuf.data(), boxSize);
        st.ComposerActive = false; // the preview has the keyboard, not the box
        // Ctrl+Enter in the preview posts, as it does in the box.
        const bool post =
            s_commentsComposer.previewFocused && (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
                                                  ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter));
        ImGui::PopID();
        return post && !disabled;
    }
    if (composer::ConsumeFocusInput(s_commentsComposer)) {
        ImGui::SetKeyboardFocusHere();
    }
    // A focus request is ignored while a window is being dragged, so the request waits that out.
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (st.FocusComposerPending && !st.PostInFlight && g.MovingWindow == nullptr && !ImGui::IsDragDropActive()) {
        const bool focusMovedAway = st.FocusIdAtKeyboardPost != 0 && ImGui::GetFocusID() != st.FocusIdAtKeyboardPost;
        st.FocusComposerPending = false;
        st.FocusIdAtKeyboardPost = 0;
        if (!readOnlyMode && !focusMovedAway) {
            ImGui::SetKeyboardFocusHere();
        }
    }
    // The placeholder sits inside the empty box; Ctrl+Enter submits (Ui/SmatchetSubmitKeys.h).
    // The people popup's insert runs in the callback, so the draft compare below sees it this frame.
    const bool ctrlEnter = smatchet::ui::SubmitMultilineInput(
        "##CommentsPostBox", st.PostBuf.data(), CommentsModalState::kPostBufferSize, boxSize,
        SmatchetLocalization::T("comments.post_placeholder", "Write a comment (Markdown supported)..."), 0, true,
        composer::InputCallback(), composer::CallbackUserData(s_commentsComposer));
    st.ComposerActive = ImGui::IsItemActive();
    st.PostBoxId = ImGui::GetItemID();
    composer::NoteInput(s_commentsComposer);
    composer::DrawMentionPopup(app, s_commentsComposer, opts);
    if (!st.DraftScope.empty() && st.DraftSynced.compare(st.PostBuf.data()) != 0) {
        // Kept as it changes (an empty box erases the draft), so a close, a replace by another issue or
        // a crash does not lose it. Compared by value, not IsItemEdited: a dictation splice writes the
        // buffer without an edit event. A map update; the file is written off the UI thread.
        st.DraftRestored = false;
        st.DraftSynced = st.PostBuf.data();
        smatchet::drafts::Put(kCommentsDraftSurface, st.DraftScope, st.DraftSynced);
    }
    ImGui::PopID();
    return ctrlEnter && !disabled;
}

/// Draws the post box + Post button, disabled while read-only or a post is in flight. Ctrl+Enter in
/// the box posts like the button; a blank box posts nothing either way. Offline a post is saved to the
/// pending-action queue and sent on reconnect; the hint says so.
void DrawCommentsPostBox(AppController& app, bool readOnlyMode) {
    const bool disabled = readOnlyMode || s_CommentsState.PostInFlight;

    ImGui::Separator();
    if (readOnlyMode) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("comments.disabled_readonly", "(disabled while offline/read-only)"));
    } else if (s_CommentsState.PostInFlight) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.posting", "Posting comment..."));
    } else if (app.IsTrackerOffline()) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.post_offline_hint",
                                                          "Offline \xE2\x80\x94 your comment will be saved and "
                                                          "posted when the tracker is reachable."));
    }

    if (s_CommentsState.DraftRestored && s_CommentsState.PostBuf.data()[0] != '\0') {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("comments.draft_restored",
                                                          "Draft restored from your last session on this issue."));
    }
    if (disabled) {
        ImGui::BeginDisabled();
    }
    const bool ctrlEnter = DrawCommentsPostInput(app, disabled, readOnlyMode);
    const bool hasText = PostBufHasText();
    ImGui::BeginDisabled(!hasText);
    // The button names its key; read-only mode has no key to name.
    const bool clicked =
        smatchet::ui::KeyHintButton(SmatchetLocalization::T("comments.post_button", "Post Comment"),
                                    readOnlyMode ? nullptr : smatchet::ui::CtrlEnterKeyName(), ImVec2(140, 0));
    ImGui::EndDisabled();
    if (disabled) {
        ImGui::EndDisabled();
    }
    s_CommentsState.PostEnabled = !disabled && hasText;

    if ((clicked || ctrlEnter) && s_CommentsState.PostEnabled) {
        const bool fromKeyboard = ctrlEnter && !clicked;
        KickCommentPost(app, s_CommentsState.IssueId, std::string(s_CommentsState.PostBuf.data()),
                        s_CommentsState.OpenGen, s_CommentsState.DraftScope);
        // Sent from the keyboard: the caret returns when the result arrives, or at once when the
        // post could not start.
        s_CommentsState.PostSentFromKeyboard = fromKeyboard && s_CommentsState.PostInFlight;
        s_CommentsState.FocusIdAtKeyboardPost = s_CommentsState.PostSentFromKeyboard ? ImGui::GetFocusID() : 0;
        s_CommentsState.FocusComposerPending = fromKeyboard && !s_CommentsState.PostInFlight;
    } else if (ctrlEnter) {
        // Nothing to post yet: Ctrl+Enter took the caret out of the box, so put it back.
        s_CommentsState.FocusIdAtKeyboardPost = 0;
        s_CommentsState.FocusComposerPending = true;
    }
}

/// The Comments body inside the generic field-viewer shell: freshness cue, thread, post box. The shell
/// owns the popup, header, Close row, Esc / X handling and the discard confirm. State stays in
/// `s_CommentsState` (the load / post-back workers address it), so the shell's static-destruction
/// order is irrelevant — cleanup runs from OnClose, never a destructor.
class CommentsViewerContent final : public IFieldViewerContent {
  public:
    std::string Title() const override { return SmatchetLocalization::T("comments.title", "Comments"); }

    // Before the shell reads Esc: the people popup's Esc closes only the popup, and Ctrl+P toggles the preview.
    void BeforeKeys() override { smatchet::ui::composer::BeginFrame(s_commentsComposer); }

    void DrawBody(AppController& app, bool readOnlyMode) override {
        SyncPendingComments(app);
        const smatchet::offline::DataFreshness freshness = CurrentCommentsFreshness(app);
        DrawCommentsStatusLine(app, freshness);

        // Reserve room for the footer (composer bar + post box + button + status line).
        const float footerH = 80.0f + ImGui::GetFrameHeightWithSpacing() * 2.0f +
                              ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 3.0f;
        const float threadH = ImGui::GetContentRegionAvail().y - footerH;
        ImGui::BeginChild("##CommentsThread", ImVec2(-FLT_MIN, threadH > 0.0f ? threadH : 0.0f), true);
        DrawCommentsThreadPane(app, freshness);
        ImGui::EndChild();

        DrawCommentsPostBox(app, readOnlyMode);
    }

    bool HasUnsavedInput() const override { return s_CommentsState.PostBuf.data()[0] != '\0'; }
    const char* DiscardConfirmTitle() const override { return "Discard comment?"; }
    const char* DiscardConfirmText() const override {
        return SmatchetLocalization::T("comments.discard_confirm", "Discard the comment you're writing?");
    }
    const char* DiscardButtonLabel() const override { return "Discard comment"; }
    const char* KeepButtonLabel() const override { return "Keep writing"; }
    // The user chose to throw the comment away: the kept draft goes with it. A plain close, a replace by
    // another viewer or an exit keeps it for the next open.
    void OnDiscard() override {
        if (!s_CommentsState.DraftScope.empty()) {
            smatchet::drafts::Erase(kCommentsDraftSurface, s_CommentsState.DraftScope);
        }
    }
    // Resets s_CommentsState, so Active=false drops any late load / post post-back.
    void OnClose() override { CloseCommentsModal(); }
};

} // namespace

void OpenCommentsModal(AppController& app, const std::string& issueId, const std::string& prefillBody,
                       CommentsOpenFocus focus) {
    // First: replacing a viewer runs its OnClose, which (for a previous Comments open) resets
    // s_CommentsState — that must happen before this open seeds the state below.
    OpenFieldViewer(std::make_unique<CommentsViewerContent>(), issueId, "comments");
    ResetCommentsState();
    s_CommentsState.IssueId = issueId;
    s_CommentsState.Active = true;
    s_CommentsState.FocusComposerPending = focus == CommentsOpenFocus::Composer;
    // Take the next monotonic token from the file-static counter (survives the reset above) so this
    // open is distinguishable from a prior open's still-in-flight fetch (#1713).
    s_CommentsState.Gen = SmatchetCommentsModalGen::AllocGen(s_genCounter);
    s_CommentsState.OpenGen = s_CommentsState.Gen;
    s_CommentsState.PostBuf.assign(CommentsModalState::kPostBufferSize, '\0');
    const std::string paneKey = app.FocusedCacheBackendKey();
    s_CommentsState.DraftScope = CommentsDraftScope(paneKey, issueId);
    // The people popup lists this pane's people. The kept draft is scoped to the same pane, so its mentions stay.
    // With no pane key (no tracker yet) nothing latches here; the popup then latches the first pane it is drawn for.
    smatchet::ui::composer::LatchPane(s_commentsComposer, paneKey, app.FocusedBackendSupportsMentions());
    if (!prefillBody.empty()) {
        // A template or other caller supplied the text: it is what the user asked for, so it wins over a
        // kept draft (which stays stored until the box is edited). A template belongs to no site, so a mention
        // in it goes in as a plain name.
        const std::string prefill = smatchet::ui::composer::MentionTextFromStore(prefillBody, std::string(), paneKey);
        const std::size_t copyLen = (std::min)(prefill.size(), CommentsModalState::kPostBufferSize - 1);
        std::memcpy(s_CommentsState.PostBuf.data(), prefill.data(), copyLen);
    } else {
        smatchet::drafts::DraftEntry draft;
        if (smatchet::drafts::Get(kCommentsDraftSurface, s_CommentsState.DraftScope, draft) && !draft.Text.empty()) {
            const std::size_t copyLen = (std::min)(draft.Text.size(), CommentsModalState::kPostBufferSize - 1);
            std::memcpy(s_CommentsState.PostBuf.data(), draft.Text.data(), copyLen);
            s_CommentsState.DraftRestored = true;
        }
    }
    s_CommentsState.DraftSynced = s_CommentsState.PostBuf.data(); // what the open filled in is not an edit
    CommentsLoadRequest req;
    req.IssueId = issueId;
    req.Gen = s_CommentsState.Gen;
    // Pillar 6: start from the copies saved with the ticket (in-memory snapshot, no SQLite); the
    // worker parses them.
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    if (tickets) {
        const auto it = std::find_if(tickets->begin(), tickets->end(),
                                     [&issueId](const CachedTicket& t) { return t.id == issueId; });
        if (it != tickets->end()) {
            req.SeedThread = it->GetFieldRichValue(kCommentThreadRichKey);
            req.SeedBlob = it->GetFieldValue("comment");
            // A saved count of 0 already proves the thread is empty, online or not.
            s_CommentsState.Seeded =
                req.SeedThread.empty() && req.SeedBlob.empty() && it->GetFieldValueRef("comments") == "0";
        }
    }
    KickCommentsLoad(app, req);
    SyncPendingComments(app); // this issue's queued comments show from the first frame
}

CommentsModalSnapshot GetCommentsModalSnapshotForTests() {
    CommentsModalSnapshot snap;
    snap.Active = s_CommentsState.Active;
    snap.FetchInFlight = s_CommentsState.FetchInFlight;
    snap.Seeded = s_CommentsState.Seeded;
    snap.SeedPartial = s_CommentsState.SeedPartial;
    snap.FetchFailed = s_CommentsState.FetchFailed;
    snap.CommentCount = s_CommentsState.Comments.size();
    snap.PendingCommentCount = s_CommentsState.PendingComments.size();
    if (!s_CommentsState.Comments.empty()) {
        snap.FirstAuthor = s_CommentsState.Comments.front().Author;
    }
    snap.ComposerActive = s_CommentsState.ComposerActive;
    snap.PostEnabled = s_CommentsState.PostEnabled;
    snap.PostInFlight = s_CommentsState.PostInFlight;
    snap.DraftRestored = s_CommentsState.DraftRestored;
    if (!s_CommentsState.PostBuf.empty()) {
        snap.PostDraft = s_CommentsState.PostBuf.data();
    }
    return snap;
}
