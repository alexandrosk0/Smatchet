// SMATCHET_DEVIATION(rule=tu-line-ceiling; reason=comments window TU over the 1,200-line advisory ceiling after attachments S7b; split in debt 2026-12-21-comments-modal-tu-split; owner=orchestrator; revisit=2027-06-30)
#include "SmatchetCommentsModalUi.h"

#include "AiChatTimestamp.h"
#include "AppController.h"
#include "AttachmentStagingPure.h"
#include "CachedTicketTypes.h"
#include "CommentDraftKeys.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DataFreshnessCue.h"
#include "DictationInsertionRouter.h"
#include "DraftStore.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerIssueMutations.h"
#include "Logger.h"
#include "MarkdownPreviewRender.h"
#include "OfflineFirstPure.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "ScopeExit.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "TicketFieldEditor_detail.h" // LatchDrawingPaneTarget
#include "Tracker/CommentBlobFormatPure.h"
#include "Tracker/IssueDraft.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetAttachmentChips.h"
#include "Ui/SmatchetCommentsModalGenPure.h"
#include "Ui/SmatchetCommentsModalSeedPure.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetFileDrop.h"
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
#include <set>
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
    /// The pane this window was opened from. The thread is read from, and a comment posted to, that pane's tracker
    /// whichever pane hosts the window by then (#3176). Read it through CommentsTarget.
    PendingActionTarget Target;
    std::vector<TrackerIssueComment> Comments;
    /// Parsed Markdown per comment body, index-aligned with `Comments`; rebuilt when the sizes
    /// diverge or the font size changes, so the thread is not
    /// re-parsed every frame the modal is open.
    std::vector<MarkdownPreviewRender::PreviewPlanPtr> BodyPlans;
    float BodyPlansFontSize = 0.0f;
    /// Last drawn height of each comment (header + body + separator, incl. trailing item
    /// spacing), or <= 0 when not yet measured at `BodyHeightsWidth`. Off-screen comments with a
    /// known height draw as a spacer instead of re-emitting every word each frame (Pillar 1).
    std::vector<float> BodyHeights;
    float BodyHeightsWidth = 0.0f;
    ImGuiID BodyHeightsFontId = 0;
    bool FetchInFlight = false;
    bool PostInFlight = false;
    /// The user's comment went through and no load has finished since: the next one brings it.
    bool PostedSinceLoad = false;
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
    /// The pane's site key changed, so the kept draft has to follow (FollowDraftScope).
    bool DraftScopeMoves = false;
    /// The post box was filled from a draft kept by an earlier open, and nothing was typed since.
    bool DraftRestored = false;
    /// The post box text as of the last draft hand-over (or as filled at open / cleared by a post).
    /// Compared with PostBuf each frame so a dictation splice, which raises no edit event, is kept too.
    std::string DraftSynced;
    /// The post box's ImGui id, as of the last draw: a clear from outside the draw reloads its text state.
    ImGuiID PostBoxId = 0;

    /// Files staged for this comment (dropped on the window, pasted in the box): the composer owns them until a post
    /// hands them off. Kept in the draft store beside the text, under kCommentsAttachmentsDraftSurface.
    std::vector<StagedAttachment> Files;
    smatchet::ui::AttachmentChipStrip Chips;
    /// Files kept by an earlier open, being checked on a worker (ResolveStagedAsync) before they show as chips.
    std::vector<StagedAttachment> Restoring;
    std::uint64_t RestoreTicket = 0;
    bool RestorePending = false;
    /// Kept files an earlier open's post still owns (its result has not landed): no chip, never discarded, and Post
    /// waits until the result says which went out (forgotten) and which failed (back as chips).
    std::vector<StagedAttachment> HeldByPost;
    /// The chip list as last handed to the draft store (or as restored at open), and the staged ids it names.
    std::string ChipsSynced;
    std::vector<std::string> ChipsSyncedIds;
};

/// The draft store surface of the post box (DraftStore.h).
constexpr const char* kCommentsDraftSurface = "comments";

/// The draft store surface of the post box's staged files (ChipsDraftText), under the same scope as the text,
/// following the text draft's lifecycle.
constexpr const char* kCommentsAttachmentsDraftSurface = smatchet::drafts::kCommentsAttachmentsSurface;

/// The draft scopes of the posts still running, one entry per post: a window closed and opened again meanwhile shares
/// the scope of a post it did not start. UI thread only.
std::vector<std::string> s_postingScopes;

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

/// Staged ids owned by a post whose result has not landed. Outside CommentsModalState so a close and reopen of the
/// same issue, which restores the kept chip list, never offers or discards a file a post still owns (contract 7).
std::set<std::string> s_postOwnedFiles;
/// Tickets of a closed window: files still being prepared (discarded when they land; a closed window never shows
/// them) and checks of kept files (dropped when they land). Drained at the next open and while one is open; files
/// that land after the last close are left to the startup sweep.
std::vector<std::uint64_t> s_closedStagingTickets;
std::vector<std::uint64_t> s_closedResolveTickets;

