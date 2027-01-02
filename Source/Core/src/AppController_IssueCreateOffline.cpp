// Queue delegators plus the live create launcher (LaunchIssueCreate_); new queue logic goes in the
// services. Rules: Source/Core/src/Sync/AGENTS.md (Before you edit).
#include "AppController.h"
#include "AppControllerImpl.h"
#include "Config/CacheBackendKeyPure.h"
#include "GridContextDepsAdapter.h"
#include "ITrackerIssueMutations.h" // fan-in Phase 2: AppController.h fwd-decls it now; this TU calls Mutations() methods.

#include "LaunchClaim.h"
#include "MarkdownConvert.h"
#include "OfflineQueueService.h"
#include "PendingActionPolicyPure.h"
#include "Sync/CacheRecreatingMessage.h"
#include "Sync/HeldRowSend.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/QueueCreateOfflineAsync.h"
#include "TextMerge.h"
#include "TrackerFieldPayload.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "BackendAuditTrail.h"
#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "JiraClient.h"
#include "ProjectResolver.h"
#include "Tracker/NewIssueInheritFields.h"
#include "Tracker/QueuedDraftHoldPure.h"
#include "TrackerHttpUtils.h"
#include "Logger.h"
#include "LocalCacheManager.h"
#include "LuaAutomationHost.h" // AppControllerImpl.h holds a unique_ptr<LuaAutomationHost>
#include "StringUtil.h"
#include "Views.h"

// SanitizeOfflineQueueDetail + FormatOfflineQueueTerminalLine moved to OfflineQueueService.cpp
// alongside their only callers (TickOfflineCreates / TickOfflineFieldEdits) in Phase 1C of
// the item 12 extraction.

// --- Create-issue helpers -------------------------------------------------

IssueDraft AppController::BuildDraftFromLastTicket(const TrackerConfig& cfg) const {
    const auto snap = GetActiveTicketsSnapshot();
    const auto& tickets = *snap;
    CachedTicket lastTicket;
    if (!tickets.empty()) {
        lastTicket = tickets.back();
    }
    const std::vector<std::string>& inheritIds = smatchet::tracker::NewIssueInheritFieldIdsFor(cfg);
    // No global cfg.ProjectKey exists — pass "" as the legacy fallback.
    const std::string resolvedProject = smatchet::ResolveProjectForDraft(
        focusedContext().Backend ? &focusedContext().Backend->Connectivity() : nullptr, cfg.JqlQuery, lastTicket.id,
        /*legacyFallback*/ std::string());
    // DR6: SetFieldCatalog swaps AvailableFields on a background worker; hold the snapshot taken
    // under the guard for the whole call so the vector it reads cannot be freed under it.
    const std::shared_ptr<const std::vector<TrackerField>> availableFields = GetAvailableFields();
    return IssueDraftHelpers::FromCachedTicket(lastTicket, *availableFields, resolvedProject, cfg.DefaultIssueTypeId,
                                               cfg.DefaultIssueTypeName, inheritIds);
}

RequiredFieldSet AppController::GetRequiredFieldSet(const std::string& projectKey, const std::string& issueTypeId,
                                                    const std::string& issueTypeName) const {
    RequiredFieldSet result = GetCreateMetaFieldSet(projectKey, issueTypeId, issueTypeName);
    // The pane's own tracker decides. With no tracker yet, keep asking for a type.
    const std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&focusedContext().Backend);
    ITrackerIssueMutations* const mutations = backend ? backend->Mutations() : nullptr;
    result.RequiresIssueType = !mutations || mutations->RequiresIssueType();
    return result; // empty -> hard minimum only
}

std::future<IssueCreateResult> AppController::CreateIssueAsync(const IssueDraft& draft,
                                                               smatchet::ui::CancelToken cancel) {
    return LaunchIssueCreate_(draft, std::move(cancel), false);
}

std::future<IssueCreateResult> AppController::CreateOrQueueIssueAsync(const IssueDraft& draft,
                                                                      smatchet::ui::CancelToken cancel) {
    return LaunchIssueCreate_(draft, std::move(cancel), true);
}

