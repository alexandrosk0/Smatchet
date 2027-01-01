#include "GridContextDepsAdapter.h"

#include "AppController.h"
#include "AppControllerImpl.h" // the attachment staging store
// The pImpl's inline constructor needs the Lua automation host complete in every TU that includes it.
#include "LuaAutomationHost.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConnectivityMonitorService.h"
#include "GridContextFieldCatalogOps.h"
#include "GridLiveContext.h"
#include "Sync/OfflineQueueService.h"
#include "Sync/PaneRowRule.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/RemoteChangeInvalidationPure.h"
#include "ITrackerBackendFactory.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "NetworkUsageTracker.h"
#include "OfflineFirstPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

GridContextDepsAdapter::GridContextDepsAdapter(AppController& app, GridLiveContext& ctx) : app_(app), ctx_(&ctx) {}

GridContextDepsAdapter::GridContextDepsAdapter(AppController& app) : app_(app), ctx_(nullptr) {}

// Pane-frozen adapters answer with their latched context; focus-following adapters re-resolve the
// focused pane on EVERY call. focusedContext() is never null (the default context is permanent) and
// returns a non-const reference through app_ — constness does not propagate through a reference
// member, so this stays callable from the const overrides below.
GridLiveContext& GridContextDepsAdapter::ctx() const { return ctx_ != nullptr ? *ctx_ : app_.focusedContext(); }

// ---- IOfflineQueueDeps (and shared with ITicketSyncDeps) ------------------------------

ISyncCache* GridContextDepsAdapter::Cache() { return std::atomic_load(&app_.Cache).get(); }

// DR6: atomic_load snapshot of the cache shared_ptr so an off-thread caller (QueueCreateOffline)
// holds it alive across the whole operation while the UI thread swaps it in
// the cache recreate. Mirrors the ADR-0012 Backend atomic_load reader pattern above.
// LocalCacheManager derives from ISyncCache, so the shared_ptr converts implicitly.
std::shared_ptr<ISyncCache> GridContextDepsAdapter::CacheShared() { return std::atomic_load(&app_.Cache); }

// LocalCacheManager also implements ILookupCache (Pillar 6 offline lookups); same latched load.
std::shared_ptr<ILookupCache> GridContextDepsAdapter::LookupCacheShared() { return std::atomic_load(&app_.Cache); }

// Backend reads go through std::atomic_load so the shared_ptr-instance read can't race the
// atomic_exchange of a live swap in GridLiveContext::InstallBackend. The ALIASING shared_ptr keeps the
// whole backend alive for as long as the caller holds the role handle — stronger than the
// ADR-0012 graveyard alone, which only covers swaps, not Slice-3 context retirement.
std::shared_ptr<ITrackerIssueReader> GridContextDepsAdapter::ReaderShared() const {
    std::shared_ptr<ITrackerBackend> b = std::atomic_load(&ctx().Backend);
    if (!b) {
        return nullptr;
    }
    return std::shared_ptr<ITrackerIssueReader>(b, &b->Reader());
}

std::shared_ptr<ITrackerIssueMutations> GridContextDepsAdapter::MutationsShared() const {
    std::shared_ptr<ITrackerBackend> b = std::atomic_load(&ctx().Backend);
    if (!b || b->Mutations() == nullptr) {
        return nullptr;
    }
    return std::shared_ptr<ITrackerIssueMutations>(b, b->Mutations());
}

std::shared_ptr<ITrackerCollaboration> GridContextDepsAdapter::CollaborationShared() const {
    std::shared_ptr<ITrackerBackend> b = std::atomic_load(&ctx().Backend);
    if (!b || b->Collaboration() == nullptr) {
        return nullptr;
    }
    return std::shared_ptr<ITrackerCollaboration>(b, b->Collaboration());
}

namespace {

/// One pane's client with what belongs to it, from one latch.
LatchedReplayBackend LatchPaneForReplay(const GridLiveContext& pane) {
    LatchedBackend latched = pane.LatchBackend();
    LatchedReplayBackend out;
    out.PaneId = pane.PaneId;
    out.CacheKey = std::move(latched.CacheKey);
    out.Generation = latched.Generation;
    const std::shared_ptr<ITrackerBackend>& client = latched.Backend;
    if (!client) {
        return out;
    }
    out.Reader = std::shared_ptr<ITrackerIssueReader>(client, &client->Reader());
    out.Connectivity = std::shared_ptr<ITrackerConnectivity>(client, &client->Connectivity());
    if (ITrackerIssueMutations* const mutations = client->Mutations()) {
        out.Mutations = std::shared_ptr<ITrackerIssueMutations>(client, mutations);
    }
    if (ITrackerCollaboration* const collaboration = client->Collaboration()) {
        out.Collaboration = std::shared_ptr<ITrackerCollaboration>(client, collaboration);
    }
    {
        const GridContextFieldCatalog& cat = pane.fieldCatalog;
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        out.Fields = cat.AvailableFields;
        out.IssueTypes = cat.AvailableIssueTypeMeta;
    }
    if (pane.backendGeneration_.load() != latched.Generation) { // the catalog may be the next tracker's
        out.Fields.reset();
        out.IssueTypes.reset();
    }
    return out;
}

} // namespace