bool OwnedByPost(const std::string& stagedId) { return s_postOwnedFiles.count(stagedId) != 0; }

/// Resets the comments state. The post box registers PostBuf with the dictation router while it has the
/// caret, and the router keeps that pointer past blur as its sticky target, so the buffer is unregistered
/// before the reset frees it.
void ResetCommentsState() {
    smatchet::ui::composer::Reset(s_commentsComposer);
    if (!s_CommentsState.PostBuf.empty()) {
        g_dictationRouter.UnregisterInputText(s_CommentsState.PostBuf.data());
    }
    // Tickets still out go to the file-static lists, or their copies would stay until the startup sweep.
    smatchet::ui::ForgetChips(s_CommentsState.Chips);
    s_closedStagingTickets.insert(s_closedStagingTickets.end(), s_CommentsState.Chips.Orphaned.begin(),
                                  s_CommentsState.Chips.Orphaned.end());
    if (s_CommentsState.RestorePending) {
        s_closedResolveTickets.push_back(s_CommentsState.RestoreTicket);
    }
    s_CommentsState = CommentsModalState{};
}

void CloseCommentsModal() { ResetCommentsState(); }

/// The opening pane's tracker as it is now: a client rebuilt for the same site (a new token) and the last probe are
/// taken over, another site never is. A pane that had no tracker yet at open takes the one it gets. The account of a
/// write is not read here, since this is asked on every frame: see KickCommentPost. UI thread.
const PendingActionTarget& CommentsTarget(const AppController& app) {
    PendingActionTarget& target = s_CommentsState.Target;
    target.Connectivity = app.GetLastTrackerConnectivityState();
    LatchedBackend now = app.LatchPaneBackend(target.PaneId);
    const bool unchanged = now.Backend == target.Backend && now.Generation == target.BackendGeneration &&
                           now.CacheKey == target.BackendKey;
    if (unchanged || !now.Backend ||
        !smatchet::cache_keys::StartedKeyCoversKey(g_ui.cfg, target.BackendKey, now.CacheKey)) {
        return target;
    }
    if (now.CacheKey != target.BackendKey) { // set up, or its Linear user known, since the window opened
        const ITrackerCollaboration* people = now.Backend->Collaboration();
        smatchet::ui::composer::RelatchPane(s_commentsComposer, now.CacheKey,
                                            people != nullptr && people->SupportsMentions());
        s_CommentsState.DraftScopeMoves = true;
    }
    target.Backend = std::move(now.Backend);
    target.BackendKey = std::move(now.CacheKey);
    target.BackendGeneration = now.Generation;
    return target;
}

/// The opening pane's site has another key now: its kept text and files go along, or the next open would not find them.
/// Not while a post from there runs, also one of an earlier open: its result settles the entries it was sent from. A
/// draft that already waits under the new key is left alone, and this window keeps its own where it is.
void FollowDraftScope() {
    CommentsModalState& st = s_CommentsState;
    if (!st.DraftScopeMoves || st.PostInFlight ||
        std::find(s_postingScopes.begin(), s_postingScopes.end(), st.DraftScope) != s_postingScopes.end()) {
        return;
    }
    st.DraftScopeMoves = false;
    const std::string scope = CommentsDraftScope(st.Target.BackendKey, st.IssueId);
    const std::vector<std::string> surfaces = {kCommentsDraftSurface, kCommentsAttachmentsDraftSurface};
    if (!smatchet::drafts::GetAll(scope, surfaces).empty()) {
        return;
    }
    bool stored = true;
    for (const auto& entry : smatchet::drafts::GetAll(st.DraftScope, surfaces)) {
        stored = smatchet::drafts::Put(entry.first, scope, entry.second) && stored;
    }
    if (!stored) {
        smatchet::drafts::EraseAll(scope, surfaces); // over a bound: all of it stays where it was
        return;
    }
    smatchet::drafts::EraseAll(st.DraftScope, surfaces);
    st.DraftScope = scope;
}

/// Whether the opening pane's tracker takes attachments.
bool CommentsTargetTakesFiles() {
    const std::shared_ptr<ITrackerBackend>& backend = s_CommentsState.Target.Backend;
    const ITrackerIssueMutations* mutations = backend ? backend->Mutations() : nullptr;
    return mutations != nullptr && mutations->SupportsAttachments();
}