namespace {

// Update path: drops the draft fields whose value already matches the cached ticket being edited.
void PruneDraftAgainstTickets(IssueDraft& draft, const std::shared_ptr<const std::vector<CachedTicket>>& snap) {
    if (!snap) {
        return;
    }
    const std::string key = draft.ExistingIssueKey;
    const auto tIt = std::find_if(snap->begin(), snap->end(), [&](const CachedTicket& t) { return t.id == key; });
    if (tIt != snap->end()) {
        IssueDraftHelpers::PruneUnchangedFields(draft, *tIt);
    }
}

// Says whether the queued draft of `result` will wait for a change of the settings, because `cfg` names another site or
// account than the draft's.
void MarkWaitsForSettings(IssueCreateResult& result, const TrackerConfig& cfg, const std::string& key,
                          const IssueDraft& draft) {
    result.HeldForSite = !smatchet::cache_keys::DraftSiteHoldReason(cfg, key, draft).empty();
    result.HeldForAccount = !result.HeldForSite && smatchet::cache_keys::HoldsLiveWrite(cfg, key, draft.QueuedAccount);
}

// Checks the settings before anything is sent. True when the draft must wait: `out` then says so, and the caller may
// save the draft to the offline queue.
bool HoldLiveDraft(const std::string& key, const IssueDraft& draft, IssueCreateResult& out) {
    MarkWaitsForSettings(out, ConfigManager::Load(), key, draft);
    if (!out.HeldForSite && !out.HeldForAccount) {
        return false;
    }
    out.Error = std::string(IssueDraftHelpers::UpdatedIssueKey(draft).empty() ? "Not created" : "Not updated") +
                (out.HeldForSite ? ": the settings name another tracker site than the one it was made for."
                                 : ": the account of the API key has changed or is not known yet.");
    out.ErrorTransient = true;
    return true;
}

// Before the queue service exists: a staged file is not uploaded at all, because only the service opens its checked
// copy and the path stored beside a staged id is never trusted.
IssueCreateResult RunCreateWithoutStagedFiles(ITrackerIssueMutations& mutations, ISyncCache* cache,
                                              const std::string& backendKey, const IssueDraft& draft,
                                              const RequiredFieldSet& required,
                                              const std::vector<TrackerField>& catalog) {
    IssueDraft unstaged = draft;
    for (StagedAttachment& file : unstaged.StagedAttachments) {
        if (!file.StagedId.empty()) {
            file.AbsPath.clear();
        }
    }
    return IssueCreatePipeline::Run(mutations, cache, backendKey, unstaged, required, catalog);
}

// Sends the draft, or holds it back when the settings name another site or account by now. Staged files go through
// their checked copies, and the files the issue did not get are queued (OfflineQueueService::RunLiveCreate).
// `submitted` covers the files since the submit; a draft that was not sent keeps a lease on them, in the result.
IssueCreateResult SendLiveDraft(OfflineQueueService* queue, ITrackerIssueMutations& mutations, ISyncCache* cache,
                                const std::string& backendKey, const IssueDraft& draft,
                                const RequiredFieldSet& required, const std::vector<TrackerField>& catalog,
                                smatchet::staging::StagedCopyLeases& leases,
                                smatchet::staging::StagedCopyLeases::Lease& submitted) {
    // Unlike the submit, this waits for a deletion that is under way. From here on only this lease is left.
    smatchet::staging::StagedCopyLeases::Lease lease = leases.Acquire(OfflineQueueService::StagedIdsOf(draft));
    submitted.reset();
    IssueCreateResult result;
    if (HoldLiveDraft(backendKey, draft, result)) {
        result.StagedLease = std::move(lease);
        return result;
    }
    if (queue != nullptr) {
        result = queue->RunLiveCreate(mutations, cache, backendKey, draft, required, catalog, std::move(lease));
    } else {
        result = RunCreateWithoutStagedFiles(mutations, cache, backendKey, draft, required, catalog);
        if (!result.Ok) {
            result.StagedLease = std::move(lease);
        }
    }
    if (IsOfflineQueueableFailure(result)) {
        // The client can refuse it for the settings too, when they changed after the check above.
        MarkWaitsForSettings(result, ConfigManager::Load(), backendKey, draft);
    }
    return result;
}

// A task that a quit destroys before its body runs, or that no thread could start, settles the future as not started,
// so the caller can tell it from a create that threw half way and may have reached the tracker (a broken promise). The
// draft's files stay leased to the result, as after any create that failed.
std::shared_ptr<smatchet::LaunchClaim>
SettleIfNeverStarted(const std::shared_ptr<std::promise<IssueCreateResult>>& promise, const std::string& account,
                     const std::shared_ptr<smatchet::staging::StagedCopyLeases::Lease>& lease) {
    return std::make_shared<smatchet::LaunchClaim>([promise, account, lease]() {
        IssueCreateResult unrun;
        unrun.NotStarted = true;
        unrun.QueuedAccount = account;
        unrun.StagedLease = std::move(*lease);
        unrun.Error = "the create did not start (the app is shutting down, or no worker could start).";
        promise->set_value(std::move(unrun));
    });
}

} // namespace