std::vector<const GridLiveContext*> GridContextDepsAdapter::OpenPanes() const {
    std::vector<const GridLiveContext*> panes{&ctx()};
    // Pointers only under the map lock (#1457 order); a pane retired meanwhile stays readable as a husk.
    std::lock_guard<std::mutex> mapLk(app_.gridContextsMutex_);
    for (const auto& entry : app_.gridContexts_) {
        if (entry.second && entry.second.get() != panes.front()) {
            panes.push_back(entry.second.get());
        }
    }
    return panes;
}

std::vector<LatchedReplayBackend> GridContextDepsAdapter::LatchReplayTargets() const {
    std::vector<LatchedReplayBackend> targets;
    const std::vector<const GridLiveContext*> panes = OpenPanes();
    for (const GridLiveContext* pane : panes) {
        LatchedReplayBackend latched = LatchPaneForReplay(*pane);
        if (!latched.Reader || latched.CacheKey.empty()) {
            continue;
        }
        latched.Focused = pane == panes.front();
        const auto same = std::find_if(targets.begin(), targets.end(), [&latched](const LatchedReplayBackend& target) {
            return target.CacheKey == latched.CacheKey;
        });
        if (same == targets.end()) {
            targets.push_back(std::move(latched));
        } else if ((!same->Fields || same->Fields->empty()) && latched.Fields && !latched.Fields->empty()) {
            same->Fields = std::move(latched.Fields); // a second pane on that tracker has loaded its catalog
            same->IssueTypes = std::move(latched.IssueTypes);
        }
    }
    return targets;
}

QueuedRowTracker GridContextDepsAdapter::TrackerForQueuedRow(const std::string& backendKey) const {
    QueuedRowTracker out;
    if (backendKey.empty()) {
        return out;
    }
    for (const GridLiveContext* pane : OpenPanes()) { // the focused pane's catalog is the likeliest loaded
        const LatchedBackend latched = pane->LatchBackend();
        if (!latched.Backend || latched.CacheKey != backendKey) {
            continue;
        }
        std::shared_ptr<const std::vector<TrackerField>> fields;
        {
            const GridContextFieldCatalog& cat = pane->fieldCatalog;
            std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
            fields = cat.AvailableFields;
        }
        if (!fields || pane->backendGeneration_.load() != latched.Generation) {
            continue; // the pane switched tracker between the two reads: the catalog may be the other tracker's
        }
        if (out.Fields && fields->empty()) {
            continue; // no better than the pane found already
        }
        ITrackerIssueMutations* const mutations = latched.Backend->Mutations();
        out.Fields = std::move(fields);
        out.Mutations = mutations != nullptr ? std::shared_ptr<ITrackerIssueMutations>(latched.Backend, mutations)
                                             : std::shared_ptr<ITrackerIssueMutations>();
        if (!out.Fields->empty()) {
            return out;
        }
    }
    return out;
}

ITrackerConnectivity* GridContextDepsAdapter::BackendConnectivity() {
    auto b = std::atomic_load(&ctx().Backend);
    return b ? &b->Connectivity() : nullptr;
}

void GridContextDepsAdapter::LaunchBackgroundTask(std::function<void()> task) {
    app_.LaunchBackgroundTask(std::move(task));
}

void GridContextDepsAdapter::PostToMainThread(std::function<void()> fn) { app_.PostToMainThread(std::move(fn)); }

void GridContextDepsAdapter::RefreshLocalData() { app_.RefreshLocalData(); }

// Friend access: the checked impl is private on purpose — every checked caller must name the
// context it latched the generation from, and this adapter's ctx() is exactly that context.
// Focus-following adapters can resolve a DIFFERENT context here than the one BackendGeneration()
// was captured from (a focus switch mid-replay). That is safe rather than silently wrong because
// backendGeneration_ is seeded per context from a process-wide stride (GridLiveContext.h), so a
// cross-context comparison always mismatches and the apply is dropped instead of landing on the
// wrong pane.
void GridContextDepsAdapter::RefreshLocalData(std::uint64_t capturedBackendGeneration) {
    app_.RefreshLocalDataCheckedImpl_(ctx(), &capturedBackendGeneration);
}

void GridContextDepsAdapter::ShowCreatedIssues(const LatchedReplayBackend& latched,
                                               const std::vector<std::string>& issueKeys) {
    PendingActionTarget pane;
    pane.PaneId = latched.PaneId;
    pane.BackendKey = latched.CacheKey;
    pane.BackendGeneration = latched.Generation;
    app_.ShowSavedTicketsInPane_(pane, issueKeys);
    if (issueKeys.empty()) {
        return; // only rows it shows already have changed
    }
    // The saved rows hold only what the draft had. The status, the reporter and the rest come from the tracker, as
    // after a direct create (#3511).
    const GridLiveContext* const context = app_.liveContextForTarget_(pane);
    if (context == nullptr) {
        return;
    }
    LatchedBackend now = context->LatchBackend();
    if (now.Generation != pane.BackendGeneration || now.CacheKey != pane.BackendKey) {
        return; // it moved to another site since the check above
    }
    pane.Backend = std::move(now.Backend);
    try {
        app_.PrefetchIssueTicketsFrom(pane, issueKeys, AppController::PrefetchPurpose::FillMissing);
    } catch (const std::exception& ex) {
        // The issues are created and shown; the next sync fills them.
        LOG_WARN("GridContextDepsAdapter: could not read %zu created issue(s) back: %s", issueKeys.size(), ex.what());
    }
}

