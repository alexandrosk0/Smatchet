#include "Sync/PendingActionQueueService.h"

#include "AttachmentCachePure.h"
#include "AttachmentStagingPure.h"
#include "BackendAuditTrail.h"
#include "Persistence/FieldEditAuditSource.h"
#include "CommentDraftKeys.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/TunableLimits.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "IOfflineQueueDeps.h"
#include "ISyncCache.h"
#include "Sync/QueuedRowDiscards.h"
#include "Sync/ReplayPassLaunch.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerIssueMutations.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "OfflineFirstPure.h"
#include "OfflineQueueReplayPolicy.h"
#include "PendingActionPolicyPure.h"
#include "ScopeExit.h"
#include "Sync/CacheRecreatingMessage.h"
#include "TrackerError.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <exception>
#include <functional>
#include <utility>

namespace {

using smatchet::ScopeExit;
using smatchet::sync::LaunchReplayPass;
namespace pendingaction = smatchet::pendingaction;

// The field-edit queue's cadence: the next pass 5 s after one that made progress (or had nothing
// left to try), 30 s after one where every attempt failed or that could not run at all.
constexpr std::chrono::seconds kReplayDelay{5};
constexpr std::chrono::seconds kReplayBackoff{30};

// How long another process's `sending` claim is honoured, from the timeouts in force.
struct ClaimLeases {
    std::int64_t ActionSec;
    std::int64_t AttachmentSec;
    std::int64_t For(const PendingActionRecord& row) const {
        return row.Kind == PendingActionKindWire(PendingActionKind::AttachmentAdd) ? AttachmentSec : ActionSec;
    }
};

ClaimLeases CurrentClaimLeases() {
    const auto trackerMs = static_cast<std::int64_t>(smatchet::limits::Get().TrackerOverallTimeoutMs);
    const auto uploadMs = static_cast<std::int64_t>(smatchet::limits::Get().AttachmentUploadTimeoutMs);
    return ClaimLeases{pendingaction::SendingClaimLeaseSec(trackerMs),
                       pendingaction::AttachmentClaimLeaseSec(uploadMs, trackerMs)};
}

// A row this pass may work on: this pane's, not parked for review, and not being sent right now by another process.
bool IsReplayable(const PendingActionRecord& row, const std::string& backendKey, std::int64_t nowSec,
                  const ClaimLeases& leases) {
    return row.BackendKey == backendKey && row.State != PendingActionState::kNeedsReview &&
           !pendingaction::IsForeignLiveClaim(row, nowSec, leases.For(row));
}

nlohmann::json AuditExtra(const PendingActionRecord& row) {
    return nlohmann::json{{"pending_action_id", row.Id}, {"kind", row.Kind}};
}

// True when the backend implements what this kind is sent through.
bool CanSend(PendingActionKind kind, const ITrackerCollaboration* collab, const ITrackerIssueMutations* mutations) {
    switch (kind) {
    case PendingActionKind::AttachmentAdd:
        return mutations != nullptr && mutations->SupportsAttachments();
    case PendingActionKind::WorklogAdd:
        return collab != nullptr && collab->SupportsWorklog();
    case PendingActionKind::WatchAdd:
        return collab != nullptr && collab->SupportsWatch();
    case PendingActionKind::CommentAdd:
        break;
    }
    return collab != nullptr;
}

// True when no later pass could send this row either: the client is there and implements no such action.
bool IsNeverSendable(PendingActionKind kind, const ITrackerCollaboration* collab,
                     const ITrackerIssueMutations* mutations) {
    const bool flagged = kind == PendingActionKind::WorklogAdd || kind == PendingActionKind::WatchAdd;
    return flagged && collab != nullptr && !CanSend(kind, collab, mutations);
}

const char* UnsupportedKindMessage(PendingActionKind kind) {
    switch (kind) {
    case PendingActionKind::AttachmentAdd:
        return "This tracker does not accept attachments from Smatchet.";
    case PendingActionKind::WorklogAdd:
        return "This tracker does not accept worklogs from Smatchet.";
    case PendingActionKind::WatchAdd:
        return "This tracker does not let Smatchet watch an issue.";
    case PendingActionKind::CommentAdd:
        break;
    }
    return "Tracker backend does not support collaboration features.";
}

TrackerError UnsupportedKindError(PendingActionKind kind) {
    TrackerError err = TrackerErrorInvalidRequest(UnsupportedKindMessage(kind));
    err.RequestNotSent = true;
    return err;
}

// True when a pass has something to do with the row: this backend can send it, or replay archives it (an unknown kind,
// or an action this tracker can never take).
bool BackendCanSettle(const PendingActionRecord& row, const ITrackerCollaboration* collab,
                      const ITrackerIssueMutations* mutations) {
    PendingActionKind kind;
    return !ParsePendingActionKind(row.Kind, kind) || CanSend(kind, collab, mutations) ||
           IsNeverSendable(kind, collab, mutations);
}

// After a switch to another Jira site, and before the pane has synced with it, a file waits for the site it was queued
// for. A Jira client keeps to the site it was built for (#2734); this also covers a switch to another account there.
// Checked when a row is picked up, after the tracker's attachment list is read, and right before the upload.
bool IsOffSiteUpload(PendingActionKind kind, const std::string& backendKey) {
    namespace keys = smatchet::cache_keys;
    return kind == PendingActionKind::AttachmentAdd &&
           keys::IsOffActiveJiraSite(backendKey, keys::ActiveJiraSiteCacheKey(ConfigManager::Load()));
}

// Why the row must wait for another site or account than `cfg` names; empty when it may be sent with `cfg`.
std::string HoldReason(const TrackerConfig& cfg, const PendingActionRecord& row) {
    // Only a Linear row stores a mark, so only its payload is parsed for one.
    const std::string mark = smatchet::cache_keys::CacheBackendKeyKind(row.BackendKey) == "Linear"
                                 ? pendingaction::QueuedAccountOf(row.PayloadJson)
                                 : std::string();
    return smatchet::cache_keys::QueuedWriteHoldReason(cfg, row.BackendKey, mark);
}

// The account a write belongs to: the one it was made with, else the one `cfg` names.
std::string AccountOf(const TrackerConfig& cfg, const PendingActionTarget& target) {
    return target.QueuedAccount.empty() ? smatchet::cache_keys::QueuedAccountMark(cfg, target.BackendKey)
                                        : target.QueuedAccount;
}

// Upload the staged copy a queued attachment names, after checking it is still the file that was queued. The
// check's handle stays open until the upload returns.
TrackerError UploadStaged(ITrackerIssueMutations& mutations, IOfflineQueueDeps& deps, const std::string& backendKey,
                          const std::string& issueKey, const std::string& payloadJson) {
    pendingaction::AttachmentActionPayload attachment;
    StagedUploadFile file;
    if (!pendingaction::ParseAttachmentActionPayload(payloadJson, attachment) ||
        !deps.OpenStagedAttachment(attachment.StagedId, attachment.SizeBytes, attachment.Sha256, file)) {
        TrackerError err = TrackerErrorInvalidRequest("The saved copy of the file is missing or was changed.");
        err.RequestNotSent = true;
        return err;
    }
    if (IsOffSiteUpload(PendingActionKind::AttachmentAdd, backendKey)) {
        TrackerError held = TrackerErrorTransport("The tracker site changed before this file was sent.");
        held.RequestNotSent = true;
        return held;
    }
    const Result<TrackerIssueAttachment, TrackerError> uploaded =
        mutations.UploadIssueAttachment(issueKey, file.AbsPath);
    return uploaded.has_value() ? TrackerError::Ok() : uploaded.error();
}

// The one place an action reaches the tracker, for both live sends and replay.
TrackerError Dispatch(ITrackerCollaboration* collab, ITrackerIssueMutations* mutations, IOfflineQueueDeps& deps,
                      const TrackerConfig& cfg, PendingActionKind kind, const std::string& backendKey,
                      const std::string& issueKey, const std::string& payloadJson) {
    if (!CanSend(kind, collab, mutations)) {
        return UnsupportedKindError(kind);
    }
    switch (kind) {
    case PendingActionKind::CommentAdd: {
        std::string body;
        std::int64_t queuedAt = 0;
        if (!pendingaction::ParseCommentActionPayload(payloadJson, body, queuedAt)) {
            return TrackerErrorInvalidRequest("The saved comment could not be read.");
        }
        return collab->AddIssueCommentPlain(cfg, issueKey, body);
    }
    case PendingActionKind::WorklogAdd: {
        pendingaction::WorklogActionPayload worklog;
        if (!pendingaction::ParseWorklogActionPayload(payloadJson, worklog)) {
            return TrackerErrorInvalidRequest("The saved worklog could not be read.");
        }
        return collab->AddWorklog(cfg, issueKey, worklog.TimeSpent, worklog.TimeRemaining, worklog.AdjustEstimate,
                                  worklog.Description, worklog.Started);
    }
    case PendingActionKind::WatchAdd:
        return collab->AddIssueWatcher(cfg, issueKey);
    case PendingActionKind::AttachmentAdd:
        return UploadStaged(*mutations, deps, backendKey, issueKey, payloadJson);
    }
    // Every kind returns above; this only satisfies compilers that cannot prove the switch exhaustive.
    return TrackerErrorInvalidRequest("Unknown action kind.");
}

void CollectFromAction(const PendingActionRecord& row, std::set<std::string>& out) {
    pendingaction::AttachmentActionPayload attachment;
    std::vector<std::string> awaited;
    if (pendingaction::ParseAttachmentActionPayload(row.PayloadJson, attachment)) {
        out.insert(attachment.StagedId);
    } else if (pendingaction::ParseCommentAwaitStaged(row.PayloadJson, awaited)) {
        out.insert(awaited.begin(), awaited.end());
    }
}

/// The files of a queued create, or of a comment draft, which is written the same way.
void CollectFromCreate(const std::string& payload, std::set<std::string>& out) {
    IssueDraft draft;
    std::string error;
    if (!IssueDraftHelpers::FromJson(payload, draft, error)) {
        return; // such a row is archived, never sent; the comments window shows no files for such a draft
    }
    for (const StagedAttachment& file : draft.StagedAttachments) {
        if (smatchet::staging::IsStagedId(file.StagedId)) {
            out.insert(file.StagedId);
        }
    }
}

} // namespace