std::future<IssueCreateResult> AppController::LaunchIssueCreate_(const IssueDraft& draft,
                                                                 smatchet::ui::CancelToken cancel,
                                                                 bool queueOnNetworkFailure) {
    // Snapshot state the worker needs up front so we don't race with UI edits.
    // DR6: take the catalog snapshot under its guard — SetFieldCatalog swaps in a new immutable
    // generation on a background worker, so the worker below keeps reading the one captured here.
    const std::shared_ptr<const std::vector<TrackerField>> catalogCopy = GetAvailableFields();
    std::shared_ptr<std::promise<IssueCreateResult>> promise = std::make_shared<std::promise<IssueCreateResult>>();
    std::future<IssueCreateResult> future = promise->get_future();

    // From the submit on, no replay of another row that shares the draft's files deletes them. In a holder, because the
    // launched closure may be copied and exactly one lease must be left to end.
    const auto lease = std::make_shared<smatchet::staging::StagedCopyLeases::Lease>(
        impl_->stagedLeases_.AcquireWithoutWaiting(OfflineQueueService::StagedIdsOf(draft)));

    // An early refusal: the future is already settled with `message` when this returns.
    const auto refuse = [&promise, &future, &lease](const char* message) {
        IssueCreateResult err;
        err.StagedLease = std::move(*lease);
        err.Error = message;
        promise->set_value(std::move(err));
        return std::move(future);
    };

    const TrackerConfig submitCfg = ConfigManager::Load();
    if (submitCfg.ReadOnlyMode) {
        return refuse("Read-only mode is enabled in Preferences.");
    }

    // Latch a strong handle for the worker: a live tracker swap (SetBackend) while the create
    // runs would otherwise free the backend under the `mutations` pointer below (ADR 0012). Its cache key comes from
    // the same latch, since a create can start off the UI thread: the new ticket, or the queued draft, belongs to the
    // site this backend was built for (#2871).
    const PendingActionTarget target = LatchPendingActionTarget();
    const std::shared_ptr<ITrackerBackend>& backend = target.Backend;
    if (!backend) {
        return refuse("Tracker backend is not initialized.");
    }
    // After the latch: this asks the pane's tracker, and a switch from here on no longer changes who gets the issue.
    const RequiredFieldSet required = GetRequiredFieldSet(draft.ProjectKey, draft.IssueTypeId, draft.IssueTypeName);

    // Latched: the worker keeps the cache alive across the create even if a cache recreate withdraws it meanwhile.
    const std::shared_ptr<LocalCacheManager> cacheOwner = std::atomic_load(&Cache);
    LocalCacheManager* cache = cacheOwner.get();
    IssueDraft draftCopy = draft;
    // The account at submit: the settings can change before a failed create is queued.
    draftCopy.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(submitCfg, target.BackendKey);

    // Update path: prune fields whose draft value already matches cache so we don't
    // round-trip ADF descriptions (formatting loss), re-run no-op transitions for
    // status, or re-add issues to their current sprint.
    if (!draftCopy.ExistingIssueKey.empty()) {
        PruneDraftAgainstTickets(draftCopy, GetActiveTicketsSnapshot());
    }

    ITrackerIssueMutations* const mutations = backend->Mutations();
    if (!mutations) {
        return refuse("Tracker backend does not support issue mutations.");
    }

    const std::shared_ptr<smatchet::LaunchClaim> claim = SettleIfNeverStarted(promise, draftCopy.QueuedAccount, lease);
    // `target` is captured to keep the latched backend (and thus `mutations`) alive for the
    // duration of the worker, per ADR 0012.
    // Unless it starts, `claim` answers the future.
    (void)TryLaunchBackgroundTask([this, claim, promise, target, mutations, cacheOwner, cache, draftCopy, catalogCopy,
                                   required, cancel, queueOnNetworkFailure, lease]() {
        if (!claim->TakeForRun()) {
            return;
        }
        const std::string& cacheBackendKey = target.BackendKey;
        // Cooperative cancel (WS-A): if the owner abandoned this create (bulk-import
        // `.clear()` / window-close / shutdown) before the worker started, return a
        // benign cancelled result without the network round-trip — and crucially
        // without dereferencing `this` for the post-create refresh/hydration below.
        if (cancel.IsCancelled()) {
            IssueCreateResult cancelled;
            cancelled.Error = "Cancelled.";
            promise->set_value(std::move(cancelled));
            return;
        }
        IssueCreateResult result = SendLiveDraft(offlineQueue_.get(), *mutations, cache, cacheBackendKey, draftCopy,
                                                 required, *catalogCopy, impl_->stagedLeases_, *lease);
        result.QueuedAccount = draftCopy.QueuedAccount;
        if (queueOnNetworkFailure && IsOfflineQueueableFailure(result) && !cancel.IsCancelled() && offlineQueue_) {
            // Pillar 6: unreachable tracker — queue the (pruned) draft for replay, off the UI thread,
            // under the namespace latched at submit.
            std::string queueRefusal;
            result.QueuedOfflineId = offlineQueue_->QueueCreateOffline(draftCopy, cacheBackendKey, &queueRefusal);
            if (result.QueuedOfflineId <= 0 && !queueRefusal.empty()) {
                result.Error += " " + queueRefusal; // the cache is being recreated: say so, do not just fail
            }
        }
        // Re-check after the (long) create before the expensive refresh + hydration:
        // a cancel that landed while the create was in flight skips touching `this`
        // again, so a signalled shutdown drains fast (the result is still reported).
        if (result.Ok && !cancel.IsCancelled()) {
            // The issue exists: a refresh that throws must not turn "Created" into "may have been created" (#2900).
            try {
                // In the pane the create was started from, wherever the focus is by now (#2982).
                // An issue that was only updated is not new to it, and may be outside its view.
                const bool isNew = IssueDraftHelpers::UpdatedIssueKey(draftCopy).empty();
                ShowSavedTicketsInPane_(target,
                                        isNew ? std::vector<std::string>{result.IssueKey} : std::vector<std::string>());
                requestDeferredLiveTrackerBackendSuccessNotify_();
                // Same hydration as the grid after Create: fetch server-truth fields and merge into SQLite. From the
                // tracker that created the issue: the focused pane may have moved to another one meanwhile.
                const std::string key = result.IssueKey;
                if (!key.empty()) {
                    PrefetchIssueTicketsFrom(target, {key},
                                             isNew ? PrefetchPurpose::FillMissing : PrefetchPurpose::Reread);
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("AppController: %s was created, but showing it failed: %s", result.IssueKey.c_str(),
                          ex.what());
            }
        }
        promise->set_value(std::move(result));
    });
    return future;
}

std::int64_t AppController::QueueCreateOffline(const IssueDraft& draft) {
    return offlineQueue_ ? offlineQueue_->QueueCreateOffline(draft) : 0;
}

std::int64_t AppController::QueueCreateOffline(const IssueDraft& draft, std::string& outError) {
    return QueueCreateOffline(draft, std::string(), outError);
}

std::int64_t AppController::QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                               std::string& outError) {
    outError.clear();
    if (!offlineQueue_) {
        LOG_WARN("AppController::QueueCreateOffline: no offline queue yet (project=%s)", draft.ProjectKey.c_str());
        return 0;
    }
    LOG_TRACE("AppController::QueueCreateOffline: project=%s backendKey=%s", draft.ProjectKey.c_str(),
              backendKey.empty() ? "(focused pane, read now)" : backendKey.c_str());
    return offlineQueue_->QueueCreateOffline(draft, backendKey, &outError);
}

