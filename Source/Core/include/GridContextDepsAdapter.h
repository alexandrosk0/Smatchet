#pragma once

// GridContextDepsAdapter — concrete implementation of `IOfflineQueueDeps` and
// `ITicketSyncDeps` that forwards per-context methods (`Backend`/`SetBackend`/`ActiveTickets*`)
// to a `GridLiveContext&` and global methods (`Cache`, connectivity banner, offline-replay
// timers, Lua notify) to a live `AppController&`. Split from the former
// AppControllerDepsAdapter in multi-grid Slice 1 (ADR-0018): the adapter is the chokepoint
// that lets `ITicketSyncDeps` — and therefore TicketSyncService, its tests, and every
// external call site — stay unchanged while the engine state de-singletons.
// TWO MODES (see the constructors): PANE-FROZEN latches one `GridLiveContext&` for life, and
// FOCUS-FOLLOWING re-resolves `app.focusedContext()` on every call. Every per-context method
// goes through the private `ctx()` accessor, which resolves whichever mode this adapter is in.
// Owned by AppController via `std::unique_ptr` (`depsAdapter_` for the focus-following one,
// `paneAdapters_[paneId]` for the pane-frozen ones); constructed in `AppController::Initialize`
// / `EnsurePaneContextLive` and destroyed before any AppController member it forwards to. A
// pane-frozen adapter never dereferences a dead `ctx_`: retired contexts park as ADR-0012 husks
// in `retiredContexts_` until `~AppController`, and the only caller of a pane-frozen adapter is
// that context's own TicketSyncService, which dies with it.
// Why two interfaces, one adapter: both interfaces surface overlapping state
// (`Cache`, `Backend`, the connectivity-banner / deferred-notify pair). Implementing both on a
// single adapter keeps the wiring trivial — AppController owns one adapter, passes the same
// pointer to both services via a different interface upcast. Tests substitute two independent
// fake adapters (`FakeOfflineQueueDeps`, `FakeTicketSyncDeps`) so a unit test of one service
// is never forced to stub methods the other service touches.

#include "IOfflineQueueDeps.h"
#include "ITicketSyncDeps.h"
#include "IEditMetaDeps.h"
#include "IFieldEditDeps.h"
#include "IConnectivityDeps.h"
#include "IAttachmentAppUpdateDeps.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "ITrackerBackend.h"

class AppController;
class ISyncCache;
class ITrackerConnectivity;
class ITrackerIssueMutations;
class ITrackerIssueReader;
class ITrackerBackendFactory;
struct GridLiveContext;
struct HostCallbacks;
struct TrackerConfig;
struct TrackerField;