namespace smatchet {
namespace sync {

bool CollectStagedReferences(ISyncCache& cache, std::set<std::string>& out) {
    // A row can move while this runs: archived (pending to failed), restored (failed to pending), or a create's file
    // given its own upload row before the create goes. Pending is read on both sides of failed, and creates before
    // actions, so a row is seen on one side of its move.
    const auto pendingCreates = [&]() {
        for (const PendingCreate& row : cache.LoadPendingCreates()) {
            CollectFromCreate(row.Payload, out);
        }
    };
    const auto pendingActions = [&]() {
        for (const PendingActionRecord& row : cache.LoadPendingActions()) {
            CollectFromAction(row, out);
        }
    };
    try {
        pendingCreates();
        for (const DeadPendingCreate& dead : cache.LoadDeadPendingCreates()) {
            CollectFromCreate(dead.Payload, out);
        }
        pendingCreates();
        pendingActions();
        for (const DeadPendingAction& dead : cache.LoadDeadPendingActions()) {
            CollectFromAction(dead.Row, out);
        }
        pendingActions();
        return true;
    } catch (const std::exception& ex) {
        LOG_ERROR("CollectStagedReferences: reading the queues failed: %s", ex.what());
        return false;
    }
}

bool CollectStagedReferencesInDrafts(std::set<std::string>& out) {
    std::vector<std::string> kept;
    if (!drafts::ListTexts(drafts::kCommentsAttachmentsSurface, kept)) {
        return false;
    }
    for (const std::string& files : kept) {
        CollectFromCreate(files, out);
    }
    return true;
}

void RemoveStagedCopiesNoLongerNamed(ISyncCache* cache, IOfflineQueueDeps& deps,
                                     const std::vector<std::string>& stagedIds) {
    if (stagedIds.empty()) {
        return;
    }
    const bool read = deps.StagedLeases().DeleteUnused(
        stagedIds,
        [cache](std::set<std::string>& named) { return cache != nullptr && CollectStagedReferences(*cache, named); },
        [&deps](const std::string& id) { deps.RemoveStagedAttachment(id); });
    if (!read) {
        LOG_WARN("RemoveStagedCopiesNoLongerNamed: the queues could not be read; %zu staged file(s) left to the sweep",
                 stagedIds.size());
    }
}

} // namespace sync
} // namespace smatchet

PendingActionQueueService::PendingActionQueueService(IOfflineQueueDeps& deps)
    : deps_(deps),
      snapshot_("PendingActionQueueService", deps, [&deps](ISyncCache& cache, PendingActionsSnapshot& next) {
          next.Pending = cache.LoadPendingActions();
          next.Dead = cache.LoadDeadPendingActions();
          if (const smatchet::sync::QueuedRowDiscards* const discards = deps.QueuedDiscards()) {
              discards->DropHeldRows(SyncQueue::Actions, next.Pending, next.Dead);
          }
      }) {}

std::shared_ptr<const PendingActionsSnapshot> PendingActionQueueService::Snapshot() const { return snapshot_.Get(); }