void GridContextDepsAdapter::NoteFieldEditSent(const std::string& backendKey, const std::string& issueKey,
                                               const std::string& fieldId) {
    for (const std::pair<GridLiveContext*, std::uint64_t>& pane : app_.PanesOfCacheKey_(backendKey)) {
        GridLiveContext& c = *pane.first;
        std::lock_guard<std::mutex> lock(c.activeTicketsMutex_);
        if (c.backendGeneration_.load() != pane.second) {
            continue; // it switched tracker meanwhile
        }
        const auto shown = std::find_if(c.ActiveTickets.begin(), c.ActiveTickets.end(),
                                        [&issueKey](const CachedTicket& row) { return row.id == issueKey; });
        if (shown != c.ActiveTickets.end()) {
            c.localRefreshGate_.NoteSentField(*shown, fieldId, std::chrono::steady_clock::now());
        }
    }
}

void GridContextDepsAdapter::RequestDeferredLiveTrackerBackendSuccessNotify() {
    NoteAnswered(CacheBackendKey());
    app_.requestDeferredLiveTrackerBackendSuccessNotify_();
}

bool GridContextDepsAdapter::OpenStagedAttachment(const std::string& stagedId, std::uint64_t expectedSize,
                                                  const std::string& expectedSha256, StagedUploadFile& out) {
    smatchet::staging::VerifiedStagedFile file;
    if (!app_.impl_->attachmentStaging_ ||
        !app_.impl_->attachmentStaging_->OpenVerified(stagedId, expectedSize, expectedSha256, file)) {
        return false;
    }
    out.AbsPath = std::move(file.AbsPath);
    out.Hold = std::move(file.Hold);
    return true;
}

bool GridContextDepsAdapter::StageAttachmentFromPath(StagedAttachment& file, std::string& outError) {
    if (!app_.impl_->attachmentStaging_) {
        outError = "Attachments cannot be saved right now.";
        return false;
    }
    const smatchet::staging::StageResult staged = app_.impl_->attachmentStaging_->StageFromPath(
        file.AbsPath, smatchet::staging::StageOrigin::Create, app_.backgroundTasks_.ShutdownFlag());
    if (!staged.Ok) {
        outError = staged.Error;
        return false;
    }
    file.StagedId = staged.StagedId;
    file.AbsPath = staged.AbsPath;
    file.FileName = staged.FileName;
    file.SizeBytes = staged.SizeBytes;
    file.Sha256 = staged.Sha256;
    return true;
}

void GridContextDepsAdapter::RemoveStagedAttachment(const std::string& stagedId) {
    if (app_.impl_->attachmentStaging_) {
        app_.impl_->attachmentStaging_->Remove(stagedId);
    }
}

smatchet::staging::StagedCopyLeases& GridContextDepsAdapter::StagedLeases() { return app_.impl_->stagedLeases_; }

const smatchet::sync::QueuedRowDiscards* GridContextDepsAdapter::QueuedDiscards() const {
    return app_.impl_->queuedDiscards_.get();
}

CreateLeftoverOutcome GridContextDepsAdapter::QueueCreateLeftovers(const std::string& backendKey,
                                                                   const std::string& issueKey,
                                                                   const IssueCreateResult& result) {
    // Always there: WireCoreServices makes it before any create can run.
    return app_.pendingActions_->QueueCreateLeftovers(backendKey, issueKey, result);
}

void GridContextDepsAdapter::NotifyReplayedCreateAttachmentFailures(const std::string& issueKey,
                                                                    const std::string& summary) {
    app_.PostToMainThread([issueKey, summary]() {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::Format("attachments.replay_created_title", "Created %s", issueKey.c_str()), summary,
            ToastType::Warning, 8000);
    });
}

// Declared in both IOfflineQueueDeps and ITicketSyncDeps; this single override satisfies both.
std::string GridContextDepsAdapter::CacheBackendKey() const { return ctx().CacheBackendKeyCopy(); }

bool GridContextDepsAdapter::IsCacheRecreating() const { return app_.IsLocalCacheRecreating(); }

smatchet::persistence::CacheEnqueueBlock GridContextDepsAdapter::EnqueueBlock() const {
    return app_.LocalCacheEnqueueBlock();
}

std::uint64_t GridContextDepsAdapter::BackendGeneration() const { return ctx().backendGeneration_.load(); }

// ---- ITicketSyncDeps ------------------------------------------------------------------

ITrackerIssueReader* GridContextDepsAdapter::Backend() {
    auto b = std::atomic_load(&ctx().Backend);
    return b ? &b->Reader() : nullptr;
}

void GridContextDepsAdapter::SetBackend(std::unique_ptr<ITrackerBackend> backend) {
    SetBackend(std::move(backend), ctx().CacheBackendKeyCopy());
}