std::future<IssueCreateResult> smatchet::QueueCreateOfflineAsync(AppController& app, const IssueDraft& draft,
                                                                 const std::string& backendKey) {
    const std::shared_ptr<std::promise<IssueCreateResult>> promise =
        std::make_shared<std::promise<IssueCreateResult>>();
    std::future<IssueCreateResult> future = promise->get_future();
    const std::string key = backendKey.empty() ? app.FocusedCacheBackendKey() : backendKey;
    // The draft can be closed while this waits, and its own lease ends with it: a replay of another row that shares the
    // files must not delete them before the new row names them. In a holder, as in LaunchIssueCreate_.
    const auto lease = std::make_shared<smatchet::staging::StagedCopyLeases::Lease>(
        GridContextDepsAdapter(app).StagedLeases().AcquireWithoutWaiting(OfflineQueueService::StagedIdsOf(draft)));
    const std::shared_ptr<smatchet::LaunchClaim> claim = SettleIfNeverStarted(promise, draft.QueuedAccount, lease);
    // Unless it starts, `claim` answers the future.
    (void)app.TryLaunchBackgroundTask([&app, claim, promise, draft, key, lease]() {
        if (!claim->TakeForRun()) {
            return;
        }
        IssueCreateResult result;
        result.QueuedAccount = draft.QueuedAccount;
        try {
            result.QueuedOfflineId = app.QueueCreateOffline(draft, key, result.Error);
        } catch (const std::exception& ex) { // a text that is not UTF-8, for one: nothing was saved
            LOG_ERROR("QueueCreateOfflineAsync: the draft was not saved: %s", ex.what());
            result.Error = ex.what();
        }
        if (result.QueuedOfflineId <= 0) {
            result.ErrorTransient = true; // nothing was sent or saved: it can be tried again
            if (result.Error.empty()) {
                result.Error = app.OfflineCreateRefusal();
            }
            if (result.Error.empty()) {
                result.Error = "The local database did not take it.";
            }
        }
        lease->reset(); // before the result: the row names the files now, or nothing was saved
        promise->set_value(std::move(result));
    });
    return future;
}