PendingActionQueueService::SubmitOutcome PendingActionQueueService::SubmitOrQueue(PendingActionKind kind,
                                                                                  const PendingActionTarget& target,
                                                                                  const std::string& issueKey,
                                                                                  const std::string& payloadJson) {
    SubmitOutcome out;
    if (issueKey.empty() || payloadJson.empty()) {
        out.Error = "Nothing to send (the action is incomplete).";
        return out;
    }
    const TrackerConfig cfg = ConfigManager::Load();
    const smatchet::offline::WriteRoute route =
        smatchet::offline::RouteWrite(target.Connectivity, /*queueSupported=*/true, cfg.ReadOnlyMode);
    if (route == smatchet::offline::WriteRoute::Reject) {
        out.Error = "Read-only mode is enabled in Preferences.";
        return out;
    }
    // Checked before queueing too: replay needs the same interface, so a row queued for a backend without it
    // would wait forever. `target.Backend` keeps the interface alive for the whole call.
    ITrackerCollaboration* const collab = target.Backend ? target.Backend->Collaboration() : nullptr;
    ITrackerIssueMutations* const mutations = target.Backend ? target.Backend->Mutations() : nullptr;
    if (!CanSend(kind, collab, mutations)) {
        out.Error = UnsupportedKindError(kind).Detail;
        return out;
    }
    const std::string account = AccountOf(cfg, target);
    // Another account can have an issue with the same key: the row waits until the first one is back.
    const bool otherAccount = smatchet::cache_keys::HoldsLiveWrite(cfg, target.BackendKey, account);
    // The GitHub client reads its site when it sends, and that one can have an issue with the same key too. Plane's and
    // Linear's refuse another site themselves, but only after the attempt.
    const bool otherSite = !smatchet::cache_keys::QueuedSiteHoldReason(cfg, target.BackendKey).empty();
    if (route == smatchet::offline::WriteRoute::QueueImmediately || otherAccount || otherSite ||
        IsOffSiteUpload(kind, target.BackendKey)) {
        out = Enqueue(account, kind, target.BackendKey, issueKey, payloadJson, PendingActionState::kPending);
        out.HeldForAccount = otherAccount && out.K == SubmitOutcome::Kind::Queued;
        out.HeldForSite = otherSite && out.K == SubmitOutcome::Kind::Queued;
        return out;
    }
    const TrackerError err = Dispatch(collab, mutations, deps_, cfg, kind, target.BackendKey, issueKey, payloadJson);
    if (err.IsOk()) {
        RemoveUploadedCopy(kind, payloadJson);
        out.K = SubmitOutcome::Kind::Sent;
        deps_.NoteTrackerAnswered(target.BackendKey);
        return out;
    }
    // The tracker is reachable and the user can act on `WaitsForSetup` now; only a replayed action waits for it.
    const char* state = err.WaitsForSetup ? "" : pendingaction::StateAfterFailedSend(kind, err);
    if (state[0] == '\0') {
        LOG_WARN("PendingActionQueueService: %s on %s rejected: %s", PendingActionKindWire(kind), issueKey.c_str(),
                 err.Detail.c_str());
        out.Error = err.Detail.empty() ? std::string("The tracker rejected the action.") : err.Detail;
        return out;
    }
    out = Enqueue(account, kind, target.BackendKey, issueKey, payloadJson, state);
    out.QueuedAfterNetworkFailure = out.K == SubmitOutcome::Kind::Queued;
    // A worklog that may have landed is never resent blind (replay moves it to needs_review), so the caller
    // must not promise it will be logged.
    out.NeedsReview = out.K == SubmitOutcome::Kind::Queued && kind == PendingActionKind::WorklogAdd &&
                      std::string(state) == PendingActionState::kAmbiguous;
    if (out.K == SubmitOutcome::Kind::Failed) {
        out.Error = err.Detail + " " + out.Error;
    }
    return out;
}

PendingActionQueueService::SubmitOutcome
PendingActionQueueService::Enqueue(const std::string& account, PendingActionKind kind, const std::string& backendKey,
                                   const std::string& issueKey, const std::string& payloadJson, const char* state) {
    SubmitOutcome out;
    if (backendKey.empty()) {
        // Replay only sends rows of the pane's own backend namespace; a row without one would never be sent.
        out.Error = "No tracker backend is set up, so this could not be saved offline.";
        return out;
    }
    // Before the cache is latched: the old file is still there for the first moments of a recreate and a row queued
    // into it would be wiped with it.
    const smatchet::persistence::CacheEnqueueBlock block = deps_.EnqueueBlock();
    if (block != smatchet::persistence::CacheEnqueueBlock::None) {
        out.Error = smatchet::sync::CacheEnqueueBlockedMessage(block);
        LOG_WARN("PendingActionQueueService: enqueue on %s refused: the local cache cannot take a write (block=%d).",
                 issueKey.c_str(), static_cast<int>(block));
        return out;
    }
    // Latched once: the UI thread may swap the cache (StartRecreateLocalCacheDatabase) mid-enqueue.
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        const smatchet::persistence::CacheEnqueueBlock late = deps_.EnqueueBlock();
        out.Error = late != smatchet::persistence::CacheEnqueueBlock::None
                        ? smatchet::sync::CacheEnqueueBlockedMessage(late)
                        : "The local cache is unavailable, so this could not be saved offline.";
        return out;
    }
    const char* wire = PendingActionKindWire(kind);
    try {
        out.QueueId = cache->EnqueuePendingAction(backendKey, wire, issueKey,
                                                  pendingaction::WithQueuedAccount(payloadJson, account), state);
        out.K = SubmitOutcome::Kind::Queued;
    } catch (const std::exception& ex) {
        out.Error = "Saving it to the offline queue failed (local database error).";
        LOG_ERROR("PendingActionQueueService: enqueue %s on %s failed: %s", wire, issueKey.c_str(), ex.what());
        BackendAuditTrail::AppendResult("offline_queue_action", FieldEditAuditSource::Current(), issueKey,
                                        BackendAuditTrail::MakeOperationId("offline-action-queue"), false, ex.what(),
                                        nlohmann::json{{"kind", wire}});
        return out;
    }
    LOG_INFO("PendingActionQueueService: queued %s id=%lld issue=%s state=%s", wire,
             static_cast<long long>(out.QueueId), issueKey.c_str(), state);
    BackendAuditTrail::AppendResult(
        "offline_queue_action", FieldEditAuditSource::Current(), issueKey, std::to_string(out.QueueId), true,
        std::string(), nlohmann::json{{"pending_action_id", out.QueueId}, {"kind", wire}, {"state", state}});
    PublishSnapshot(*cache);
    return out;
}