void GridContextDepsAdapter::SetBackend(std::unique_ptr<ITrackerBackend> backend, const std::string& cacheKey) {
    // The shutdown cancel token, which InitBackends gives the startup client: a field write blocked in the HTTP retry
    // window is then aborted at quit after a switch too. It goes in before any other thread can see the client.
    if (backend) {
        if (ITrackerIssueMutations* const mutations = backend->Mutations()) {
            mutations->SetMutationCancelToken(app_.automationShutdownCancel_);
        }
    }
    const std::string previousKey = ctx().CacheBackendKeyCopy();
    if (cacheKey != previousKey &&
        !smatchet::cache_keys::IsSameLinearSiteIdentified(ConfigManager::Load(), previousKey, cacheKey)) {
        // The other site's catalog goes before its client does: no write is then checked or built by it, and it does
        // not answer for the new site, so that one's catalog is fetched.
        smatchet::catalogops::ClearCatalogInMemoryInto(ctx().fieldCatalog, /*clearUsers=*/true);
    }
    // Live tracker swap. The replaced backend is RETIRED (defer-free) into the AppController-shared graveyard, not
    // freed, so any raw Reader/Mutations/Connectivity pointer a worker captured before the swap stays valid until
    // shutdown. See ADR 0012.
    std::shared_ptr<ITrackerBackend> old =
        ctx().InstallBackend(std::shared_ptr<ITrackerBackend>(std::move(backend)), cacheKey);
    {
        // The saved rows the refresh gate remembers belong to the namespace the pane just left.
        std::lock_guard<std::mutex> lock(ctx().activeTicketsMutex_);
        ctx().localRefreshGate_.ClearSavedRows();
    }
    app_.RetireBackend(std::move(old));
    // A pane catalog fetch parked because the pane had no backend yet (its first sync was held back) resumes now.
    app_.notePaneBackendInstalled_(ctx().PaneId);
}

ITrackerBackendFactory* GridContextDepsAdapter::BackendFactory() { return app_.backendFactory_.get(); }

bool GridContextDepsAdapter::IdentifyTrackerAccount(TrackerConfig& cfg) {
    return app_.backendFactory_ == nullptr || app_.impl_->trackerAccounts_.Identify(cfg, *app_.backendFactory_) !=
                                                  smatchet::sync::AccountIdentification::Unreachable;
}

void GridContextDepsAdapter::AdoptProvenQueuedWrites(const TrackerConfig& cfg) {
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&app_.Cache); // a recreate may withdraw it
    if (cache && smatchet::sync::AdoptProvenLinearWrites(*cache, cfg) > 0) {
        app_.impl_->RepublishQueueViews(*cache);
        RestartReplayTimers(std::chrono::steady_clock::now()); // a pass may just have held them for minutes
    }
}

void GridContextDepsAdapter::SetCacheBackendKey(const std::string& key) { ctx().SetCacheBackendKey(key); }

smatchet::sync::ReplayGate GridContextDepsAdapter::AskReplayGate(const std::string& backendKey) const {
    using smatchet::sync::ReplayGate;
    const ReplayGate gate = app_.impl_->replayReachability_.Ask(backendKey, std::chrono::steady_clock::now());
    // A client is asked with the active settings, which name another site than this one's: no answer about it.
    return gate == ReplayGate::CheckFirst && smatchet::cache_keys::IsOffActiveSite(ConfigManager::Load(), backendKey)
               ? ReplayGate::Wait
               : gate;
}

bool GridContextDepsAdapter::CheckTargetAnswers(const LatchedReplayBackend& target) {
    using smatchet::sync::ReplayGate;
    smatchet::sync::ReplayReachability& reachability = app_.impl_->replayReachability_;
    const ReplayGate gate = reachability.TakeCheck(target.CacheKey, std::chrono::steady_clock::now());
    if (gate != ReplayGate::CheckFirst) {
        return gate == ReplayGate::Send;
    }
    // From here on every way out reports the check, or this tracker would never be asked again.
    TrackerReachabilityProbeResult answer;
    answer.Kind = TrackerReachabilityProbeKind::TransportDown;
    TrackerConfig cfg;
    try {
        if (target.Connectivity && !IsShuttingDown()) {
            cfg = ConfigManager::Load();
            cfg.TrackerType =
                smatchet::cache_keys::CacheBackendKeyKind(target.CacheKey); // the settings name the focused pane's
            answer = target.Connectivity->ProbeReachability(cfg);
        }
    } catch (const std::exception& ex) {
        LOG_WARN("GridContextDepsAdapter: the check before a replay failed: %s", ex.what());
    } catch (...) {
        LOG_WARN("GridContextDepsAdapter: the check before a replay failed with a non-std exception");
    }
    if (IsTrackerDown(answer.Kind)) {
        reachability.NoteCheckFailed(target.CacheKey, std::chrono::steady_clock::now());
        LOG_INFO("GridContextDepsAdapter: %s does not answer; its queued changes wait",
                 smatchet::cache_keys::DescribeCacheBackendKey(target.CacheKey).c_str());
        return false;
    }
    NoteAnswered(target.CacheKey);
    smatchet::sync::NoteProbedAccount(cfg, answer.Account);
    return true;
}

void GridContextDepsAdapter::RequestConnectivityProbe(const std::string& backendKey) {
    app_.impl_->replayReachability_.NoteSuspect(backendKey, std::chrono::steady_clock::now());
    if (backendKey == CacheBackendKey()) {
        app_.RequestTrackerProbeNow(); // the status bar and the live writes learn of it too
    }
}

void GridContextDepsAdapter::NoteTrackerAnswered(const std::string& backendKey) {
    NoteAnswered(backendKey);
    if (backendKey == CacheBackendKey()) {
        app_.requestDeferredLiveTrackerBackendSuccessNotify_();
    }
}

void GridContextDepsAdapter::NoteAnswered(const std::string& backendKey) const {
    const auto now = std::chrono::steady_clock::now();
    if (app_.impl_->replayReachability_.NoteAnswered(backendKey, now)) {
        LOG_INFO("GridContextDepsAdapter: %s answers again; the queued changes are sent",
                 smatchet::cache_keys::DescribeCacheBackendKey(backendKey).c_str());
        RestartQueues(now);
    }
}