class GridContextDepsAdapter : public IOfflineQueueDeps,
                               public ITicketSyncDeps,
                               public IEditMetaDeps,
                               public IFieldEditDeps,
                               public IConnectivityDeps,
                               public IAttachmentAppUpdateDeps {
  public:
    /// PANE-FROZEN mode: every per-context method resolves to `ctx` for the adapter's whole life.
    /// Used for a pane's own `TicketSyncService` — the service must keep talking to the context it
    /// was created for even while another pane holds focus.
    GridContextDepsAdapter(AppController& app, GridLiveContext& ctx);

    /// FOCUS-FOLLOWING mode: every per-context method resolves to `app.focusedContext()` at CALL
    /// time. Used for the process-wide services AppController owns one of (edit-meta, field-edit,
    /// offline-queue, connectivity, attachment/app-update): they act on whatever pane the user is
    /// looking at, so freezing them to the default pane at Initialize time made a Plane-pane cell
    /// edit submit against the default pane's Jira backend + cache key.
    explicit GridContextDepsAdapter(AppController& app);

    // ---- IOfflineQueueDeps ------------------------------------------------------------
    ISyncCache* Cache() override;
    std::shared_ptr<ISyncCache> CacheShared() override;
    /// Latched role handles (aliasing shared_ptr onto the atomic_load'ed backend) — replay
    /// workers capture these so a live backend swap / Slice-3 context retirement can never
    /// dangle the subobject pointers (debt 2026-06-07).
    std::shared_ptr<ITrackerIssueReader> ReaderShared() const override;
    std::shared_ptr<ITrackerIssueMutations> MutationsShared() const override;
    std::shared_ptr<ITrackerCollaboration> CollaborationShared() const override;
    std::vector<LatchedReplayBackend> LatchReplayTargets() const override;
    QueuedRowTracker TrackerForQueuedRow(const std::string& backendKey) const override;
    void LaunchBackgroundTask(std::function<void()> task) override;
    void PostToMainThread(std::function<void()> fn) override;
    void RefreshLocalData() override;
    /// Generation-checked variant (issue #1081): forwards THIS adapter's ctx() into
    /// AppController's checked refresh impl. On a pane-frozen adapter capture + re-check + apply
    /// all happen on the SAME context. On a focus-following adapter a focus switch mid-flight can
    /// re-resolve a DIFFERENT context here — that drops the apply rather than landing it on the
    /// wrong pane, because backendGeneration_ is seeded per context from a disjoint band
    /// (NextBackendGenerationSeed, GridLiveContext.h) so a cross-context compare never matches.
    /// Safe to call from replay workers: retired contexts park as defer-free husks in
    /// AppController::retiredContexts_ until ~AppController, so ctx_ never dangles.
    void RefreshLocalData(std::uint64_t capturedBackendGeneration) override;
    void NoteFieldEditSent(const std::string& backendKey, const std::string& issueKey,
                           const std::string& fieldId) override;
    void ShowCreatedIssues(const LatchedReplayBackend& latched, const std::vector<std::string>& issueKeys) override;
    void RequestDeferredLiveTrackerBackendSuccessNotify() override;
    bool OpenStagedAttachment(const std::string& stagedId, std::uint64_t expectedSize,
                              const std::string& expectedSha256, StagedUploadFile& out) override;
    bool StageAttachmentFromPath(StagedAttachment& file, std::string& outError) override;
    void RemoveStagedAttachment(const std::string& stagedId) override;
    smatchet::staging::StagedCopyLeases& StagedLeases() override;
    const smatchet::sync::QueuedRowDiscards* QueuedDiscards() const override;
    CreateLeftoverOutcome QueueCreateLeftovers(const std::string& backendKey, const std::string& issueKey,
                                               const IssueCreateResult& result) override;
    void NotifyReplayedCreateAttachmentFailures(const std::string& issueKey, const std::string& summary) override;
    // Declared in BOTH interfaces (same signature) — this single override satisfies both,
    // like RequestDeferredLiveTrackerBackendSuccessNotify above. Forwards to the context's
    // mutex-guarded key (multi-grid Slice 1b).
    std::string CacheBackendKey() const override;
    /// The cache-recreate gate (IOfflineQueueDeps): a queued edit that finds no cache words its failure for it.
    bool IsCacheRecreating() const override;
    smatchet::persistence::CacheEnqueueBlock EnqueueBlock() const override;
    /// Capture-then-check token (issue #1081) — the context's backendGeneration_ atomic.
    std::uint64_t BackendGeneration() const override;

    // ---- ITicketSyncDeps --------------------------------------------------------------
    ITrackerIssueReader* Backend() override;
    ITrackerConnectivity* BackendConnectivity() override;
    void SetBackend(std::unique_ptr<ITrackerBackend> backend, const std::string& cacheKey) override;
    /// Test arrange only: installs a client under the key the pane already has. Product code names the key.
    void SetBackend(std::unique_ptr<ITrackerBackend> backend);
    ITrackerBackendFactory* BackendFactory() override;
    void SetCacheBackendKey(const std::string& key) override;
    bool IdentifyTrackerAccount(TrackerConfig& cfg) override;
    void AdoptProvenQueuedWrites(const TrackerConfig& cfg) override;
    smatchet::sync::ReplayGate AskReplayGate(const std::string& backendKey) const override;
    bool CheckTargetAnswers(const LatchedReplayBackend& target) override;
    void RequestConnectivityProbe(const std::string& backendKey) override;
    void NoteTrackerAnswered(const std::string& backendKey) override;
    /// Records THIS pane's kept ids under (cache backend key, pane id). They stay after the hidden-pane LRU has
    /// evicted this context's rows.
    void PublishOwnedTicketIds(const std::vector<std::string>& ids) override;
    void ResetSyncAppliedIds() override;
    void NoteSyncAppliedIds(const std::vector<std::string>& ids) override;
    std::uint64_t MarkLocalEdits() override;
    bool LocallyEditedSince(const std::string& id, std::uint64_t mark) const override;
    void KeepRecentEdits(std::vector<CachedTicket>& rows) const override;
    void ResaveShownRows(const std::vector<std::string>& ids) override;
    void PublishViewListedIds(const std::vector<std::string>& ids) override;
    void OnRosterClearedByBackendSwap() override;
    void OnViewAsked(const TrackerConfig& cfg) override;
    void OnNamedIssuesAnswered(const TrackerConfig& cfg, const std::vector<std::string>& absent) override;
    void OnViewListingCompleted(ViewListingCompletion completion) override;
    /// Tracker HTTP counters from the process-wide NetworkUsageTracker (delta-sync session stats).
    smatchet::sync::TrackerTrafficSample SampleTrackerTraffic() const override;
    void SetLastTrackerTicketSyncWarning(const std::string& message, bool transient) override;
    void SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState state) override;
    void SetNextTrackerConnectivityProbeAt(std::chrono::steady_clock::time_point at) override;
    void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) override;
    void NotifySyncStatus(const std::string& title, const std::string& message, ITicketSyncDeps::SyncNotifyLevel level,
                          int durationMs) override;
    // Failed session → re-arm the context's initial-sync latch + drop its recorded JQL so
    // the next pane focus switch retries instead of suppressing the re-sync forever
    // UI thread (TickStreamingApply) — same single-thread
    // discipline as the latch itself.
    void OnStreamingSyncSessionFinished(TrackerErrorKind errorKind) override;
    // RequestDeferredLiveTrackerBackendSuccessNotify shared with IOfflineQueueDeps.
    std::mutex& ActiveTicketsMutex() override;
    std::vector<CachedTicket>& ActiveTickets() override;
    void SetActiveTicketsPublished(std::shared_ptr<const std::vector<CachedTicket>> snap) override;
    void BumpActiveTicketsRevision() override;
    std::uint64_t ActiveTicketsRevisionNow() const override;
    void PruneEditMetaCacheToActiveTickets() override;
    void OnTicketsRemotelyChanged(const std::vector<std::string>& ids) override;
    void WarmIssueTypeEditMetaAtStartAsync(TrackerConfig cfg) override;
    void NotifyLuaTicketDataChanged() override;
    bool GetPendingLuaWindowBump() const override;
    void SetPendingLuaWindowBump(bool value) override;

    // ---- IEditMetaDeps ----------------------------------------------------------------
    // LaunchBackgroundTask is shared with IOfflineQueueDeps (same signature) — the override above
    // satisfies this interface's method too, and so does the CacheBackendKey() override declared in
    // the IOfflineQueueDeps block. IsShuttingDown() below is shared the same way.
    std::shared_ptr<ITrackerBackend> BackendShared() const override;
    std::shared_ptr<ILookupCache> LookupCacheShared() override;
    bool IsShuttingDown() const override;
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override;
    /// Every live pane's roster, for the process-wide editmeta prune (see IEditMetaDeps).
    std::vector<std::shared_ptr<const std::vector<CachedTicket>>> GetActiveTicketsSnapshotsAllPanes() const override;
    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const override;
    // CONST overload — distinct from the non-const RequestDeferredLiveTrackerBackendSuccessNotify()
    // above (shared by IOfflineQueueDeps + ITicketSyncDeps). Both are needed; they forward to the
    // same AppController method.
    void RequestDeferredLiveTrackerBackendSuccessNotify() const override;
    TrackerConnectivityState TrackerConnectivity() const override;

    // ---- IFieldEditDeps ---------------------------------------------------------------
    // The CONST RequestDeferredLiveTrackerBackendSuccessNotify() (IEditMetaDeps) is already declared
    // above — its single override satisfies IFieldEditDeps too (do NOT redeclare it). The pane-scoped
    // methods resolve the edit's latched pane, never ctx().
    bool HasCache() const override;
    PendingActionTarget LatchFocusedPaneTarget() const override;
    std::shared_ptr<const std::vector<CachedTicket>>
    TicketsSnapshotFor(const PendingActionTarget& target) const override;
    void UpdateTicketFor(const PendingActionTarget& target, const CachedTicket& ticket, bool queued) override;
    std::int64_t EnqueueOfflineFieldEdit(const PendingFieldEditRecord& edit, std::string& outError) override;
    bool HasQueuedFieldEdit(const std::string& backendKey, const std::string& issueKey,
                            const std::string& fieldId) const override;
    std::unordered_set<std::string> IssuesWithQueuedFieldEdit(const std::string& backendKey,
                                                              const std::string& fieldId) const override;

    // ---- IConnectivityDeps ------------------------------------------------------------
    // IsShuttingDown() is shared with IEditMetaDeps (same signature) — the override above
    // satisfies this interface too. These accessors are deliberately DISTINCT from the frozen-ctx_
    // BackendShared() / catalog overrides above: the connectivity FSM re-resolves the FOCUSED
    // context LIVE on every call, so these forward to app_.BackendShared() / app_.fieldCatalog()
    // (LIVE focus), NOT ctx_. Reusing the frozen-ctx_ bodies would silently break multi-pane
    // behaviour after a focus switch (Phase 3 R1). Catalog reads and clears take
    // availableFieldsMutex_, like the catalog workers that write them.
    std::shared_ptr<ITrackerBackend> FocusedBackendShared() const override;
    std::string FocusedFieldCatalogError() const override;
    bool FocusedFieldCatalogErrorTransient() const override;
    std::string FocusedFieldCatalogWarning() const override;
    void ClearFocusedFieldCatalogWarning() override;
    void BumpFocusedFieldCatalogRevision() override;
    void PushReplayTimers(std::chrono::steady_clock::time_point pushTo) override;
    void RestartReplayTimers(std::chrono::steady_clock::time_point now) override;
    std::string FocusedSiteKey() const override;
    void NoteProbedTracker(const std::string& siteKey, bool down) override;

    // ---- IAttachmentAppUpdateDeps -----------------------------------------------------
    // All four are genuinely-new signatures (no sibling interface declares them): the host-callback
    // struct read + the const OpenUrl / RequestAppQuit forwards the attachment + installer paths use, and
    // the offline check the attachment cache consults.
    const HostCallbacks& Host() const override;
    bool OpenUrl(const std::string& url) const override;
    void RequestAppQuit() const override;
    bool IsTrackerOffline() const override;

  private:
    /// The context every per-context method resolves against: `*ctx_` in pane-frozen mode,
    /// `app_.focusedContext()` (re-resolved per call) in focus-following mode. Defined in the .cpp
    /// because AppController is only forward-declared here.
    GridLiveContext& ctx() const;
    /// This adapter's own pane first, then the other open ones.
    std::vector<const GridLiveContext*> OpenPanes() const;
    /// Records that this tracker is up. When it was down, the queues start again at once.
    void NoteAnswered(const std::string& backendKey) const;
    void RestartQueues(std::chrono::steady_clock::time_point now) const;

    AppController& app_;   ///< Shared/global state (cache, connectivity, catalog, Lua).
    GridLiveContext* ctx_; ///< Frozen per-context state; null = follow the focused pane.
};