PendingActionQueueService::SubmitOutcome PendingActionQueueService::SubmitOrQueueCommentWithAttachments(
    const PendingActionTarget& target, const std::string& issueKey, const std::string& body,
    const std::vector<PendingAttachmentRef>& files, std::vector<AttachmentSubmitOutcome>* outPerFile) {
    SubmitOutcome out;
    std::vector<AttachmentSubmitOutcome> perFile(files.size());
    for (std::size_t i = 0; i < files.size(); ++i) {
        perFile[i].StagedId = files[i].StagedId;
    }
    const ScopeExit publish([&]() {
        if (outPerFile != nullptr) {
            *outPerFile = perFile;
        }
    });
    // Checked before any file goes out, so a comment that can never be sent does not leave its files behind.
    if (body.empty() || issueKey.empty()) {
        out.Error = "Nothing to send (the action is incomplete).";
        return out;
    }
    if (!target.Backend || target.Backend->Collaboration() == nullptr) {
        out.Error = UnsupportedKindError(PendingActionKind::CommentAdd).Detail;
        return out;
    }
    const std::int64_t nowSec = static_cast<std::int64_t>(std::time(nullptr));
    std::vector<std::string> awaited;
    bool networkFailure = false;
    bool heldForAccount = false;
    bool heldForSite = false;
    PendingActionTarget fileTarget = target;
    const std::string account = AccountOf(ConfigManager::Load(), target); // read before the uploads
    for (std::size_t i = 0; i < files.size(); ++i) {
        pendingaction::AttachmentActionPayload attachment;
        attachment.StagedId = files[i].StagedId;
        attachment.FileName = files[i].FileName;
        attachment.SizeBytes = files[i].SizeBytes;
        attachment.Sha256 = files[i].Sha256;
        attachment.CreatedAtSec = nowSec;
        const SubmitOutcome sent = SubmitOrQueue(PendingActionKind::AttachmentAdd, fileTarget, issueKey,
                                                 pendingaction::BuildAttachmentActionPayload(attachment));
        perFile[i].K = sent.K;
        perFile[i].Error = sent.Error;
        if (sent.K == SubmitOutcome::Kind::Failed) {
            out.Error = files[i].FileName + ": " + sent.Error;
            return out;
        }
        if (sent.K == SubmitOutcome::Kind::Queued) {
            awaited.push_back(files[i].StagedId);
            heldForAccount = heldForAccount || sent.HeldForAccount;
            heldForSite = heldForSite || sent.HeldForSite;
            if (sent.QueuedAfterNetworkFailure) {
                networkFailure = true;
                fileTarget.Connectivity = TrackerConnectivityState::TransportDown; // no timeout per remaining file
            }
        }
    }
    const std::string payload = pendingaction::BuildCommentActionPayload(body, nowSec, awaited);
    if (awaited.empty()) {
        return SubmitOrQueue(PendingActionKind::CommentAdd, target, issueKey, payload);
    }
    out = Enqueue(account, PendingActionKind::CommentAdd, target.BackendKey, issueKey, payload,
                  PendingActionState::kPending);
    out.QueuedAfterNetworkFailure = networkFailure && out.K == SubmitOutcome::Kind::Queued;
    out.HeldForAccount = heldForAccount && out.K == SubmitOutcome::Kind::Queued;
    out.HeldForSite = heldForSite && out.K == SubmitOutcome::Kind::Queued;
    return out;
}

CreateLeftoverOutcome PendingActionQueueService::QueueCreateLeftovers(const std::string& backendKey,
                                                                      const std::string& issueKey,
                                                                      const IssueCreateResult& result) {
    CreateLeftoverOutcome outcome;
    const std::string account = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), backendKey);
    for (std::size_t i = 0; i < result.AttachmentLeftovers.size(); ++i) {
        const AttachmentUploadLeftover& leftover = result.AttachmentLeftovers[i];
        StagedAttachment file = leftover.Attachment;
        const auto lose = [&](const std::string& why) {
            outcome.Lost.push_back(smatchet::attachments::SanitizeFileName(file.FileName));
            LOG_WARN("PendingActionQueueService: an attachment of %s could not be kept for a retry: %s",
                     issueKey.c_str(), why.c_str());
        };
        std::string error;
        if (file.StagedId.empty() && !deps_.StageAttachmentFromPath(file, error)) {
            lose(error);
            continue;
        }
        pendingaction::AttachmentActionPayload attachment;
        attachment.StagedId = file.StagedId;
        attachment.FileName = file.FileName;
        attachment.SizeBytes = file.SizeBytes;
        attachment.Sha256 = file.Sha256;
        // The start of the upload, not now: the check for a file that landed looks from this time on.
        attachment.CreatedAtSec =
            leftover.StartedAtSec > 0 ? leftover.StartedAtSec : static_cast<std::int64_t>(std::time(nullptr));
        const std::string payload = pendingaction::BuildAttachmentActionPayload(attachment);
        pendingaction::AttachmentActionPayload readBack;
        if (!pendingaction::ParseAttachmentActionPayload(payload, readBack)) {
            lose("its saved record is incomplete"); // replay, the wait rule and the sweep could not read the row
            continue;
        }
        const char* state = pendingaction::StateAfterFailedSend(PendingActionKind::AttachmentAdd, leftover.Error);
        const bool rejected = state[0] == '\0';
        // A rejected file is parked until it is archived below, so no replay pass sends it.
        const SubmitOutcome queued = Enqueue(account, PendingActionKind::AttachmentAdd, backendKey, issueKey, payload,
                                             rejected ? PendingActionState::kNeedsReview : state);
        if (queued.K != SubmitOutcome::Kind::Queued) {
            LOG_WARN("PendingActionQueueService: the row for an attachment of %s could not be stored: %s",
                     issueKey.c_str(), queued.Error.c_str());
            outcome.Unsaved.push_back(i);
            continue;
        }
        if (!rejected) {
            ++outcome.Queued;
            continue;
        }
        ++(ArchiveRejectedUpload(queued.QueueId, leftover.Error) ? outcome.Rejected : outcome.NeedsReview);
    }
    return outcome;
}

bool PendingActionQueueService::ArchiveRejectedUpload(std::int64_t id, const TrackerError& refusal) {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return false; // the row stays in `needs_review`, where the user can act on it
    }
    bool archived = false;
    try {
        // The archived state is where a restore resumes: send it, or check the tracker first when it may have landed.
        cache->UpdatePendingAction(
            id, refusal.ProvablyNotApplied() ? PendingActionState::kPending : PendingActionState::kAmbiguous, 0,
            refusal.Detail);
        cache->ArchivePendingAction(id, "upload_rejected", refusal.Detail);
        archived = true;
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: archiving rejected attachment id=%lld failed: %s",
                  static_cast<long long>(id), ex.what());
    }
    PublishSnapshot(*cache);
    return archived;
}