std::string AppController::OfflineCreateRefusal() const {
    if (ConfigManager::Load().ReadOnlyMode) {
        return "Read-only mode is enabled in Preferences.";
    }
    if (!offlineQueue_) {
        return "The offline queue is not ready yet.";
    }
    const smatchet::persistence::CacheEnqueueBlock block = LocalCacheEnqueueBlock();
    if (block != smatchet::persistence::CacheEnqueueBlock::None) {
        return smatchet::sync::CacheEnqueueBlockedMessage(block);
    }
    if (!std::atomic_load(&Cache)) {
        return "The local cache is not open.";
    }
    return std::string();
}

// GetPendingCreateCount / GetDeadPendingCreateCount / GetDeadPendingCreates / GetPendingCreates:
// moved to OfflineQueueService in Phase 1A of the item 12 extraction. Thin delegators below.

size_t AppController::GetPendingCreateCount() const {
    return offlineQueue_ ? offlineQueue_->GetPendingCreateCount() : 0;
}

size_t AppController::GetDeadPendingCreateCount() const {
    return offlineQueue_ ? offlineQueue_->GetDeadPendingCreateCount() : 0;
}

std::vector<DeadPendingCreate> AppController::GetDeadPendingCreates() const {
    return offlineQueue_ ? offlineQueue_->GetDeadPendingCreates() : std::vector<DeadPendingCreate>{};
}

std::vector<PendingCreate> AppController::GetPendingCreates() const {
    return offlineQueue_ ? offlineQueue_->GetPendingCreates() : std::vector<PendingCreate>{};
}

AppController::DeadLetterRestoreSummary
AppController::RestoreDeadPendingCreates(const std::vector<std::int64_t>& originalIds) {
    return offlineQueue_ ? offlineQueue_->RestoreDeadPendingCreates(originalIds)
                         : AppController::DeadLetterRestoreSummary{};
}

std::string AppController::TakeLegacyPendingStartupBanner() {
    return offlineQueue_ ? offlineQueue_->TakeLegacyPendingStartupBanner() : std::string{};
}

AppController::DeadLetterDeleteSummary
AppController::DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) {
    return offlineQueue_ ? offlineQueue_->DeleteDeadPendingCreates(deadIds) : AppController::DeadLetterDeleteSummary{};
}

AppController::PendingQueueDeleteSummary
AppController::DeletePendingCreates(const std::vector<std::int64_t>& pendingIds) {
    return offlineQueue_ ? offlineQueue_->DeletePendingCreates(pendingIds) : AppController::PendingQueueDeleteSummary{};
}

std::int64_t AppController::QueueFieldEditOffline(const std::string& issueKey, const std::string& fieldId,
                                                  const std::string& fieldsPayloadJson, std::string& outError,
                                                  const std::string& originalRichValue,
                                                  const std::string& originalValue, bool hasOriginalValue) {
    if (!offlineQueue_) {
        outError = "Offline queue not initialized.";
        return 0;
    }
    return offlineQueue_->QueueFieldEditOffline(issueKey, fieldId, fieldsPayloadJson, outError, originalRichValue,
                                                originalValue, hasOriginalValue);
}

std::vector<PendingFieldEditRecord> AppController::GetPendingFieldEdits() const {
    return offlineQueue_ ? offlineQueue_->GetPendingFieldEdits() : std::vector<PendingFieldEditRecord>{};
}

std::vector<DeadPendingFieldEdit> AppController::GetDeadPendingFieldEdits() const {
    return offlineQueue_ ? offlineQueue_->GetDeadPendingFieldEdits() : std::vector<DeadPendingFieldEdit>{};
}