std::string GridContextDepsAdapter::FocusedSiteKey() const { return app_.focusedContext().CacheBackendKeyCopy(); }

void GridContextDepsAdapter::NoteProbedTracker(const std::string& siteKey, bool down) {
    if (!down) {
        NoteAnswered(siteKey);
        return;
    }
    // The monitor asks this tracker again on the same plan. A pass asks only when the monitor has not by then: it
    // pauses while the app is idle, and follows the focus.
    constexpr std::chrono::seconds kMonitorHeadStart{15};
    app_.impl_->replayReachability_.NoteCheckFailed(siteKey, std::chrono::steady_clock::now(), kMonitorHeadStart);
}

smatchet::sync::TrackerTrafficSample GridContextDepsAdapter::SampleTrackerTraffic() const {
    const NetworkUsageSnapshot snap = NetworkUsageTracker::Instance().GetSnapshot();
    smatchet::sync::TrackerTrafficSample sample;
    sample.Requests = snap.trackerRequests;
    sample.UploadBytes = snap.trackerUploadBytes;
    sample.DownloadBytes = snap.trackerDownloadBytes;
    return sample;
}

void GridContextDepsAdapter::PublishOwnedTicketIds(const std::vector<std::string>& ids) {
    GridLiveContext& c = ctx();
    // A restore whose read failed stays unsettled (RP-4) and nothing is saved until it settles: a finished sync is the
    // moment to try again. On a worker, one at a time; once settled this only posts the pending saves.
    app_.LaunchPaneOwnedRestore_();
    if (ids.empty()) {
        app_.RecordPaneOwnsNothing_(c.CacheBackendKeyCopy(), c.PaneId);
    } else {
        app_.SetPaneOwnedTicketIds(c.CacheBackendKeyCopy(), c.PaneId, ids);
    }
    // An issue added while the session ended is noted first and recorded after that: either its own record lands after
    // the set above, or it is named here.
    std::unordered_set<std::string> added;
    {
        std::lock_guard<std::mutex> lock(c.activeTicketsMutex_);
        ++c.syncRostersRecorded_;
        added = c.addedDuringSync_;
    }
    for (const std::string& id : added) {
        app_.AddPaneOwnedTicketId(c.CacheBackendKeyCopy(), c.PaneId, id);
    }
}

void GridContextDepsAdapter::ResetSyncAppliedIds() {
    GridLiveContext& c = ctx();
    std::lock_guard<std::mutex> lock(c.activeTicketsMutex_);
    c.syncAppliedIds_.clear();
}

void GridContextDepsAdapter::NoteSyncAppliedIds(const std::vector<std::string>& ids) {
    GridLiveContext& c = ctx();
    std::lock_guard<std::mutex> lock(c.activeTicketsMutex_);
    c.syncAppliedIds_.insert(ids.begin(), ids.end());
}

std::uint64_t GridContextDepsAdapter::MarkLocalEdits() { return ctx().localRefreshGate_.Begin(); }

bool GridContextDepsAdapter::LocallyEditedSince(const std::string& id, std::uint64_t mark) const {
    return ctx().localRefreshGate_.EditedSince(id, mark);
}

void GridContextDepsAdapter::ResetLocallyAddedIds() {
    GridLiveContext& c = ctx();
    std::lock_guard<std::mutex> lock(c.activeTicketsMutex_);
    c.addedDuringSync_.clear();
}

bool GridContextDepsAdapter::LocallyAddedDuringSync(const std::string& id) const {
    return ctx().addedDuringSync_.count(id) != 0;
}

void GridContextDepsAdapter::KeepRecentEdits(std::vector<CachedTicket>& rows) const {
    const GridLiveContext& c = ctx();
    const std::size_t kept =
        c.localRefreshGate_.KeepRecentEdits(c.ActiveTickets, rows, std::chrono::steady_clock::now());
    if (kept > 0) {
        LOG_DEBUG("cache.rows: %zu fetched row(s) of the version from before a recent edit keep the edited fields",
                  kept);
    }
}

void GridContextDepsAdapter::ResaveShownRows(const std::vector<std::string>& ids) { app_.ResaveShownRows_(ctx(), ids); }

void GridContextDepsAdapter::PublishViewListedIds(const std::vector<std::string>& ids) {
    ctx().monitorState.SetViewListing(ids); // UI thread, same discipline as the other monitor bookkeeping
}

void GridContextDepsAdapter::OnViewListingCompleted(ViewListingCompletion completion) {
    GridLiveContext& c = ctx();
    c.monitorState.ViewListedQuery = completion.query;
    c.monitorState.ViewListedViewId = completion.viewId;
    c.monitorState.ViewListedViewName = completion.viewName;
    app_.onViewListingCompleted_(c, std::move(completion));
}

// Re-pointed (Phase 3): the connectivity state moved into the GLOBAL ConnectivityMonitorService.
// Every per-pane adapter forwards its connectivity writes into that one instance (N writers, one
// service). The service is constructed eagerly in Initialize before the first tick, so these
// runtime overrides always have a live target.
void GridContextDepsAdapter::SetLastTrackerTicketSyncWarning(const std::string& message, bool transient) {
    if (app_.connectivity_) {
        app_.connectivity_->SetLastTicketSyncWarning(message, transient);
    }
}