void PendingActionQueueService::Tick() {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return;
    }
    if (!snapshot_.Loaded()) {
        LoadSnapshotAsync();
        if (!snapshot_.Loaded()) {
            return;
        }
    }
    // Pillar 2: decide from the in-memory snapshot — no worker, no SQLite, while nothing is queued.
    const std::shared_ptr<const PendingActionsSnapshot> snap = Snapshot();
    if (snap->Pending.empty()) {
        return;
    }
    for (const LatchedReplayBackend& target : deps_.LatchReplayTargets()) {
        StartReplayPass(cache, *snap, target);
    }
}

void PendingActionQueueService::StartReplayPass(const std::shared_ptr<ISyncCache>& cache,
                                                const PendingActionsSnapshot& snap,
                                                const LatchedReplayBackend& latched) {
    // Rows are picked by this key and sent through this client, both from one latch, so of the same site (#2871).
    const std::string& backendKey = latched.CacheKey;
    const std::int64_t nowSec = static_cast<std::int64_t>(std::time(nullptr));
    const ClaimLeases leases = CurrentClaimLeases();
    const std::shared_ptr<ITrackerCollaboration>& collab = latched.Collaboration;
    const std::shared_ptr<ITrackerIssueMutations>& mutations = latched.Mutations;
    if (!collab && !mutations) {
        return;
    }
    if (std::none_of(snap.Pending.begin(), snap.Pending.end(), [&](const PendingActionRecord& row) {
            return IsReplayable(row, backendKey, nowSec, leases) &&
                   BackendCanSettle(row, collab.get(), mutations.get());
        })) {
        return;
    }
    const smatchet::sync::ReplayGate gate = deps_.AskReplayGate(backendKey);
    if (gate == smatchet::sync::ReplayGate::Wait) {
        return;
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.ReadOnlyMode || smatchet::cache_keys::WaitsForWithheldToken(cfg, backendKey)) {
        return;
    }
    const std::shared_ptr<smatchet::sync::ReplaySchedule::Pass> pass =
        schedule_->TryBegin(backendKey, ConfigManager::ChangeCount());
    if (!pass) {
        return;
    }
    try {
        LaunchReplayPass(deps_, [this, pass, gate, cache, latched]() {
            ScopeExit endPass([pass]() { pass->End(); }); // on every exit, a throw included
            if (gate == smatchet::sync::ReplayGate::CheckFirst && !deps_.CheckTargetAnswers(latched)) {
                pass->NextIn(std::chrono::seconds(0)); // the gate says when to ask again
                return;
            }
            SendInterfaces send;
            send.Collab = latched.Collaboration.get();
            send.Mutations = latched.Mutations.get();
            pass->NextIn(RunReplayPass(*cache, send, latched.CacheKey));
        });
    } catch (const std::exception& ex) {
        LOG_WARN("PendingActionQueueService: could not start a replay pass: %s", ex.what());
    }
}

void PendingActionQueueService::LoadSnapshotAsync() {
    // A failed first load is retried after the backoff.
    snapshot_.RequestAsync(/*force=*/false, kReplayBackoff);
}

void PendingActionQueueService::RequestSnapshotRefresh() { snapshot_.Invalidate(); }

void PendingActionQueueService::PushReplayTimersForward(const std::string& key,
                                                        std::chrono::steady_clock::time_point pushTo) {
    schedule_->PushForward(key, pushTo);
}

void PendingActionQueueService::RestartReplayTimersNow(std::chrono::steady_clock::time_point now) {
    schedule_->RestartAll(now);
}

std::chrono::seconds PendingActionQueueService::RunReplayPass(ISyncCache& cache, const SendInterfaces& send,
                                                              const std::string& backendKey) {
    std::vector<PendingActionRecord> rows;
    try {
        rows = cache.LoadPendingActions();
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: loading the queue for replay failed: %s", ex.what());
        return kReplayBackoff;
    }
    ReplayTally tally;
    const std::int64_t nowSec = static_cast<std::int64_t>(std::time(nullptr));
    const ClaimLeases leases = CurrentClaimLeases();
    LOG_TRACE("cache.queue: action replay pass: %zu row(s) loaded, key='%s', lease=%lld s (upload %lld s)", rows.size(),
              backendKey.c_str(), static_cast<long long>(leases.ActionSec),
              static_cast<long long>(leases.AttachmentSec));
    for (const PendingActionRecord& row : rows) {
        if (deps_.IsShuttingDown()) {
            break; // the rest goes after the next start
        }
        if (!IsReplayable(row, backendKey, nowSec, leases) ||
            !smatchet::sync::IsStillQueued(cache, deps_.QueuedDiscards(), SyncQueue::Actions, row.Id)) {
            continue;
        }
        LOG_TRACE("cache.queue: action replay id=%lld kind=%s issue=%s state=%s attempts=%d",
                  static_cast<long long>(row.Id), row.Kind.c_str(), row.IssueKey.c_str(), row.State.c_str(),
                  row.Attempts);
        if (WaitsForAttachments(cache, row)) {
            LOG_TRACE("cache.queue: comment id=%lld waits for its attachments", static_cast<long long>(row.Id));
            continue;
        }
        ReplayOne(cache, send, row, tally);
        if (tally.TransportDown) {
            deps_.RequestConnectivityProbe(backendKey);
            break; // the tracker is unreachable: leave the rest untouched instead of spending their attempts
        }
    }
    PublishSnapshot(cache);
    if (tally.Successes > 0) {
        deps_.NoteTrackerAnswered(backendKey);
    }
    if (tally.Successes > 0 || tally.Failures > 0) {
        LOG_INFO("PendingActionQueueService: replay finished successes=%d failures=%d", tally.Successes,
                 tally.Failures);
    }
    return (tally.Failures > 0 || tally.OffSite) && tally.Successes == 0 ? kReplayBackoff : kReplayDelay;
}