bool AppController::ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedValue,
                                             const std::string& richKind, const std::string& kind) {
    if (!offlineQueue_ || !offlineQueue_->ResolveFieldEditConflict(id, resolvedValue, richKind, kind)) {
        return false;
    }
    offlineQueue_->RestartReplayTimersNow(std::chrono::steady_clock::now());
    return true;
}

AppController::PendingFieldEditDeleteSummary
AppController::DeletePendingFieldEdits(const std::vector<std::int64_t>& ids) {
    return offlineQueue_ ? offlineQueue_->DeletePendingFieldEdits(ids) : AppController::PendingFieldEditDeleteSummary{};
}

AppController::DeadFieldEditDeleteSummary
AppController::DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) {
    return offlineQueue_ ? offlineQueue_->DeleteDeadPendingFieldEdits(deadIds)
                         : AppController::DeadFieldEditDeleteSummary{};
}

AppController::DeadFieldEditRestoreSummary
AppController::RestoreDeadPendingFieldEdits(const std::vector<std::int64_t>& originalIds) {
    return offlineQueue_ ? offlineQueue_->RestoreDeadPendingFieldEdits(originalIds)
                         : AppController::DeadFieldEditRestoreSummary{};
}

// TickOfflineCreates / TickOfflineFieldEdits: moved to OfflineQueueService in Phase 1C of the
// item 12 extraction. The replay-timer state members + their mutex live in the service too.

void AppController::TickOfflineCreates() {
    if (offlineQueue_) {
        offlineQueue_->TickOfflineCreates();
    }
}

void AppController::TickOfflineFieldEdits() {
    if (offlineQueue_) {
        offlineQueue_->TickOfflineFieldEdits();
    }
}

void AppController::TickPendingActions() {
    if (pendingActions_) {
        pendingActions_->Tick();
    }
}

namespace {

// One pane lookup, so the interface, the queue namespace and the local update always name the same pane.
PendingActionTarget LatchTargetFrom(const GridLiveContext& pane, TrackerConnectivityState connectivity) {
    PendingActionTarget target;
    // One latch: this runs on MCP and automation threads while the UI thread may be switching sites (#2871).
    LatchedBackend latched = pane.LatchBackend();
    target.BackendGeneration = latched.Generation;
    target.Backend = std::move(latched.Backend); // a strong handle: alive while the write is in flight
    target.BackendKey = std::move(latched.CacheKey);
    // Read here, when the user acts: an edit can wait behind others, and the settings may name another account by then.
    if (smatchet::cache_keys::CacheBackendKeyKind(target.BackendKey) == "Linear") { // the others have no mark
        target.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), target.BackendKey);
    }
    target.PaneId = pane.PaneId;
    target.Connectivity = connectivity;
    return target;
}

} // namespace

PendingActionTarget AppController::LatchPendingActionTarget() const {
    return LatchTargetFrom(focusedContext(), GetLastTrackerConnectivityState());
}

GridLiveContext* AppController::FindPaneContext_(const std::string& paneId) const {
    std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
    const auto it = gridContexts_.find(paneId);
    return it != gridContexts_.end() ? it->second.get() : nullptr;
}

LatchedBackend AppController::LatchPaneBackend(const std::string& paneId) const {
    const GridLiveContext* const pane = FindPaneContext_(paneId);
    return pane != nullptr ? pane->LatchBackend() : LatchedBackend();
}

PendingActionTarget AppController::LatchPendingActionTargetForPane(const std::string& paneId) const {
    const GridLiveContext* const pane = FindPaneContext_(paneId);
    if (pane == nullptr) {
        PendingActionTarget none;
        none.PaneId = paneId;
        none.Connectivity = GetLastTrackerConnectivityState();
        return none;
    }
    return LatchTargetFrom(*pane, GetLastTrackerConnectivityState());
}

PendingActionSubmitResult AppController::SubmitPendingAction(PendingActionKind kind, const PendingActionTarget& target,
                                                             const std::string& issueKey,
                                                             const std::string& payloadJson) {
    return SubmitThroughPendingActions_(
        [&](PendingActionQueueService& service) { return service.SubmitOrQueue(kind, target, issueKey, payloadJson); });
}