void GridContextDepsAdapter::SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState state) {
    if (smatchet::offline::IsOfflineState(static_cast<::TrackerConnectivityState>(state))) {
        app_.impl_->replayReachability_.NoteDown(CacheBackendKey(), std::chrono::steady_clock::now());
    } else if (state != ITicketSyncDeps::ConnectivityState::Unknown) {
        NoteAnswered(CacheBackendKey());
    }
    if (app_.connectivity_) {
        // Lockstep cast (Phase 3 R5): the deps-side connectivity-state enum mirrors the global
        // tracker connectivity-state enum, with values kept in sync and asserted by the fixture.
        app_.connectivity_->SetLastState(static_cast<::TrackerConnectivityState>(state));
    }
}

void GridContextDepsAdapter::SetNextTrackerConnectivityProbeAt(std::chrono::steady_clock::time_point at) {
    if (app_.connectivity_) {
        app_.connectivity_->SetNextProbeAt(at);
    }
}

void GridContextDepsAdapter::PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) {
    // This pane's tracker only. Through the connectivity monitor it would be the focused one's (#3303).
    PushReplayTimers(CacheBackendKey(), now + ConnectivityMonitorService::ReplayDelayWhileDown());
}

// UI-glue: map the UI-free SyncNotifyLevel onto a ToastType and push a toast. This adapter is
// the chokepoint where TicketSyncService's UI-free notification re-acquires its ImGui toast
// rendering (debt 2026-06-07 — sync-imgui-coupling). No `default:` case so a future enumerator
// trips Clang -Werror,-Wswitch instead of silently mapping to Info.
void GridContextDepsAdapter::NotifySyncStatus(const std::string& title, const std::string& message,
                                              ITicketSyncDeps::SyncNotifyLevel level, int durationMs) {
    ToastType type = ToastType::Info;
    switch (level) {
    case ITicketSyncDeps::SyncNotifyLevel::Info:
        type = ToastType::Info;
        break;
    case ITicketSyncDeps::SyncNotifyLevel::Success:
        type = ToastType::Success;
        break;
    case ITicketSyncDeps::SyncNotifyLevel::Warning:
        type = ToastType::Warning;
        break;
    case ITicketSyncDeps::SyncNotifyLevel::Error:
        type = ToastType::Error;
        break;
    }
    SmatchetToastManager::Instance().Push(title, message, type, durationMs);
}

void GridContextDepsAdapter::OnRosterClearedByBackendSwap() { app_.seedRosterAfterBackendSwap_(ctx()); }

void GridContextDepsAdapter::OnViewAsked(const TrackerConfig& cfg) { app_.applyAskedView_(ctx(), cfg); }

void GridContextDepsAdapter::OnNamedIssuesAnswered(const TrackerConfig& cfg, const std::vector<std::string>& absent) {
    const std::shared_ptr<const smatchet::sync::PaneRowRule> asked = ctx().RowRule();
    if (!asked || !asked->SameView(smatchet::sync::PaneRowRule(cfg))) {
        return; // another view was asked for meanwhile
    }
    const std::shared_ptr<smatchet::sync::PaneRowRule> rule = std::make_shared<smatchet::sync::PaneRowRule>(*asked);
    rule->SetAbsent(absent);
    ctx().SetRowRule(rule);
}

void GridContextDepsAdapter::OnStreamingSyncSessionFinished(TrackerErrorKind errorKind) {
    // UI thread: same single-thread discipline as the latches below.
    GridLiveContext& c = ctx();
    const smatchet::PaneSyncFailure failure = smatchet::ClassifyPaneSyncFailure(errorKind);
    c.lastSyncFailure = failure;
    c.syncRetryAfter = std::chrono::steady_clock::time_point();
    if (failure == smatchet::PaneSyncFailure::None) {
        // A finished reload may have changed the view's size and the tracker's answers: the change monitor tries the
        // roster again and forgets the keys it saw refused.
        c.monitorState.ResetForReload();
        return;
    }
    // Failed session: re-arm so the next focus switch / visibility kick retries the sync instead of treating the pane
    // as sync-live forever.
    c.initialSyncKicked = false;
    c.lastSyncedJql.clear();
    if (failure == smatchet::PaneSyncFailure::MayPass) {
        // Storm damping (issue #1081): the re-arm above + the per-frame kick site retried a
        // fast-failing backend at FRAME RATE. Open a 30 s retry window instead — the kick
        // site bails while now < syncRetryAfter (PaneSyncKickPolicy.h; same 30 s as the lookup backoff).
        c.syncRetryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        return;
    }
    c.syncRetryAfter = std::chrono::steady_clock::now() + smatchet::kRefusedSyncRetry;
    LOG_INFO("GridContextDepsAdapter: the tracker refused the sync of pane '%s' (%s); it is sent again in 15 minutes, "
             "or once the tracker settings or (with a sign-in) the query or the view change, or on a refresh.",
             c.PaneId.c_str(), ToString(errorKind));
}

std::mutex& GridContextDepsAdapter::ActiveTicketsMutex() { return ctx().activeTicketsMutex_; }

std::vector<CachedTicket>& GridContextDepsAdapter::ActiveTickets() { return ctx().ActiveTickets; }