void PendingActionQueueService::ReplayOne(ISyncCache& cache, const SendInterfaces& send, const PendingActionRecord& row,
                                          ReplayTally& tally) {
    PendingActionKind kind;
    if (!ParsePendingActionKind(row.Kind, kind)) {
        Archive(cache, row, "unknown_kind", "Unknown action kind '" + row.Kind + "'.");
        ++tally.Failures;
        return;
    }
    if (IsNeverSendable(kind, send.Collab, send.Mutations)) {
        Archive(cache, row, "unsupported_action", UnsupportedKindMessage(kind)); // queued by an older version
        ++tally.Failures;
        return;
    }
    if (!CanSend(kind, send.Collab, send.Mutations)) {
        return; // this backend cannot send it now; the row stays, no attempt spent
    }
    // Read once for this row: the account that is checked is the one the send uses. Never per pass, because the
    // settings can change while earlier rows are sent.
    const TrackerConfig cfg = ConfigManager::Load();
    if (HoldForOtherAccount(cache, cfg, row)) {
        tally.OffSite = true;
        return;
    }
    if (IsOffSiteUpload(kind, row.BackendKey)) {
        LOG_TRACE("cache.queue: attachment id=%lld belongs to another Jira site; left queued",
                  static_cast<long long>(row.Id));
        tally.OffSite = true;
        return;
    }
    if (OfflineQueueReplayPolicy::ShouldArchive(row.Attempts)) {
        Archive(cache, row, "max_attempts", row.LastError);
        ++tally.Failures;
        return;
    }
    // The row is claimed before anything else touches it, the tracker check of a possibly sent row included: every
    // write below matches on the row id only, so a pass that does not hold the claim could undo another's live one.
    // The persisted `sending` also marks the row if the process dies here: the next pass checks the tracker first.
    if (!ClaimRow(cache, row, tally)) {
        return;
    }
    // `sending` at the start of a pass means an earlier pass sent it but could not record the outcome.
    const bool maybeSent = row.State == PendingActionState::kAmbiguous || row.State == PendingActionState::kSending;
    if (maybeSent && kind == PendingActionKind::WorklogAdd) {
        // A worklog cannot be matched reliably on the tracker, so it is never resent blind.
        LOG_TRACE("cache.queue: action id=%lld is ambiguous (%s): a worklog goes to review",
                  static_cast<long long>(row.Id), row.State.c_str());
        MoveToReview(cache, row, "Sent, but the response was lost. Check the issue before sending it again.", tally);
        return;
    }
    if (maybeSent && kind == PendingActionKind::CommentAdd &&
        ResolveAmbiguousComment(cache, *send.Collab, row, tally)) {
        return;
    }
    if (maybeSent && kind == PendingActionKind::AttachmentAdd &&
        ResolveAmbiguousAttachment(cache, *send.Mutations, row, tally)) {
        return;
    }
    LOG_TRACE("cache.queue: action id=%lld claimed; sending", static_cast<long long>(row.Id));
    const TrackerError err =
        Dispatch(send.Collab, send.Mutations, deps_, cfg, kind, row.BackendKey, row.IssueKey, row.PayloadJson);
    LOG_TRACE("cache.queue: action id=%lld send %s", static_cast<long long>(row.Id), err.IsOk() ? "ok" : "failed");
    if (!err.WaitsForSetup) { // nothing was sent, and a waiting row would add a line on every pass
        BackendAuditTrail::AppendResult("offline_replay_action", "offline_action_replay", row.IssueKey,
                                        std::to_string(row.Id), err.IsOk(), err.Detail, AuditExtra(row));
    }
    if (!err.IsOk()) {
        RecordFailure(cache, row, err, pendingaction::StateAfterFailedSend(kind, err), tally);
        return;
    }
    ++tally.Successes;
    try {
        cache.DeletePendingAction(row.Id);
    } catch (const std::exception& ex) {
        // The row stays `sending`, so the next pass checks the tracker rather than sending again.
        LOG_ERROR("PendingActionQueueService: removing sent id=%lld failed: %s", static_cast<long long>(row.Id),
                  ex.what());
        return;
    }
    RemoveUploadedCopy(kind, row.PayloadJson); // only now: a row that is still stored may need the file again
}

bool PendingActionQueueService::HoldForOtherAccount(ISyncCache& cache, const TrackerConfig& cfg,
                                                    const PendingActionRecord& row) {
    const std::string hold = HoldReason(cfg, row);
    if (hold.empty()) {
        return false;
    }
    LOG_INFO("PendingActionQueueService: id=%lld left queued: %s", static_cast<long long>(row.Id), hold.c_str());
    // A `sending` row may be another process's live claim, so it is not written.
    if (row.LastError != hold && row.State != PendingActionState::kSending) {
        try {
            (void)cache.TransitionPendingAction(row.Id, row.State, row.State, row.Attempts, hold);
        } catch (const std::exception& ex) {
            LOG_ERROR("PendingActionQueueService: noting why id=%lld waits failed: %s", static_cast<long long>(row.Id),
                      ex.what());
        }
    }
    return true;
}

bool PendingActionQueueService::ClaimRow(ISyncCache& cache, const PendingActionRecord& row, ReplayTally& tally) {
    bool claimed = false;
    try {
        // A state check alone cannot take over an expired `sending` claim (`sending` to `sending` always matches), so
        // the take-over compares the claim this pass read: of two processes that read the same one exactly one wins.
        claimed = row.State == PendingActionState::kSending
                      ? cache.TakeOverPendingActionClaim(row.Id, row.ClaimedAtEpochSec, row.Attempts, row.LastError)
                      : cache.TransitionPendingAction(row.Id, row.State, PendingActionState::kSending, row.Attempts,
                                                      row.LastError);
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: claiming id=%lld failed: %s", static_cast<long long>(row.Id), ex.what());
        ++tally.Failures;
        return false;
    }
    if (!claimed) {
        LOG_INFO("PendingActionQueueService: id=%lld was claimed, discarded or changed during the pass; left alone",
                 static_cast<long long>(row.Id));
    }
    return claimed;
}

bool PendingActionQueueService::RenewClaim(ISyncCache& cache, const PendingActionRecord& row, ReplayTally& tally) {
    try {
        for (const PendingActionRecord& stored : cache.LoadPendingActions()) {
            if (stored.Id == row.Id) {
                // The compare on the claim just read makes the renewal lose to a take-over in between.
                if (stored.State == PendingActionState::kSending && stored.ClaimIsOwn &&
                    cache.TakeOverPendingActionClaim(row.Id, stored.ClaimedAtEpochSec, row.Attempts, row.LastError)) {
                    return true;
                }
                break;
            }
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: renewing the claim on id=%lld failed: %s", static_cast<long long>(row.Id),
                  ex.what());
        ++tally.Failures;
        return false;
    }
    LOG_INFO("PendingActionQueueService: id=%lld was discarded or taken over during its tracker check; left alone",
             static_cast<long long>(row.Id));
    return false;
}

bool PendingActionQueueService::ReleaseUnresolved(ISyncCache& cache, const PendingActionRecord& row) {
    try {
        cache.UpdatePendingAction(row.Id, PendingActionState::kAmbiguous, row.Attempts, row.LastError);
        return true;
    } catch (const std::exception& ex) {
        // The row stays `sending`, which the next pass also checks before any resend.
        LOG_ERROR("PendingActionQueueService: releasing the claim on id=%lld failed: %s",
                  static_cast<long long>(row.Id), ex.what());
        return false;
    }
}