PendingActionSubmitResult AppController::SubmitThroughPendingActions_(
    const std::function<PendingActionSubmitResult(PendingActionQueueService&)>& submit) {
    if (!pendingActions_) {
        PendingActionSubmitResult notReady;
        notReady.Error = "Smatchet is still starting; try again in a moment.";
        return notReady;
    }
    PendingActionSubmitResult result = submit(*pendingActions_);
    if (result.QueuedAfterNetworkFailure) {
        // The live send just failed on the network: probe now rather than after the probe interval.
        PostToMainThread([this]() { RequestTrackerProbeNow(); });
    }
    return result;
}

PendingActionSubmitResult AppController::SubmitOrQueueComment(const PendingActionTarget& target,
                                                              const std::string& issueKey, const std::string& body) {
    // The queued time anchors the dedupe check if a send is interrupted (PendingActionPolicyPure.h).
    const std::int64_t nowSec =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return SubmitPendingAction(PendingActionKind::CommentAdd, target, issueKey,
                               smatchet::pendingaction::BuildCommentActionPayload(body, nowSec));
}

PendingActionSubmitResult AppController::SubmitOrQueueCommentWithAttachments(
    const PendingActionTarget& target, const std::string& issueKey, const std::string& body,
    const std::vector<PendingAttachmentRef>& files, std::vector<AttachmentSubmitOutcome>* outPerFile) {
    return SubmitThroughPendingActions_([&](PendingActionQueueService& service) {
        return service.SubmitOrQueueCommentWithAttachments(target, issueKey, body, files, outPerFile);
    });
}

PendingActionSubmitResult AppController::SubmitOrQueueWorklog(const PendingActionTarget& target,
                                                              const std::string& issueId, const std::string& timeSpent,
                                                              const std::string& timeRemaining,
                                                              const std::string& adjustEstimate,
                                                              const std::string& workDescription,
                                                              const std::string& startedDate) {
    smatchet::pendingaction::WorklogActionPayload worklog;
    worklog.TimeSpent = timeSpent;
    worklog.TimeRemaining = timeRemaining;
    worklog.AdjustEstimate = adjustEstimate;
    worklog.Description = workDescription;
    worklog.Started = startedDate;
    const PendingActionSubmitResult result = SubmitPendingAction(
        PendingActionKind::WorklogAdd, target, issueId, smatchet::pendingaction::BuildWorklogActionPayload(worklog));
    if (result.K == PendingActionSubmitResult::Kind::Sent) {
        // Re-read the time-tracking fields the worklog changed, from the tracker that received it. Best
        // effort: the worklog is already sent, so a failed start must not turn the result into Failed.
        try {
            PrefetchIssueTicketsFrom(target, {issueId}, PrefetchPurpose::Reread);
        } catch (const std::exception& ex) {
            LOG_WARN("AppController: could not re-read %s after its worklog: %s", issueId.c_str(), ex.what());
        }
    }
    return result;
}

PendingActionSubmitResult AppController::SubmitOrQueueWatch(const PendingActionTarget& target,
                                                            const std::string& issueKey) {
    return SubmitPendingAction(PendingActionKind::WatchAdd, target, issueKey,
                               smatchet::pendingaction::kWatchActionPayload);
}

std::shared_ptr<const OfflineQueueSnapshot> AppController::GetOfflineQueueSnapshot() const {
    static const std::shared_ptr<const OfflineQueueSnapshot> kEmpty = std::make_shared<OfflineQueueSnapshot>();
    return offlineQueue_ ? offlineQueue_->Snapshot() : kEmpty;
}

std::shared_ptr<const PendingActionsSnapshot> AppController::GetPendingActionsSnapshot() const {
    static const std::shared_ptr<const PendingActionsSnapshot> kEmpty = std::make_shared<PendingActionsSnapshot>();
    return pendingActions_ ? pendingActions_->Snapshot() : kEmpty;
}

std::int64_t AppController::FindQueuedPendingActionId(PendingActionKind kind, const std::string& issueKey) const {
    const std::shared_ptr<const PendingActionsSnapshot> snap = GetPendingActionsSnapshot();
    if (snap->Pending.empty()) {
        return 0; // the common case: no backend-key copy per frame
    }
    const std::string backendKey = FocusedCacheBackendKey();
    const std::string wire = PendingActionKindWire(kind);
    const auto row = std::find_if(snap->Pending.begin(), snap->Pending.end(), [&](const PendingActionRecord& r) {
        return r.BackendKey == backendKey && r.Kind == wire && r.IssueKey == issueKey;
    });
    return row == snap->Pending.end() ? 0 : row->Id;
}

std::string AppController::FocusedCacheBackendKey() const { return focusedContext().CacheBackendKeyCopy(); }