/// Where one comments load starts: the copies saved with the ticket (parsed on the worker) and
/// whether to ask the tracker even while the last probe says it is unreachable (an explicit Retry).
struct CommentsLoadRequest {
    std::string IssueId;
    PendingActionTarget Target; ///< whose thread is read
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
        app.UpdateCachedCommentsFromThread(CommentsTarget(app), issueId, st.Comments, st.PostedSinceLoad);
        st.PostedSinceLoad = false;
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
    // A completion: the final update alone clears FetchInFlight, so a queue overflow must not drop it.
    appPtr->PostCompletionToMainThread([appPtr, gen, issueId, update = std::move(update)]() mutable {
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
    if (!req.ForceNetwork && smatchet::offline::IsOfflineState(req.Target.Connectivity)) {
        result.ErrorKind = TrackerErrorKind::Transport;
    } else {
        Result<std::vector<TrackerIssueComment>, TrackerError> fetched =
            appPtr->FetchIssueCommentsTyped(req.Target, req.IssueId);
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
    req.Target = CommentsTarget(app);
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
            MarkdownPreviewRender::BuildPlan(smatchet::tracker::CommentBodyDisplayMarkdown(c), *plan);
            st.BodyPlans.push_back(std::move(plan));
        }
        st.BodyPlansFontSize = fontSize;
        st.BodyHeightsWidth = -1.0f;
    }
    const ImGuiID fontId = ImGui::GetFont()->FontId; // another font of the same size wraps the text differently
    if (st.BodyHeightsWidth != width || st.BodyHeightsFontId != fontId || st.BodyHeights.size() != st.Comments.size()) {
        st.BodyHeightsFontId = fontId;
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
    // The same issue key can be another issue on another site, and another user's comment is theirs to see.
    const std::string& paneKey = CommentsTarget(app).BackendKey;
    const auto isOfThisPane = [&paneKey](const std::string& key) {
        return key == paneKey || // or the same Linear user, known since either was written
               smatchet::cache_keys::IsSameLinearSiteIdentified(g_ui.cfg, paneKey, key) ||
               smatchet::cache_keys::IsSameLinearSiteIdentified(g_ui.cfg, key, paneKey);
    };
    const auto addIfThisIssue = [&](const PendingActionRecord& row, bool failed) {
        PendingCommentView view;
        std::int64_t queuedAt = 0;
        if (row.Kind == commentKind && row.IssueKey == st.IssueId && isOfThisPane(row.BackendKey) &&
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
            MarkdownPreviewRender::BuildPlan(smatchet::tracker::CommentBodyDisplayMarkdown(view.Body, false),
                                             *view.Plan);
        }
        st.PendingPlansFontSize = fontSize;
    }
    const MarkdownPreviewRender::Options bodyOpts = CommentBodyRenderOptions();
    ImGui::PushID("pending"); // the comments of the thread are numbered too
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
    ImGui::PopID();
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
smatchet::offline::DataFreshness CurrentCommentsFreshness() {
    const CommentsModalState& st = s_CommentsState;
    smatchet::offline::FreshnessInputs in;
    // An empty list is data only when it is known: the saved count is 0 (Seeded) or a load
    // finished without failing.
    in.HasCache = !st.Comments.empty() || st.Seeded || (!st.FetchInFlight && !st.FetchFailed);
    in.Live = !st.Seeded && !st.FetchFailed;
    in.InFlight = st.FetchInFlight;
    in.LastAttemptFailed = st.FetchFailed;
    in.Connectivity = st.Target.Connectivity;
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

/// The draft store text of the staged files, in the queued create's format (IssueDraftHelpers::ToJson: only its
/// attachment list is filled), so a kept file carries its size and SHA-256 like a draft row's. Empty when there are
/// none, so the stored entry is erased.
std::string ChipsDraftText(const std::vector<StagedAttachment>& files) {
    IssueDraft holder;
    for (const StagedAttachment& file : files) {
        if (!file.StagedId.empty()) { // only the app's own copies are kept: a path from elsewhere is not the composer's
            holder.StagedAttachments.push_back(file);
        }
    }
    return holder.StagedAttachments.empty() ? std::string() : IssueDraftHelpers::ToJson(holder);
}

/// The files of a stored chip list. A list that does not parse is skipped and logged: its files are left to the
/// sweep, and the comment's text is restored as usual.
std::vector<StagedAttachment> ParseChipsDraft(const std::string& text) {
    IssueDraft holder;
    std::string error;
    if (!IssueDraftHelpers::FromJson(text, holder, error)) {
        LOG_WARN("CommentsModal: a kept list of attached files could not be read: %s", error.c_str());
        return std::vector<StagedAttachment>();
    }
    std::vector<StagedAttachment> files;
    for (StagedAttachment& file : holder.StagedAttachments) {
        if (!file.StagedId.empty()) {
            files.push_back(std::move(file));
        }
    }
    return files;
}

/// The staged ids a post handed off (sent or queued): from then on the queue owns them.
std::vector<std::string> HandedOffIds(const std::vector<AttachmentSubmitOutcome>& perFile) {
    std::vector<std::string> ids;
    for (const AttachmentSubmitOutcome& outcome : perFile) {
        if (outcome.K != PendingActionSubmitResult::Kind::Failed) {
            ids.push_back(outcome.StagedId);
        }
    }
    return ids;
}

/// Drops the files named in `ids` from `files` without discarding them.
void ForgetFiles(std::vector<StagedAttachment>& files, const std::vector<std::string>& ids) {
    files.erase(std::remove_if(files.begin(), files.end(),
                               [&ids](const StagedAttachment& file) {
                                   return std::find(ids.begin(), ids.end(), file.StagedId) != ids.end();
                               }),
                files.end());
}

/// A post that failed after some files went out: the kept chip list no longer offers those files, whether or not the
/// window is still open.
void ForgetFilesInChipsDraft(const std::string& draftScope, const std::vector<std::string>& ids) {
    smatchet::drafts::DraftEntry kept;
    if (ids.empty() || draftScope.empty() ||
        !smatchet::drafts::Get(kCommentsAttachmentsDraftSurface, draftScope, kept)) {
        return;
    }
    std::vector<StagedAttachment> files = ParseChipsDraft(kept.Text);
    ForgetFiles(files, ids);
    smatchet::drafts::Put(kCommentsAttachmentsDraftSurface, draftScope, ChipsDraftText(files));
}

/// The kept files checked at open: each one still in the store becomes a chip; one that is gone becomes a failed chip
/// that can only be removed. No disk access here: the worker checked them.
void PollRestoredChips(AppController& app) {
    CommentsModalState& st = s_CommentsState;
    std::vector<StagedAttachmentEvent> events;
    if (!st.RestorePending || !app.PollStaged(st.RestoreTicket, events)) {
        return;
    }
    st.RestorePending = false;
    for (const StagedAttachment& kept : st.Restoring) {
        const auto found = std::find_if(events.begin(), events.end(), [&kept](const StagedAttachmentEvent& event) {
            return event.StagedId == kept.StagedId;
        });
        if (found != events.end() && found->Ok) {
            StagedAttachment file = kept;
            file.AbsPath = found->AbsPath;
            st.Files.push_back(std::move(file));
        } else {
            st.Chips.Failures.push_back(
                {smatchet::ui::ChipLabel(kept.FileName, kept.SizeBytes),
                 SmatchetLocalization::T("attachments.chip.gone", "The file is no longer available")});
        }
    }
    st.Restoring.clear();
}

/// Keeps the chip list in the draft store as it changes.
void SyncChipsDraft() {
    CommentsModalState& st = s_CommentsState;
    if (st.DraftScope.empty()) {
        return;
    }
    // The whole list: files a post still holds and kept files still being checked stay in it beside the ready ones,
    // so a file added meanwhile is kept too. Compared by staged id each frame; the text is built only on a change.
    std::vector<std::string> ids;
    for (const std::vector<StagedAttachment>* list : {&st.HeldByPost, &st.Restoring, &st.Files}) {
        for (const StagedAttachment& file : *list) {
            ids.push_back(file.StagedId);
        }
    }
    if (ids == st.ChipsSyncedIds) {
        return;
    }
    st.ChipsSyncedIds = std::move(ids);
    std::vector<StagedAttachment> all = st.HeldByPost;
    all.insert(all.end(), st.Restoring.begin(), st.Restoring.end());
    all.insert(all.end(), st.Files.begin(), st.Files.end());
    std::string text = ChipsDraftText(all);
    if (text != st.ChipsSynced) {
        st.ChipsSynced = std::move(text);
        smatchet::drafts::Put(kCommentsAttachmentsDraftSurface, st.DraftScope, st.ChipsSynced);
    }
}

/// Tickets left by a closed window: copies that land are discarded, checks that land are dropped.
void DrainClosedTickets(AppController& app) {
    smatchet::ui::DrainOrphanTickets(app, s_closedStagingTickets);
    std::vector<StagedAttachmentEvent> events;
    for (std::size_t i = 0; i < s_closedResolveTickets.size();) {
        if (app.PollStaged(s_closedResolveTickets[i], events)) {
            s_closedResolveTickets.erase(s_closedResolveTickets.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

/// Once a frame while the window is open: kept files checked, staged files landed, the chip list kept.
void TickCommentChips(AppController& app) {
    DrainClosedTickets(app);
    PollRestoredChips(app);
    smatchet::ui::PollChips(app, s_CommentsState.Chips, s_CommentsState.Files);
    SyncChipsDraft();
}

/// The comment cannot be posted while a file is still being prepared or a kept file is being checked.
bool CommentFilesPreparing() {
    return smatchet::ui::AnyChipPreparing(s_CommentsState.Chips) || s_CommentsState.RestorePending ||
           !s_CommentsState.HeldByPost.empty();
}

/// What a post carried, for its result: the text and the chip list as they were when it went out, and what became of
/// each file.
struct PostedComment {
    std::string Body;
    std::string ChipsText;
    std::vector<StagedAttachment> Files;
    std::vector<AttachmentSubmitOutcome> PerFile;
};

/// UI-thread end of a post: toast what actually happened (posted, saved offline, or failed). A posted
/// or queued comment clears the box — a queued one shows in the thread from the queue snapshot — and a
/// posted one reloads the thread. Only the same open of this issue's modal is touched (OpenGen).
/// Files that went out (sent or queued) are forgotten, never discarded, whatever the result: on a failure the text
/// and the other files stay, and the toast names the file that was refused.
void ApplyCommentPostResult(AppController& app, const std::string& issueId, int openGen, const std::string& draftScope,
                            const PostedComment& posted, const PendingActionSubmitResult& result) {
    const auto posting = std::find(s_postingScopes.begin(), s_postingScopes.end(), draftScope);
    if (posting != s_postingScopes.end()) {
        s_postingScopes.erase(posting);
    }
    const std::string& postedBody = posted.Body;
    const std::vector<std::string> handedOff = HandedOffIds(posted.PerFile);
    for (const StagedAttachment& file : posted.Files) {
        s_postOwnedFiles.erase(file.StagedId);
    }
    if (result.K != PendingActionSubmitResult::Kind::Failed && !draftScope.empty()) {
        // Sent or saved to the queue: the draft is done, whether or not the modal is still open. Only
        // while it still holds what was posted: text typed since stays, and so do files added since.
        smatchet::drafts::EraseIfText(kCommentsDraftSurface, draftScope, postedBody);
        if (!posted.ChipsText.empty()) {
            smatchet::drafts::EraseIfText(kCommentsAttachmentsDraftSurface, draftScope, posted.ChipsText);
        }
    }
    ForgetFilesInChipsDraft(draftScope, handedOff);
    if (s_CommentsState.Active && s_CommentsState.DraftScope == draftScope) {
        // The files that went out belong to the queue now.
        ForgetFiles(s_CommentsState.Files, handedOff);
        // A later open held this post's files: the ones that did not go out are the composer's again.
        std::vector<StagedAttachment>& held = s_CommentsState.HeldByPost;
        for (std::size_t i = 0; i < held.size();) {
            const std::string& heldId = held[i].StagedId;
            const bool ours = std::any_of(posted.Files.begin(), posted.Files.end(),
                                          [&heldId](const StagedAttachment& f) { return f.StagedId == heldId; });
            if (!ours) {
                ++i;
                continue;
            }
            if (std::find(handedOff.begin(), handedOff.end(), held[i].StagedId) == handedOff.end()) {
                s_CommentsState.Files.push_back(held[i]);
            }
            held.erase(held.begin() + static_cast<std::ptrdiff_t>(i));
        }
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
            smatchet::ui::QueuedWriteText(
                result,
                SmatchetLocalization::T("comments.queued_body", "Saved offline; it will be posted when the tracker is "
                                                                "reachable.")),
            result.HeldForAccount || result.HeldForSite ? ToastType::Warning : ToastType::Info);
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
        // The window closed meanwhile. A text it never stored (an unedited template) is kept now, unless another
        // draft is there.
        smatchet::drafts::DraftEntry kept;
        if (result.K == PendingActionSubmitResult::Kind::Failed && !draftScope.empty() &&
            !smatchet::drafts::Get(kCommentsDraftSurface, draftScope, kept)) {
            smatchet::drafts::Put(kCommentsDraftSurface, draftScope, postedBody);
        }
        // A later open of this issue restored the comment being posted as a draft: now that it went
        // through, clear it, or the box invites posting it twice (#2459).
        if (SmatchetCommentsModalGen::PostedBodyRestoredAsDraft(
                result.K != PendingActionSubmitResult::Kind::Failed, s_CommentsState.Active, s_CommentsState.DraftScope,
                draftScope, s_CommentsState.DraftRestored,
                // A closed window has no post box (PostBuf is empty): a null data() must not become a string.
                s_CommentsState.PostBuf.empty() ? std::string() : std::string(s_CommentsState.PostBuf.data()),
                postedBody)) {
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
        s_CommentsState.Chips.Failures.clear();
    }
    if (result.K == PendingActionSubmitResult::Kind::Sent) {
        s_CommentsState.PostedSinceLoad = true;
        ReloadComments(app, /*forceNetwork=*/false);
    }
}

/// Post on a worker (Pillar 2): sent now, or saved to the pending-action queue when the tracker is
/// unreachable (Pillar 6). As with the load, PostInFlight is published only after the launch returned
/// and the worker always posts a result, a throw included, so Post can never stay disabled.
void KickCommentPost(AppController& app, const std::string& issueId, const std::string& body,
                     const std::vector<StagedAttachment>& files, int openGen, const std::string& draftScope) {
    AppController* appPtr = &app;
    // The opening pane's tracker, never the focused one's: a script can move focus while the comment is typed (#3176).
    PendingActionTarget target = CommentsTarget(app);
    const PendingActionTarget now = app.LatchPendingActionTargetForPane(target.PaneId);
    if (now.BackendKey == target.BackendKey) {
        target.QueuedAccount = now.QueuedAccount; // whose comment this is, read as the user posts it
    }
    // Mentions go out as mentions only to the site whose people were listed (checked on the worker: right before
    // the send). `body` stays what the box held: the kept draft is compared against it.
    const bool mentionsSupported = s_commentsComposer.mention.Supported;
    const std::string latchedKey = s_commentsComposer.mention.BackendKey;
    std::vector<PendingAttachmentRef> refs;
    for (const StagedAttachment& file : files) {
        refs.push_back({file.StagedId, file.FileName, file.SizeBytes, file.Sha256});
    }
    // Written by the worker before it posts the result, read by the result on this thread.
    const auto posted = std::make_shared<PostedComment>();
    posted->Body = body;
    posted->ChipsText = ChipsDraftText(files);
    posted->Files = files;
    try {
        smatchet::ui::SubmitPendingActionAsync(
            app,
            [appPtr, target, issueId, body, refs, posted, mentionsSupported, latchedKey]() {
                /* PILLAR2_WORKER_ONLY */ // est-latency: <1ms cached config, a config file read after a Save
                const std::string sendBody = smatchet::ui::composer::MentionTextForSend(
                    body, mentionsSupported, latchedKey, target.BackendKey,
                    smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load()));
                if (refs.empty()) {
                    return appPtr->SubmitOrQueueComment(target, issueId, sendBody);
                }
                // Each file is uploaded (or queued) first; the comment waits for any that were queued.
                return appPtr->SubmitOrQueueCommentWithAttachments(target, issueId, sendBody, refs, &posted->PerFile);
            },
            [appPtr, issueId, openGen, draftScope, posted](const PendingActionSubmitResult& result) {
                ApplyCommentPostResult(*appPtr, issueId, openGen, draftScope, *posted, result);
            });
        s_CommentsState.PostInFlight = true;
        s_postingScopes.push_back(draftScope); // released by the result, as the files are
        for (const StagedAttachment& file : files) {
            s_postOwnedFiles.insert(file.StagedId); // released by the result, which always comes
        }
    } catch (const std::exception& ex) {
        LOG_WARN("CommentsModal: could not start posting a comment on %s: %s", issueId.c_str(), ex.what());
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.comment_failed", "Comment Failed"),
            SmatchetLocalization::T("comments.post_failed", "Failed to post comment."), ToastType::Error);
        return;
    }
    // Truthful state (Pillar 6): online the request is being sent now; offline the result toast says
    // "Comment Queued" as soon as the comment is saved, with no request.
    if (!smatchet::offline::IsOfflineState(target.Connectivity)) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("comments.posting_title", "Posting comment"),
                                              issueId.c_str(), ToastType::Info);
    }
}

/// Ctrl+V or Shift+Insert in the post box with copied files or an image on the clipboard: they become chips. Text on
/// the clipboard wins, so a text paste is never turned into a file; ImGui pastes it. The box is disabled while a post
/// is in flight, so a paste never meets one.
void HandleCommentsPaste(AppController& app) {
    if (smatchet::ui::FilePastePressed(app, CommentsTargetTakesFiles())) {
        smatchet::ui::StageChipClipboard(app, s_CommentsState.Chips);
    }
}

/// The drop zone is the whole comments window: a drop anywhere on it attaches to the comment being written and never
/// reaches the Plan Docs viewer behind it. The body is drawn inside the field viewer shell's child region, so the zone
/// is the root window's rect (title bar and Close row included); the hover outline is drawn on the body.
void HandleCommentsDrop(AppController& app, bool readOnlyMode) {
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    if (window == nullptr || window->RootWindow == nullptr) {
        return;
    }
    const ImRect zone = window->RootWindow->Rect();
    std::vector<std::string> dropped;
    if (!smatchet::ui::FileDropZone("comments window", zone.Min.x, zone.Min.y, zone.Max.x, zone.Max.y, dropped)) {
        return;
    }
    if (readOnlyMode) {
        return; // taken, so nothing opens behind the window; the post box says why it is disabled
    }
    if (!CommentsTargetTakesFiles()) {
        smatchet::ui::ToastAttachmentsUnsupported();
        return;
    }
    if (s_CommentsState.PostInFlight) {
        smatchet::ui::ToastAttachmentsWaitForSend();
        return;
    }
    smatchet::ui::StageChipFiles(app, s_CommentsState.Chips, dropped, smatchet::staging::StageOrigin::Drop);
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
    if (st.ComposerActive && !disabled) {
        HandleCommentsPaste(app);
    }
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
    } else if (CommentFilesPreparing()) {
        ImGui::TextDisabled("%s",
                            SmatchetLocalization::T("attachments.wait_preparing", "Wait until the files are ready"));
    } else if (smatchet::offline::IsOfflineState(s_CommentsState.Target.Connectivity)) {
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
    smatchet::ui::DrawChipStrip("##CommentChips", app, s_CommentsState.Chips, s_CommentsState.Files, disabled);
    // A comment needs text (the tracker posts no empty comment), and waits for files still being prepared.
    const bool hasText = PostBufHasText() && !CommentFilesPreparing();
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
                        s_CommentsState.Files, s_CommentsState.OpenGen, s_CommentsState.DraftScope);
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
    explicit CommentsViewerContent(AppController& app) : app_(app) {}

    std::string Title() const override { return SmatchetLocalization::T("comments.title", "Comments"); }

    // Before the shell reads Esc: the people popup's Esc closes only the popup, and Ctrl+P toggles the preview.
    void BeforeKeys() override { smatchet::ui::composer::BeginFrame(s_commentsComposer); }

    void DrawBody(AppController& app, bool readOnlyMode) override {
        CommentsTarget(app); // this frame's client of the opening pane, and the app's last probe
        FollowDraftScope();
        SyncPendingComments(app);
        TickCommentChips(app);
        const smatchet::offline::DataFreshness freshness = CurrentCommentsFreshness();
        DrawCommentsStatusLine(app, freshness);

        // Reserve room for the footer (composer bar + post box + chip strip + button + status line).
        const CommentsModalState& st = s_CommentsState;
        const bool stripShown = !st.Files.empty() || !st.Chips.Pending.empty() || !st.Chips.Failures.empty();
        const float footerH = 80.0f + ImGui::GetFrameHeightWithSpacing() * 2.0f +
                              ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 3.0f +
                              (stripShown ? smatchet::ui::ChipStripHeight() : 0.0f);
        const float threadH = ImGui::GetContentRegionAvail().y - footerH;
        ImGui::BeginChild("##CommentsThread", ImVec2(-FLT_MIN, threadH > 0.0f ? threadH : 0.0f), true);
        DrawCommentsThreadPane(app, freshness);
        ImGui::EndChild();

        DrawCommentsPostBox(app, readOnlyMode);
        HandleCommentsDrop(app, readOnlyMode);
    }

    // Typed text, or a file attached, being prepared or kept from an earlier open. Not while a post runs: closing does
    // not stop it, and the kept draft stays until its result settles it (#3241).
    bool HasUnsavedInput() const override {
        const CommentsModalState& st = s_CommentsState;
        if (st.PostInFlight) {
            return false;
        }
        return st.PostBuf.data()[0] != '\0' || !st.Files.empty() || CommentFilesPreparing() || !st.Restoring.empty();
    }
    const char* DiscardConfirmTitle() const override { return "Discard comment?"; }
    const char* DiscardConfirmText() const override {
        return SmatchetLocalization::T("comments.discard_confirm", "Discard the comment you're writing?");
    }
    const char* DiscardButtonLabel() const override { return "Discard comment"; }
    const char* KeepButtonLabel() const override { return "Keep editing"; }
    // The user chose to throw the comment away: the kept draft goes with it, and so do its files, which were never
    // handed off. A post in flight owns its files, so they are only forgotten. A plain close, a replace by another
    // viewer or an exit keeps the draft and its files for the next open.
    void OnDiscard() override {
        CommentsModalState& st = s_CommentsState;
        if (!st.DraftScope.empty()) {
            // Only the text this open showed or stored: a draft it never showed (opened from a template) stays kept.
            smatchet::drafts::EraseIfText(kCommentsDraftSurface, st.DraftScope, st.DraftSynced);
            smatchet::drafts::Erase(kCommentsAttachmentsDraftSurface, st.DraftScope);
        }
        if (st.PostInFlight) {
            st.Files.clear();
            smatchet::ui::ForgetChips(st.Chips);
            return;
        }
        // Kept files being checked are the composer's: those a post owns went to HeldByPost at open, and are left
        // to the post.
        std::vector<std::string> kept;
        for (const StagedAttachment& file : st.Restoring) {
            kept.push_back(file.StagedId);
        }
        app_.DiscardStaged(kept);
        st.Restoring.clear();
        smatchet::ui::DiscardChips(app_, st.Chips, st.Files);
    }
    // Resets s_CommentsState, so Active=false drops any late load / post post-back.
    void OnClose() override { CloseCommentsModal(); }

  private:
    AppController& app_;
};

} // namespace

void OpenCommentsModal(AppController& app, const std::string& issueId, const std::string& prefillBody,
                       CommentsOpenFocus focus) {
    // First: replacing a viewer runs its OnClose, which (for a previous Comments open) resets
    // s_CommentsState — that must happen before this open seeds the state below.
    OpenFieldViewer(std::make_unique<CommentsViewerContent>(app), issueId, "comments");
    ResetCommentsState();
    s_CommentsState.IssueId = issueId;
    s_CommentsState.Active = true;
    s_CommentsState.FocusComposerPending = focus == CommentsOpenFocus::Composer;
    // Take the next monotonic token from the file-static counter (survives the reset above) so this
    // open is distinguishable from a prior open's still-in-flight fetch (#1713).
    s_CommentsState.Gen = SmatchetCommentsModalGen::AllocGen(s_genCounter);
    s_CommentsState.OpenGen = s_CommentsState.Gen;
    s_CommentsState.PostBuf.assign(CommentsModalState::kPostBufferSize, '\0');
    s_CommentsState.Target = LatchDrawingPaneTarget(app);
    const std::string paneKey = s_CommentsState.Target.BackendKey;
    s_CommentsState.DraftScope = CommentsDraftScope(paneKey, issueId);
    // The people popup lists this pane's people. The kept draft is scoped to the same pane, so its mentions stay.
    // With no pane key (no tracker yet) nothing latches here; the popup then latches the first pane it is drawn for.
    const std::shared_ptr<ITrackerBackend>& backend = s_CommentsState.Target.Backend;
    const ITrackerCollaboration* people = backend ? backend->Collaboration() : nullptr;
    smatchet::ui::composer::LatchPane(s_commentsComposer, paneKey, people != nullptr && people->SupportsMentions());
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
    // Files kept with the draft come back as chips once a worker has checked they are still in the store. A template
    // replaces only the text.
    DrainClosedTickets(app);
    smatchet::drafts::DraftEntry keptChips;
    if (smatchet::drafts::Get(kCommentsAttachmentsDraftSurface, s_CommentsState.DraftScope, keptChips)) {
        s_CommentsState.ChipsSynced = keptChips.Text;
        // A file a post still owns (closed while it was being posted) is held, not checked: no chip, never
        // discarded, until the post's result says whether it went out.
        for (StagedAttachment& file : ParseChipsDraft(keptChips.Text)) {
            (OwnedByPost(file.StagedId) ? s_CommentsState.HeldByPost : s_CommentsState.Restoring)
                .push_back(std::move(file));
        }
        for (const std::vector<StagedAttachment>* list : {&s_CommentsState.HeldByPost, &s_CommentsState.Restoring}) {
            for (const StagedAttachment& file : *list) {
                s_CommentsState.ChipsSyncedIds.push_back(file.StagedId);
            }
        }
        if (!s_CommentsState.Restoring.empty()) {
            std::vector<std::string> ids;
            for (const StagedAttachment& file : s_CommentsState.Restoring) {
                ids.push_back(file.StagedId);
            }
            s_CommentsState.RestoreTicket = app.ResolveStagedAsync(ids);
            s_CommentsState.RestorePending = true;
        }
    }
    CommentsLoadRequest req;
    req.IssueId = issueId;
    req.Target = s_CommentsState.Target;
    req.Gen = s_CommentsState.Gen;
    // Pillar 6: start from the copies saved with the ticket (in-memory snapshot, no SQLite); the
    // worker parses them.
    if (const auto saved = app.TicketsSnapshotForTarget(s_CommentsState.Target)) {
        for (const CachedTicket& ticket : *saved) {
            if (ticket.id != issueId) {
                continue;
            }
            req.SeedThread = ticket.GetFieldRichValue(kCommentThreadRichKey);
            req.SeedBlob = ticket.GetFieldValue("comment");
            // A saved count of 0 already proves the thread is empty, online or not.
            s_CommentsState.Seeded =
                req.SeedThread.empty() && req.SeedBlob.empty() && ticket.GetFieldValueRef("comments") == "0";
            break;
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
    snap.TakesFiles = CommentsTargetTakesFiles();
    snap.PaneKey = s_CommentsState.Target.BackendKey;
    snap.DraftRestored = s_CommentsState.DraftRestored;
    if (!s_CommentsState.PostBuf.empty()) {
        snap.PostDraft = s_CommentsState.PostBuf.data();
    }
    snap.AttachedFiles = s_CommentsState.Files.size();
    snap.PreparingFiles = s_CommentsState.Chips.Pending.size() + (s_CommentsState.RestorePending ? 1u : 0u);
    snap.FailedFiles = s_CommentsState.Chips.Failures.size();
    snap.HeldByPostFiles = s_CommentsState.HeldByPost.size();
    snap.ClosedTickets = s_closedStagingTickets.size() + s_closedResolveTickets.size();
    for (const StagedAttachment& file : s_CommentsState.Files) {
        snap.AttachedPaths.push_back(file.AbsPath);
    }
    return snap;
}