void PendingActionQueueService::NoteIfUnreachable(const TrackerError& error, ReplayTally& tally) {
    // A cancel means the app is closing: like a lost connection, it ends the pass.
    if (error.IsTransport() || error.Kind == TrackerErrorKind::Cancelled) {
        tally.TransportDown = true;
    }
}

void PendingActionQueueService::MoveToReview(ISyncCache& cache, const PendingActionRecord& row, const std::string& why,
                                             ReplayTally& tally) {
    try {
        cache.UpdatePendingAction(row.Id, PendingActionState::kNeedsReview, row.Attempts, why);
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: marking id=%lld for review failed: %s", static_cast<long long>(row.Id),
                  ex.what());
        ++tally.Failures;
    }
}

void PendingActionQueueService::RemoveUploadedCopy(PendingActionKind kind, const std::string& payloadJson) {
    // A comment that waited on files names their copies until it is sent, so the copies an upload left behind go
    // with the comment's row.
    pendingaction::AttachmentActionPayload attachment;
    std::vector<std::string> ids;
    if (kind == PendingActionKind::AttachmentAdd &&
        pendingaction::ParseAttachmentActionPayload(payloadJson, attachment)) {
        ids.push_back(attachment.StagedId);
    } else if (kind == PendingActionKind::CommentAdd) {
        pendingaction::ParseCommentAwaitStaged(payloadJson, ids);
    }
    if (!ids.empty()) {
        const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
        smatchet::sync::RemoveStagedCopiesNoLongerNamed(cache.get(), deps_, ids);
    }
}

bool PendingActionQueueService::WaitsForAttachments(ISyncCache& cache, const PendingActionRecord& row) {
    std::vector<std::string> awaited;
    if (row.Kind != PendingActionKindWire(PendingActionKind::CommentAdd) ||
        !pendingaction::ParseCommentAwaitStaged(row.PayloadJson, awaited) || awaited.empty()) {
        return false;
    }
    try {
        // Read again, not the list the pass started with: an earlier row of this pass may have been the file.
        std::vector<PendingActionRecord> uploads = cache.LoadPendingActions();
        if (const smatchet::sync::QueuedRowDiscards* const discards = deps_.QueuedDiscards()) {
            // A discarded file whose Undo is still on offer may come back, and the comment must not go out without it.
            for (const DeadPendingAction& dead : cache.LoadDeadPendingActions()) {
                if (dead.TerminalReason == kDiscardedByUserReason &&
                    discards->IsHeld(SyncQueue::Actions, dead.Row.Id)) {
                    uploads.push_back(dead.Row);
                }
            }
            // And once more: an Undo between the two reads puts a file back that neither of them saw.
            const std::vector<PendingActionRecord> again = cache.LoadPendingActions();
            uploads.insert(uploads.end(), again.begin(), again.end());
        }
        return pendingaction::CommentWaitsForAttachments(awaited, uploads, row.BackendKey);
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: checking the attachments of id=%lld failed: %s",
                  static_cast<long long>(row.Id), ex.what());
        return true;
    }
}

bool PendingActionQueueService::ResolveAmbiguousComment(ISyncCache& cache, ITrackerCollaboration& collab,
                                                        const PendingActionRecord& row, ReplayTally& tally) {
    std::string body;
    std::int64_t queuedAt = 0;
    if (!pendingaction::ParseCommentActionPayload(row.PayloadJson, body, queuedAt)) {
        return false; // the send path archives an unreadable payload
    }
    Result<std::vector<TrackerIssueComment>, TrackerError> fetched = collab.FetchIssueComments(row.IssueKey);
    if (!fetched.has_value()) {
        NoteIfUnreachable(fetched.error(), tally); // ends the pass even when the row is no longer this pass's
    }
    if (!RenewClaim(cache, row, tally)) {
        return true; // no longer this pass's row: nothing below may write or send it
    }
    if (!HoldReason(ConfigManager::Load(), row).empty()) {
        // The settings changed during the check, so the list may be another account's and proves nothing.
        (void)ReleaseUnresolved(cache, row);
        tally.OffSite = true;
        return true;
    }
    if (!fetched.has_value()) {
        // Unknown whether it landed, so it is not resent now. A failed check is not the tracker rejecting
        // the comment, so it stays ambiguous unless the check proves it can never be resolved.
        const TrackerError& err = fetched.error();
        LOG_TRACE("cache.queue: ambiguous comment id=%lld: the tracker check failed; left for a later pass",
                  static_cast<long long>(row.Id));
        RecordFailure(cache, row, err, pendingaction::StateAfterFailedDedupeCheck(err), tally);
        return true;
    }
    const bool alreadyPosted = pendingaction::CommentAlreadyPosted(fetched.value(), body, queuedAt);
    LOG_TRACE("cache.queue: ambiguous comment id=%lld on %s: %s among %zu tracker comment(s)",
              static_cast<long long>(row.Id), row.IssueKey.c_str(), alreadyPosted ? "found" : "not found",
              fetched.value().size());
    if (!alreadyPosted) {
        return false;
    }
    if (RetireAlreadyApplied(cache, row, tally)) {
        RemoveUploadedCopy(PendingActionKind::CommentAdd, row.PayloadJson); // the files it waited on
    }
    return true;
}

bool PendingActionQueueService::ResolveAmbiguousAttachment(ISyncCache& cache, ITrackerIssueMutations& mutations,
                                                           const PendingActionRecord& row, ReplayTally& tally) {
    pendingaction::AttachmentActionPayload attachment;
    if (!pendingaction::ParseAttachmentActionPayload(row.PayloadJson, attachment)) {
        return false; // the send path archives an unreadable payload
    }
    if (attachment.CreatedAtSec <= 0) {
        // With no start time any older file of that name and size would count as this one.
        MoveToReview(cache, row, "Sent, but the response was lost. Check the issue before sending it again.", tally);
        return true;
    }
    const Result<std::vector<TrackerIssueAttachment>, TrackerError> listed =
        mutations.ListIssueAttachments(row.IssueKey);
    if (!listed.has_value()) {
        NoteIfUnreachable(listed.error(), tally); // ends the pass even when the row is no longer this pass's
    }
    if (!RenewClaim(cache, row, tally)) {
        return true; // no longer this pass's row: nothing below may write or send it
    }
    if (IsOffSiteUpload(PendingActionKind::AttachmentAdd, row.BackendKey)) {
        // The list may be the other site's, so it proves nothing. The row waits for a later pass.
        (void)ReleaseUnresolved(cache, row);
        tally.OffSite = true;
        return true;
    }
    if (!listed.has_value()) {
        const TrackerError& err = listed.error();
        if (err.Kind == TrackerErrorKind::InvalidRequest) {
            // The tracker cannot answer the question, so nothing ever proves a resend safe.
            MoveToReview(cache, row, "Sent, but the response was lost. Check the issue before sending it again.",
                         tally);
        } else {
            RecordFailure(cache, row, err, pendingaction::StateAfterFailedDedupeCheck(err), tally);
        }
        return true;
    }
    const bool landed = pendingaction::AttachmentAlreadyUploaded(listed.value(), attachment);
    LOG_TRACE("cache.queue: ambiguous attachment id=%lld on %s: %s among %zu tracker attachment(s)",
              static_cast<long long>(row.Id), row.IssueKey.c_str(), landed ? "found" : "not found",
              listed.value().size());
    if (!landed) {
        return false;
    }
    if (RetireAlreadyApplied(cache, row, tally)) {
        smatchet::sync::RemoveStagedCopiesNoLongerNamed(&cache, deps_, {attachment.StagedId});
    }
    return true;
}