void AppController::Impl::RepublishQueueViews(ISyncCache& cache) {
    if (app_.offlineQueue_) {
        app_.offlineQueue_->PublishSnapshot(cache);
    }
    if (app_.pendingActions_) {
        app_.pendingActions_->PublishSnapshot(cache);
    }
}

void AppController::Impl::InitQueuedDiscards() {
    if (queuedDiscards_) {
        return;
    }
    smatchet::sync::QueuedRowDiscards::Deps deps;
    deps.CacheNow = [this]() { return app_.SyncCacheShared(); };
    deps.Launch = [this](std::function<void()> task) { app_.LaunchBackgroundTask(std::move(task)); };
    deps.Republish = [this](ISyncCache& cache) { RepublishQueueViews(cache); };
    deps.PostToUi = [this](std::function<void()> task) {
        app_.mainThreadDispatcher.PostCompletionToMainThread(std::move(task));
    };
    queuedDiscards_ = std::make_unique<smatchet::sync::QueuedRowDiscards>(std::move(deps));
}

smatchet::sync::QueuedRowDiscards* AppController::QueueDiscards() { return impl_->queuedDiscards_.get(); }

void AppController::DiscardPendingActions(const std::vector<std::int64_t>& ids) {
    if (pendingActions_) {
        pendingActions_->Discard(ids);
    }
}

void AppController::RestoreDeadPendingActions(const std::vector<std::int64_t>& originalIds) {
    if (pendingActions_) {
        pendingActions_->RestoreDead(originalIds);
        pendingActions_->RestartReplayTimersNow(std::chrono::steady_clock::now());
    }
}

void AppController::DeleteDeadPendingActions(const std::vector<std::int64_t>& deadIds) {
    if (pendingActions_) {
        pendingActions_->DeleteDead(deadIds);
    }
}

void AppController::SendPendingActionAgain(std::int64_t id) {
    if (pendingActions_) {
        pendingActions_->SendAgain(id);
    }
}

void AppController::SendHeldRow(const smatchet::sync::HeldRowSend& send,
                                std::function<void(smatchet::sync::HeldRowSendResult)> onDone) {
    const LaunchResult launched = TryLaunchBackgroundTask([this, send, onDone]() {
        smatchet::sync::HeldRowSendResult result = smatchet::sync::HeldRowSendResult::Failed;
        try {
            const std::shared_ptr<ISyncCache> cache = SyncCacheShared();
            if (cache) {
                result = smatchet::sync::ApplyHeldRowSend(*cache, ConfigManager::Load(), send);
                const char* const queue = send.Queue == SyncQueue::Creates      ? "pending_creates"
                                          : send.Queue == SyncQueue::FieldEdits ? "pending_field_edits"
                                                                                : "pending_actions";
                BackendAuditTrail::AppendResult("offline_queue_send_with_current_key", "ui", std::string(),
                                                std::to_string(send.Id),
                                                result == smatchet::sync::HeldRowSendResult::Queued, std::string(),
                                                nlohmann::json{{"queue", queue}});
                impl_->RepublishQueueViews(*cache);
            }
        } catch (const std::exception& ex) {
            LOG_WARN("Offline queue: row %lld may not have been handed over: %s", static_cast<long long>(send.Id),
                     ex.what());
        }
        mainThreadDispatcher.PostCompletionToMainThread([this, result, onDone]() {
            if (result == smatchet::sync::HeldRowSendResult::Queued) {
                RetryOfflineQueuesNow();
            }
            if (onDone) {
                onDone(result);
            }
        });
    });
    if (launched == LaunchResult::Failed && onDone) {
        onDone(smatchet::sync::HeldRowSendResult::Failed);
    }
}

void AppController::RetryOfflineQueuesNow() {
    // An explicit retry must not wait out a timer pushed forward during an outage. It also rereads both
    // queues (on a worker), so the panel and the replay decide from what the database holds now, rows
    // written outside the queue services included. Replay starts once the reread view is published.
    const auto now = std::chrono::steady_clock::now();
    impl_->replayReachability_.CheckAll(now); // a tracker that was down is asked before anything is sent
    if (offlineQueue_) {
        offlineQueue_->RequestSnapshotRefresh();
        offlineQueue_->RestartReplayTimersNow(now);
    }
    if (pendingActions_) {
        pendingActions_->RequestSnapshotRefresh();
        pendingActions_->RestartReplayTimersNow(now);
    }
    TickOfflineCreates();
    TickOfflineFieldEdits();
    TickPendingActions();
}