void GridContextDepsAdapter::SetActiveTicketsPublished(std::shared_ptr<const std::vector<CachedTicket>> snap) {
    // CONTRACT (issue #1081): the caller MUST hold ctx().activeTicketsMutex_ —
    // activeTicketsPublished_ is guarded by it (GridLiveContext.h). An unguarded publish
    // races worker-thread writers and locked readers on the shared_ptr control block
    // (C++14 UB → std::terminate). Enforced by the publish-under-lock doctest case
    // (BackendSwitchRace1081.test.cpp); std::mutex has no portable same-thread "is held
    // by me" probe, so a runtime assert here would itself be UB — keep new call sites
    // inside an ActiveTicketsMutex() lock scope.
    ctx().activeTicketsPublished_ = std::move(snap);
}

void GridContextDepsAdapter::BumpActiveTicketsRevision() { ctx().ActiveTicketsRevision.fetch_add(1); }

std::uint64_t GridContextDepsAdapter::ActiveTicketsRevisionNow() const { return ctx().ActiveTicketsRevision.load(); }

void GridContextDepsAdapter::PruneEditMetaCacheToActiveTickets() { app_.PruneEditMetaCacheToActiveTickets(); }

void GridContextDepsAdapter::OnTicketsRemotelyChanged(const std::vector<std::string>& ids) {
    // This adapter's own pane, not the focused one: its tickets' cached transitions and permissions live under
    // its tracker namespace.
    smatchet::sync::InvalidateRemotelyChangedTickets(
        ctx().CacheBackendKeyCopy(), ids,
        [this](const std::string& key, const std::string& id) { app_.InvalidateIssueTransitions(key, id); },
        [this](const std::string& key, const std::string& id) { app_.InvalidateIssueEditMeta(key, id); });
}

void GridContextDepsAdapter::WarmIssueTypeEditMetaAtStartAsync(TrackerConfig cfg) {
    app_.WarmIssueTypeEditMetaAtStartAsync(std::move(cfg));
}

void GridContextDepsAdapter::NotifyLuaTicketDataChanged() { app_.NotifyLuaTicketDataChanged(); }

bool GridContextDepsAdapter::GetPendingLuaWindowBump() const { return app_.pendingLuaWindowBump_; }

void GridContextDepsAdapter::SetPendingLuaWindowBump(bool value) { app_.pendingLuaWindowBump_ = value; }

// ---- IEditMetaDeps --------------------------------------------------------------------

// Per-context latched backend (matches the ReaderShared/Backend discipline above): atomic_load so
// the shared_ptr-instance read can't race a live SetBackend swap. The whole backend stays alive as
// long as the warm worker holds the returned shared_ptr (ADR-0012).
std::shared_ptr<ITrackerBackend> GridContextDepsAdapter::BackendShared() const {
    return std::atomic_load(&ctx().Backend);
}

bool GridContextDepsAdapter::IsShuttingDown() const { return app_.IsShuttingDown(); }

// THIS adapter's context, not AppController::GetActiveTicketsSnapshot() (which always re-resolves
// the focused pane). A pane-frozen adapter must answer with its OWN pane's rows — otherwise an
// edit-meta / field-edit call raised by a background pane validated against the focused pane's grid.
std::shared_ptr<const std::vector<CachedTicket>> GridContextDepsAdapter::GetActiveTicketsSnapshot() const {
    return ctx().ActiveTicketsSnapshot();
}

std::vector<std::shared_ptr<const std::vector<CachedTicket>>>
GridContextDepsAdapter::GetActiveTicketsSnapshotsAllPanes() const {
    return app_.CollectActiveTicketSnapshotsAcrossContexts();
}

// Per-context: a pane-frozen adapter answers from its own pane's catalog, so an
// edit-meta check for an unfocused pane is never judged against the focused pane's field ids.
std::shared_ptr<const TrackerField> GridContextDepsAdapter::FindFieldSnapshotById(const std::string& fieldId) const {
    return ctx().fieldCatalog.FindFieldSnapshot(fieldId);
}

// CONST overload, distinct from the non-const one above: its callers (field edits, editmeta) do not say which tracker
// answered, and the focus may have moved since. So nothing is noted for the replay; when the focused tracker counts as
// down, the monitor asks it now instead of at the end of its backoff.
void GridContextDepsAdapter::RequestDeferredLiveTrackerBackendSuccessNotify() const {
    if (app_.impl_->replayReachability_.IsDown(CacheBackendKey())) {
        app_.RequestTrackerProbeNow();
    }
    app_.requestDeferredLiveTrackerBackendSuccessNotify_();
}

TrackerConnectivityState GridContextDepsAdapter::TrackerConnectivity() const {
    return app_.GetLastTrackerConnectivityState();
}

// ---- IFieldEditDeps -------------------------------------------------------------------
// const-RequestDeferred is reused from the IEditMetaDeps override above.
// The pane-scoped methods resolve the edit's LATCHED pane (#2260), not ctx(): an edit keeps its pane
// even when focus moves before its worker or post-back runs.

// HasCache() is a PREDICATE, not the raw Cache* — keeps FieldEditPipelineService SQLite-free
// (ADR-0020 sync-cache purity). Global state, so reads app_ (matches Cache() above).
bool GridContextDepsAdapter::HasCache() const { return std::atomic_load(&app_.Cache) != nullptr; }

PendingActionTarget GridContextDepsAdapter::LatchFocusedPaneTarget() const { return app_.LatchPendingActionTarget(); }

std::shared_ptr<const std::vector<CachedTicket>>
GridContextDepsAdapter::TicketsSnapshotFor(const PendingActionTarget& target) const {
    return app_.TicketsSnapshotForTarget_(target);
}