bool PendingActionQueueService::RetireAlreadyApplied(ISyncCache& cache, const PendingActionRecord& row,
                                                     ReplayTally& tally) {
    try {
        cache.DeletePendingAction(row.Id);
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: removing already-sent id=%lld failed: %s", static_cast<long long>(row.Id),
                  ex.what());
        ++tally.Failures;
        return false;
    }
    ++tally.Successes;
    nlohmann::json extra = AuditExtra(row);
    extra["dedup"] = true;
    BackendAuditTrail::AppendResult("offline_replay_action", "offline_action_replay", row.IssueKey,
                                    std::to_string(row.Id), true, std::string(), extra);
    LOG_INFO("PendingActionQueueService: %s id=%lld on %s had already reached the tracker; not sending it again",
             row.Kind.c_str(), static_cast<long long>(row.Id), row.IssueKey.c_str());
    return true;
}

void PendingActionQueueService::RecordFailure(ISyncCache& cache, const PendingActionRecord& row,
                                              const TrackerError& error, const char* retryState, ReplayTally& tally) {
    ++tally.Failures;
    NoteIfUnreachable(error, tally);
    const bool cancelled = error.Kind == TrackerErrorKind::Cancelled;
    if (retryState[0] == '\0') {
        if (error.ProvablyNotApplied()) {
            // The tracker refused this send, so the `sending` claim must not reach the archive: a restore
            // resumes from the stored state and would treat the row as possibly sent.
            try {
                const bool interrupted = row.State == PendingActionState::kSending;
                cache.UpdatePendingAction(row.Id, interrupted ? PendingActionState::kAmbiguous : row.State.c_str(),
                                          row.Attempts, row.LastError);
            } catch (const std::exception& ex) {
                // Archiving now would keep `sending`, which is exactly what this release prevents. Leave
                // the row live: the next pass treats a `sending` row as ambiguous and handles it safely.
                LOG_ERROR("PendingActionQueueService: releasing the claim on rejected id=%lld failed: %s; "
                          "leaving it in the queue",
                          static_cast<long long>(row.Id), ex.what());
                return;
            }
        }
        Archive(cache, row, "replay_rejected", error.Detail);
        return;
    }
    const int attempts = cancelled || error.WaitsForSetup ? row.Attempts : row.Attempts + 1;
    try {
        cache.UpdatePendingAction(row.Id, retryState, attempts, error.Detail);
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: recording the failure of id=%lld failed: %s",
                  static_cast<long long>(row.Id), ex.what());
        return;
    }
    if (OfflineQueueReplayPolicy::ShouldArchive(attempts)) {
        Archive(cache, row, "max_attempts", error.Detail);
    }
}

void PendingActionQueueService::Archive(ISyncCache& cache, const PendingActionRecord& row, const char* reason,
                                        const std::string& detail) {
    try {
        cache.ArchivePendingAction(row.Id, reason, detail);
        LOG_WARN("PendingActionQueueService: %s id=%lld on %s moved to failed actions (%s): %s", row.Kind.c_str(),
                 static_cast<long long>(row.Id), row.IssueKey.c_str(), reason, detail.c_str());
    } catch (const std::exception& ex) {
        LOG_ERROR("PendingActionQueueService: archiving id=%lld failed: %s", static_cast<long long>(row.Id), ex.what());
    }
}

void PendingActionQueueService::PublishSnapshot(ISyncCache& cache) { snapshot_.Publish(cache); }

void PendingActionQueueService::RunCacheActionAsync(const char* what, std::function<void(ISyncCache&)> action) {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return;
    }
    try {
        deps_.LaunchBackgroundTask([this, cache, what, action]() {
            try {
                action(*cache);
            } catch (const std::exception& ex) {
                LOG_ERROR("PendingActionQueueService::%s failed: %s", what, ex.what());
            }
            PublishSnapshot(*cache);
        });
    } catch (const std::exception& ex) {
        LOG_WARN("PendingActionQueueService: could not start %s: %s", what, ex.what());
    }
}

void PendingActionQueueService::Discard(const std::vector<std::int64_t>& ids) {
    RunCacheActionAsync("Discard", [ids](ISyncCache& cache) {
        for (const std::int64_t id : ids) {
            cache.DeletePendingAction(id);
        }
        LOG_INFO("PendingActionQueueService: discarded %zu queued action(s)", ids.size());
    });
}

void PendingActionQueueService::RestoreDead(const std::vector<std::int64_t>& originalIds) {
    RunCacheActionAsync("RestoreDead", [originalIds](ISyncCache& cache) {
        for (const std::int64_t id : originalIds) {
            (void)cache.RestoreDeadPendingAction(id);
        }
    });
}

void PendingActionQueueService::DeleteDead(const std::vector<std::int64_t>& deadIds) {
    RunCacheActionAsync("DeleteDead", [deadIds](ISyncCache& cache) {
        for (const std::int64_t id : deadIds) {
            cache.DeleteDeadPendingAction(id);
        }
    });
}

void PendingActionQueueService::SendAgain(std::int64_t id) {
    RunCacheActionAsync("SendAgain", [id](ISyncCache& cache) {
        // Only a row that needs review: any other state keeps its own replay path (an ambiguous comment
        // is still looked up on the tracker before it is sent again).
        if (!cache.TransitionPendingAction(id, PendingActionState::kNeedsReview, PendingActionState::kPending, 0,
                                           std::string())) {
            LOG_INFO("PendingActionQueueService: send-again id=%lld skipped; it no longer needs review",
                     static_cast<long long>(id));
        }
    });
    RestartReplayTimersNow(std::chrono::steady_clock::now());
}