void GridContextDepsAdapter::UpdateTicketFor(const PendingActionTarget& target, const CachedTicket& ticket,
                                             bool queued) {
    app_.UpdateTicketForTarget_(target, ticket, queued);
}

// Called on the field-edit worker (CommitOrQueue); QueueFieldEditOffline latches the cache once. The
// row is stamped with the edit's latched namespace, so it goes straight to the queue service.
std::int64_t GridContextDepsAdapter::EnqueueOfflineFieldEdit(const PendingFieldEditRecord& edit,
                                                             std::string& outError) {
    if (!app_.offlineQueue_) {
        outError = "Offline queue not initialized.";
        return 0;
    }
    return app_.offlineQueue_->QueueFieldEditOffline(edit.IssueKey, edit.FieldId, edit.FieldsPayloadJson, outError,
                                                     edit.OriginalRichValue, edit.OriginalValue, edit.HasOriginalValue,
                                                     edit.BackendKey, edit.QueuedAccount);
}

bool GridContextDepsAdapter::HasQueuedFieldEdit(const std::string& backendKey, const std::string& issueKey,
                                                const std::string& fieldId) const {
    return app_.offlineQueue_ && app_.offlineQueue_->MayHaveQueuedFieldEdit(backendKey, issueKey, fieldId);
}

std::unordered_set<std::string> GridContextDepsAdapter::IssuesWithQueuedFieldEdit(const std::string& backendKey,
                                                                                  const std::string& fieldId) const {
    std::unordered_set<std::string> issues;
    if (!app_.offlineQueue_) {
        return issues;
    }
    for (const PendingFieldEditRecord& row : app_.offlineQueue_->GetPendingFieldEdits()) {
        if (row.BackendKey == backendKey && row.FieldId == fieldId) {
            issues.insert(row.IssueKey);
        }
    }
    return issues;
}

// ---- IConnectivityDeps ----------------------------------------------------------------
// DISTINCT from the ctx()-routed BackendShared() / catalog accessors above (Phase 3 R1): the
// connectivity FSM re-resolves the FOCUSED context LIVE every call, so these forward to
// app_.BackendShared() / app_.fieldCatalog() (focused-context routing), NOT ctx(). IsShuttingDown()
// is reused from the IEditMetaDeps override above. Catalog reads and clears take availableFieldsMutex_, like the
// catalog workers that write them.

std::shared_ptr<ITrackerBackend> GridContextDepsAdapter::FocusedBackendShared() const { return app_.BackendShared(); }

std::string GridContextDepsAdapter::FocusedFieldCatalogError() const { return app_.fieldCatalog().ErrorCopy(); }

bool GridContextDepsAdapter::FocusedFieldCatalogErrorTransient() const {
    const GridContextFieldCatalog& cat = app_.fieldCatalog();
    std::lock_guard<std::mutex> lock(cat.availableFieldsMutex_);
    return cat.LastTrackerFieldCatalogErrorTransient;
}

std::string GridContextDepsAdapter::FocusedFieldCatalogWarning() const { return app_.fieldCatalog().WarningCopy(); }

void GridContextDepsAdapter::ClearFocusedFieldCatalogWarning() {
    GridContextFieldCatalog& cat = app_.fieldCatalog();
    std::lock_guard<std::mutex> lock(cat.availableFieldsMutex_);
    cat.LastTrackerFieldCatalogWarning.clear();
}

void GridContextDepsAdapter::BumpFocusedFieldCatalogRevision() {
    app_.fieldCatalog().TrackerFieldCatalogRevision.fetch_add(1);
}

// Null-queue guard lives here (moved off the service per the plan) so the service stays unaware of
// offlineQueue_ lifetime. Forwards to OfflineQueueService's replay-timer controls.
void GridContextDepsAdapter::PushReplayTimers(const std::string& siteKey,
                                              std::chrono::steady_clock::time_point pushTo) {
    if (app_.offlineQueue_) {
        app_.offlineQueue_->PushReplayTimersForward(siteKey, pushTo);
    }
    if (app_.pendingActions_) {
        app_.pendingActions_->PushReplayTimersForward(siteKey, pushTo);
    }
}

void GridContextDepsAdapter::RestartReplayTimers(std::chrono::steady_clock::time_point now) { RestartQueues(now); }

void GridContextDepsAdapter::RestartQueues(std::chrono::steady_clock::time_point now) const {
    if (app_.offlineQueue_) {
        app_.offlineQueue_->RestartReplayTimersNow(now);
    }
    if (app_.pendingActions_) {
        app_.pendingActions_->RestartReplayTimersNow(now);
    }
}

// ---- IAttachmentAppUpdateDeps (Phase 4) ----------------------------------------------
// Global host state — these forward to app_ regardless of the adapter's mode (the host callbacks + URL-open +
// app-quit are AppController-global, not per-pane). The adapter is a friend of AppController, so the
// HostCallbacks struct read is direct. OpenUrl / RequestAppQuit are the existing public const methods
// (scheme-allowlist + null-handler guard live inside them).
const HostCallbacks& GridContextDepsAdapter::Host() const { return app_.hostCallbacks_; }

bool GridContextDepsAdapter::OpenUrl(const std::string& url) const { return app_.TryOpenUrl(url); }

void GridContextDepsAdapter::RequestAppQuit() const { app_.RequestAppQuit(); }

bool GridContextDepsAdapter::IsTrackerOffline() const { return app_.IsTrackerOffline(); }
