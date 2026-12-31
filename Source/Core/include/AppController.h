#ifndef APP_CONTROLLER_H
#define APP_CONTROLLER_H

// 1. MUST BE INCLUDED FIRST FOR GCC 13+ COMPATIBILITY
#include <limits>
#include <cstdint>

// 2. Lua / sol2 fully lifted off this header (hardening #19c). AppController.h includes
//    ZERO sol2: the sol-typed binding methods + the recorder/replay value types + the
//    McpToolDefinition type all live on AppController::Impl (src-only AppControllerImpl.h)
//    behind the ILuaBindingHost interface. The ~100 Ui/Commands includers no longer
//    transitively compile <sol/sol.hpp>. Only forward declarations are needed here.
class ILuaBindingHost;
namespace smatchet {
namespace lua {
struct ImCmd;
struct LuaFieldCacheEntry;
struct LuaWindowEntry;
struct PendingLuaWindowOp;
struct McpToolDefinition;
} // namespace lua
} // namespace smatchet

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <vector>
#include <set>
#include <string>
#include <utility>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <future>
#include <map>
#include "GridLiveContext.h"
#include "ITrackerBackend.h"
#include "SmatchetResult.h" // VoidResult (field-edit delegators — #21 AppController public-API flip)
#include "MainThreadDispatcher.h"
#include "Commands/IAppThreading.h"
#include "SmatchetMergeWatchNotifyServer.h"
#include "IssueDraft.h"
#include "IssueCreatePipeline.h"
#include "CancelToken.h"
#include "SerialTaskQueue.h" // ticketSaves_: UpdateTicket's ordered off-UI-thread cache writes
#include "StringSinkList.h"  // errorSinks_: registered on the UI thread, invoked from the automation worker
// JiraClient.h was transitively supplying TrackerConfig and the tracker
// role-interface types (connectivity probes, fetch summaries, and others) used by
// AppController.h and its ~105 includers. Include their real homes directly here:
// ConfigManager.h and the five ITracker role interfaces, which are all cpr-free.
// That removes the heavy cpr dependency JiraClient.h dragged into every includer,
// which is the whole point of build-quality finding 3.
#include "ConfigManager.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "ITrackerFieldCatalog.h"
// Fan-in Phase 2 (docs/plans/appcontroller-fan-in.md): ITrackerIssueMutations is forward-declared
// via ITrackerBackend.h (included above) — it pulls full <nlohmann/json.hpp> (inline json-constructing
// virtuals), so dropping its direct include here closes the second json door to the AppController.h
// includers. AppController.h names it only by-ref/ptr in out-of-line decls (ApplyFieldUpdate... +
// the mutations* members); the few TUs that call Mutations() include ITrackerIssueMutations.h directly.
#include "ITrackerIssueReader.h"

// Fan-in stabilization (docs/plans/appcontroller-fan-in.md, Phase 1): json_fwd, not
// json.hpp — AppController.h names nlohmann::json only by-reference in out-of-line
// method decls (no inline construction), so the forward-declaration header suffices
// and the heavy full json.hpp no longer rides the direct edge to the 114 includers.
#include <nlohmann/json_fwd.hpp>

class PluginHost;
// AiTypes.h is unconditional (POD header, no transitive includes beyond <atomic>/<memory>/etc.)
// so AppController.h consumers can use `AiContextBlock` without macro plumbing — the always-on
// stub methods take it by const-ref / return std::vector<AiContextBlock>.
#include "AiTypes.h"
#if defined(SMATCHET_WITH_AI)
// Fan-in Phase 4 (docs/plans/appcontroller-fan-in.md): forward-decl, not a full include. The
// `std::unique_ptr<AiAssistantController> aiAssistant_` member moved into the src-only
// AppController::Impl (AppControllerImpl.h includes the full type for its dtor); AppController.h only
// declares `AiAssistantController& GetAiAssistantController()` (out-of-line) + `HasAiAssistantController()`
// (by-reference / value-return), so the forward declaration suffices and AI-on includers stop
// pulling AiAssistantController.h transitively. (The old "complete type needed for the member dtor"
// rationale is stale — the member is no longer declared in this header.)
class AiAssistantController;
#endif

// TrackerConnectivityBannerForUi + TrackerIssueFetchPack moved to the leaf header
// Sync/SyncTypes.h so the Sync layer can name them without including AppController.h
// (core-include-dag Phase 3). They remain global-namespace, byte-identical.
#include "Sync/SyncTypes.h"
// The six offline-queue summary structs moved to Sync/OfflineQueueTypes.h (top-level)
// for the same reason; AppController re-exports them via using-aliases below so its
// ~113 includers keep seeing `AppController::DeadLetterRestoreSummary` etc.
#include "Sync/OfflineQueueTypes.h"
// Leaf pure header (STL-only): supplies smatchet::MembershipRemovalVerdict, named
// by-value in the membership-reconcile private method decls below (S1c-3, item 10).
#include "Sync/MembershipDiffPure.h"
// Leaf pure header: the cache-state vocabulary (LocalCacheState / CacheEnqueueBlock / LocalCacheStatus).
#include "Persistence/LocalCacheStatusPure.h"
// Leaf pure header (STL-only): supplies smatchet::PaneOwnedTicketIdStore, held BY VALUE as the
// per-pane owned-ticket-id member below, so it cannot be forward-declared.
#include "Sync/PaneOwnedTicketIdStore.h"
// Fan-in Phase 3 (docs/plans/appcontroller-fan-in.md): AppUpdateAsset/AppUpdateInfo (global),
// FieldEditResult, and TrackerConnectivityState (formerly nested) relocated to rank-0 leaf headers
// under Types/ so editing them no longer recompiles the ~115 AppController.h includers. The two
// formerly-nested types are re-exported via in-class `using`-aliases (below) so consumers keep
// naming `AppController::FieldEditResult` / `AppController::TrackerConnectivityState` unchanged.
#include "Types/AppUpdateTypes.h"
#include "Types/FieldEditTypes.h"
#include "Types/ConnectivityTypes.h"
#include "Types/AttachmentTypes.h"
#include "Types/CatalogFetchTypes.h"
#include "Types/HostCallbacks.h"

// Fan-in Phase 5 (docs/plans/appcontroller-fan-in-phase5-facets.md): narrow interface
// facets AppController implements so includer-clusters can depend on them instead of the
// full class. Rank-0 leaf headers (Interfaces/); see each header for its facet scope.
#include "Interfaces/IAppOfflineQueue.h"
#include "Interfaces/IAppPendingActions.h"
#include "Interfaces/IAppMeta.h"
#include "Interfaces/IAppAttachmentStaging.h"
#include "Interfaces/IAppAttachments.h"
#include "Interfaces/IAppScenarios.h"
#include "Interfaces/IAppUsers.h"
#include "Interfaces/IAppDebug.h"
#include "Interfaces/IAppAutomation.h"
#include "Interfaces/IAppTicketData.h"
#include "Interfaces/IAppTicketMutations.h"
#include "Interfaces/IAppTrackerLabels.h"
#include "Interfaces/IAppCommands.h"
#include "Interfaces/IAppScenarioHost.h"
#include "Interfaces/IAppSync.h"
#include "Interfaces/IAppFields.h"

class ITrackerBackendFactory;
class ILookupCache;
class ISyncCache;
namespace smatchet {
class IClipboardAttachmentSource;
class LeftViewHistoryService;
struct LeftViewCapture;
struct LeftViewRecord;
struct MembershipReconcilePlan;
} // namespace smatchet
struct ViewListingCompletion;
class LocalCacheManager; // fan-in Phase 1: fwd-decl (was a direct heavy include); `std::unique_ptr<LocalCacheManager>
                         // Cache` member is fine with the incomplete type since ~AppController is out-of-line. Defining
                         // TUs include LocalCacheManager.h directly.
class GridContextDepsAdapter;
class OfflineQueueService;
class PendingActionQueueService;
class TicketSyncService;
class EditMetaCacheService;
class FieldEditPipelineService;
struct FieldEditBatchRequest;
struct FieldEditCommitRequest;
struct FieldEditCommitOutcome;
struct UnsentFieldEdits;
class ConnectivityMonitorService;
class AttachmentAppUpdateService;
class IssueTransitionsCacheService;
class LuaAutomationHost;
class LuaScriptLibraryService;
class LabelListCacheService;
class ProjectComponentsCacheService;
struct TrackerActivityEntry;
struct TrackerActivityProgress;
struct LabelListLookup;
struct ProjectComponentsLookup;
namespace smatchet {
namespace cache_keys {
struct ShownLinearRows;
} // namespace cache_keys
} // namespace smatchet
struct TransitionsLookup;
struct TransitionsQuery;
namespace smatchet {
namespace sync {
class PaneRowRule;
class PendingCreateHold;
} // namespace sync
} // namespace smatchet

namespace smatchet {
namespace cmd {
class CommandRegistry;
}
} // namespace smatchet
namespace smatchet {
namespace cmd {
class ScenarioRunner;
}
} // namespace smatchet

class AppController : public IAppThreading,
                      public IAppOfflineQueue,
                      public IAppMeta,
                      public IAppAttachments,
                      public IAppScenarios,
                      public IAppUsers,
                      public IAppDebug,
                      public IAppAutomation,
                      public IAppTicketData,
                      public IAppTrackerLabels,
                      public IAppTicketMutations,
                      public IAppCommands,
                      public IAppScenarioHost,
                      public IAppSync,
                      public IAppFields,
                      public IAppPendingActions,
                      public IAppAttachmentStaging {
    /// `GridContextDepsAdapter` implements `IOfflineQueueDeps` + `ITicketSyncDeps` against
    /// this AppController + one `GridLiveContext` and forwards every method either to the
    /// per-context state (`Backend`, `ActiveTickets*`) or to AppController-shared state
    /// (`Cache`, `AvailableFields`, the connectivity probe state, etc.). The previous
    /// `friend class OfflineQueueService;` + `friend class TicketSyncService;` declarations
    /// were replaced by this single friend during the item 11 / 12 Phase 2 extraction —
    /// the services now hold an `IOfflineQueueDeps& / ITicketSyncDeps&` reference and never
    /// touch AppController internals directly. Tests substitute `FakeOfflineQueueDeps` /
    /// `FakeTicketSyncDeps` so they can exercise the services without an AppController.
    friend class GridContextDepsAdapter;

  public:
    /// Creates the default (kDefaultPaneId) GridLiveContext so `focusedContext()` is valid
    /// from construction onward (multi-grid Slice 1, ADR-0018).
    AppController();
    ~AppController() override;

    /// Sol-free accessor to the Lua binding host (AppController::Impl implements ILuaBindingHost).
    /// Returns nullptr in the no-Lua build. Pointer return keeps sol2 out of this header — see
    /// hardening #19c. McpPlugin reads tool metadata through `GetLuaBindingHost()->GetLuaMcpTools()`.
    ILuaBindingHost* GetLuaBindingHost();

    // pImpl forward-decl made PUBLIC (#19c): the lifted Lua-binding glue free functions in
    // AppController_LuaBindings.cpp resolve `__smatchet_app_ui` to `AppController::Impl*`, so the
    // *name* must be reachable from outside the class. The full definition stays src-only
    // (AppControllerImpl.h); `impl_` itself remains a private member below.
    struct Impl;

    using FieldEditResult = ::FieldEditResult; // moved to Types/FieldEditTypes.h (fan-in Phase 3)

    /// Inject a custom tracker-backend factory. Must be called BEFORE `Initialize` to take
    /// effect on the first backend instantiation. Tests / Unreal-host embeddings use this
    /// to substitute a mock or alternative-transport client; the default standalone build
    /// leaves it null and `Initialize` lazily wires `DefaultTrackerBackendFactory`.
    void SetBackendFactory(std::unique_ptr<ITrackerBackendFactory> factory);

    /// Probe reachability/auth for `probeCfg` with a THROWAWAY backend built from it —
    /// the Preferences "Test connection" seam (P2-M12). Does not touch the live backend
    /// or the saved config. Blocking network I/O: dispatch on a worker via
    /// LaunchBackgroundTask. Requires Initialize() (backendFactory_ wired).
    TrackerReachabilityProbeResult ProbeTrackerCredentials(const TrackerConfig& probeCfg);

    void Initialize(const std::string& dbPath, const std::string& backendType);
    /// Initialize at the configured log level: applies `cfg.LogMinLevel` (log_min_level / SMATCHET_LOG_LEVEL, Info
    /// when unparseable) to the Logger first, so Initialize's own startup lines are written when that level asks for
    /// them (at Trace, the `cache.open:` path plan and the startup open). The standalone bootstrap's entry; a host
    /// that sets its level elsewhere calls Initialize directly.
    void InitializeAtConfiguredLogLevel(const TrackerConfig& cfg, const std::string& dbPath,
                                        const std::string& backendType);

  private:
    // Initialize() phase helpers (decompose-top-20-monoliths). Each is a private
    // bootstrap step invoked in strict order by Initialize(); ordering, error
    // handling, and early-returns are identical to the former monolith. They are
    // not re-entrant and assume single-threaded call from the UI thread before any
    // worker is spawned.

    /// Phase 1 — record the UI thread, start the config-save / chat-persist workers,
    /// open the LocalCacheManager, construct the deps adapter + offline-queue +
    /// ticket-sync + Lua host, drain buffered log sinks, and run the one-time
    /// legacy-pending offline cleanup.
    void InitConfig(const std::string& dbPath, const std::string& backendType);
    /// Resolves `dbPath` to the cache's absolute location (`localCacheDbPath_`) and the older locations to import from.
    void PlanLocalCacheLocation_(const std::string& dbPath);
    /// Eagerly construct the deps adapter + the owned single-responsibility services
    /// (connectivity / editmeta / offline-queue / field-edit / per-context ticket-sync) so every
    /// delegator + adapter override has a live target from the first frame tick. Called once from
    /// InitConfig; idempotent (`if (!x)` guards). Extracted from InitConfig (god-object
    /// decomposition) to keep that method under the function-size cap.
    void WireCoreServices();

    /// Phase 2 — load TrackerConfig, resolve the tracker backend factory (honouring
    /// the SMATCHET_TEST_*_BACKEND_FIXTURE env hooks), instantiate the backend, and
    /// run the one-time legacy-project / legacy-Plane-view sweeps. Publishes the
    /// resolved config into `cfgOut` and returns the active tracker type string.
    std::string InitBackends(TrackerConfig& cfgOut);

    /// InitBackends helper — install a fixture-backed GitHub backend factory when
    /// SMATCHET_TEST_GITHUB_BACKEND_FIXTURE is set and the active tracker is GitHub.
    /// No-op (leaving backendFactory_ untouched) otherwise.
    void MaybeInstallGitHubFixtureFactory(const std::string& activeTracker);

    /// The one-time cache migrations (tickets_v2 copy, queue key stamp, site-key re-key), run on the startup open
    /// worker before the cache is published, so before the first ticket read or replay tick. Each is transactional: a
    /// failure is logged and retried at the next start. Static: it touches only `cache`.
    static void RunOneTimeCacheMigrations_(LocalCacheManager& cache, const std::string& resolvedCacheKey,
                                           const std::vector<std::pair<std::string, std::string>>& rekeys);

    /// Phase 3 — resolve the Lua scripts directory, probe script files, refresh
    /// local data, and restore the field catalog from a local snapshot when present.
    void InitFieldCatalog(const TrackerConfig& cfg, const std::string& activeTrackerType);

    /// When the catalog snapshot restored at startup was saved from a live fetch (epoch seconds; 0 = none or
    /// unknown) and the project scope ("" = unscoped fallback) it was restored under. Written by
    /// PollStartupCatalogRestore when the restore lands (UI thread); read by the grid's startup-skip decision,
    /// which waits for IsStartupCatalogRestorePending() to clear first.
    std::atomic<std::int64_t> startupCatalogSavedUnix_{0};
    std::string startupCatalogProjectKey_;

    /// What the startup restore of the saved field catalog read on its worker.
    struct StartupCatalogRestore {
        bool Loaded = false;
        std::string Error;
        std::vector<TrackerField> Fields;
        std::vector<TrackerComponent> Components;
        std::vector<TrackerIssueTypeCreateMeta> IssueTypeMeta;
        std::int64_t SavedUnix = 0;
        std::string ProjectKey; ///< the scope it restores under ("" = the unscoped fallback)
    };
    /// The pane and settings the startup restore was launched for, latched on the UI thread.
    struct StartupCatalogRestoreLatch {
        GridLiveContext* Ctx = nullptr;
        std::uint64_t Generation = 0;
        /// The pane's cache namespace key at launch. A same-kind site switch keeps the generation but moves the key,
        /// so the apply checks both (PaneLatchHolds), the same as the error-path restore.
        std::string CacheKey;
        std::string TrackerType;
        std::int64_t RefreshTtlSec = 0;
    };
    /// InitFieldCatalog helper (UI thread): read the saved catalog on a worker (single-slot async load,
    /// AsyncLoadGatePure.h). The view's project is resolved from the saved views file on that worker too.
    void LaunchStartupCatalogRestore_(const TrackerConfig& cfg, const std::string& activeTrackerType);
    /// The worker body: resolve the active view's project, then read the first snapshot that exists.
    static StartupCatalogRestore ReadStartupCatalogRestore_(const std::shared_ptr<ITrackerBackend>& backend,
                                                            const TrackerConfig& cfg,
                                                            const std::string& activeTrackerType);
    /// UI thread: install a finished restore into the pane it was launched for.
    void ApplyStartupCatalogRestore_(StartupCatalogRestore restore);
    std::future<StartupCatalogRestore> startupCatalogRestoreSlot_;
    bool startupCatalogRestoreInFlight_ = false; ///< UI thread only; the slot's latch (see LaunchIntoSlot)
    StartupCatalogRestoreLatch startupCatalogRestoreLatch_;

    /// InitFieldCatalog helper — apply a loaded field-catalog snapshot to the catalog `cat` and publish the
    /// offline warning. UI thread. False, changing nothing, when `cat` already holds a catalog (a live fetch that
    /// landed first wins).
    bool ApplyStartupFieldCatalogSnapshot(GridContextFieldCatalog& cat, std::vector<TrackerField> snapFields,
                                          std::vector<TrackerComponent> snapComponents,
                                          std::vector<TrackerIssueTypeCreateMeta> snapIssueTypeMeta,
                                          const std::string& activeTrackerType, const std::string& projectKey,
                                          bool snapshotFresh);

    /// Phase 4 — initialise Lua, start the merge-watch notify endpoint, run the Lua
    /// setup script + automation worker, and warm the Jira issue-type edit-meta.
    void InitPlugins(const std::string& activeTrackerType);

    /// Phase 5 — construct the scenario runner + command registry, run the one-time
    /// views-without-project-scope audit, seed the callstack-field hint, and (in AI
    /// builds) construct the assistant controller.
    void InitCommands();

  public:
    /// True iff the calling thread is the one that called `Initialize` (the UI thread).
    /// Used by Command handlers to decide whether to mutate UI state inline (safe) or post
    /// the mutation to `mainThreadDispatcher` (required when called from an MCP / Lua worker).
    /// Recorded once in `Initialize`; reads are atomic loads — safe from any thread.
    bool IsOnUiThread() const override;

    /// IMainThreadPoster. False only while the one-shot in-process CLI dispatches a command
    /// (`SetNoFrameLoop(true)`, Source/Standalone/CliCommandRunner.cpp): nothing drains `mainThreadDispatcher` then,
    /// so a command that waits for UI-thread work pumps it with `DrainMainThreadOnce`.
    bool HasFrameLoop() const override { return !noFrameLoop_.load(); }
    /// IMainThreadPoster. Runs the queued UI-thread tasks once (the dispatcher's own per-call time budget applies).
    void DrainMainThreadOnce() override;
    /// IMainThreadPoster. False once the host has called BeginClosing (or `mainThreadDispatcher.BeginShutdown()`).
    bool AcceptsPosts() const override { return !mainThreadDispatcher.HasBegunShutdown(); }
    /// Marks the application as running without a frame loop; see `HasFrameLoop`. Set on the UI thread, read anywhere.
    void SetNoFrameLoop(bool noFrameLoop) { noFrameLoop_.store(noFrameLoop); }

    /// IMainThreadPoster — post `fn` to the UI thread by delegating to
    /// `mainThreadDispatcher`. Lets command helpers marshal onto the UI thread
    /// through the interface without depending on AppController (core-include-dag
    /// Phase 2 — severs the Commands -> AppController include back-edge).
    void PostToMainThread(std::function<void()> fn) override;
    /// IMainThreadPoster. Same, for a task that must not be lost: an overflow of droppable posts never evicts it.
    void PostCompletionToMainThread(std::function<void()> fn) override;

    /// Unified Command System registry. See docs/plans/shipped/command-system-plan.md.
    /// Lifetime: created in `Initialize`; the same instance feeds the CLI, the
    /// MCP plugin's tools/list + tools/call, the Lua `commands.invoke` binding,
    /// and the in-app Ctrl+Shift+P palette.
    smatchet::cmd::CommandRegistry& Commands() override;
    const smatchet::cmd::CommandRegistry& Commands() const override;

    /// Scenario runner — feeds from scenario.run / scenario.cancel / scenario.list.
    /// Tick is driven per-frame by SmatchetUI::Draw.
    smatchet::cmd::ScenarioRunner& Scenarios() override;
    const smatchet::cmd::ScenarioRunner& Scenarios() const override;

    /** Path passed to `Initialize` (may be relative to the process working directory). */
    const std::string& GetLocalCacheDbPath() const { return localCacheDbPath_; }
    /** Absolute path for display; falls back to the raw path if resolution fails. */
    std::string GetResolvedLocalCacheDbPath() const override;
    /**
     * UI thread: starts the cache recreate on a worker behind the "recreating" gate (see IAppSync). The worker
     * joins every pane's cancelled sync and the background tasks, closes SQLite, deletes the cache file (and WAL
     * sidecars) and opens a new empty database; the completion, on the UI thread, resets the streaming sync state,
     * refreshes the queue views and the focused pane, then calls `onDone`. On success, `onDone` should call
     * `SyncWithBackend` to refill from the tracker. The UI thread never joins a pane worker.
     */
    VoidResult
    StartRecreateLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) override;
    VoidResult
    StartRepairLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) override;
    bool IsLocalCacheRecreating() const override { return cacheRecreating_.load(); }
    /// True from `Initialize` (or a retry) until the cache open has finished and been published. Any thread.
    bool IsLocalCacheOpening() const;
    /// Counts the opens that have been published (startup, and every Retry): 0 until the first. Any thread. A panel
    /// that read the cache once compares it with the value it last saw to notice a later open.
    unsigned LocalCacheOpenGeneration() const { return localCacheOpenGeneration_.load(std::memory_order_acquire); }
    /// UI thread: waits up to `timeout` for the open to finish, running the main-thread completions meanwhile (the
    /// one-shot CLI has no frame loop to do that). True once the cache is open (ready or session-only).
    bool WaitForLocalCacheOpen(std::chrono::milliseconds timeout);
    /// UI thread: tries the durable file again after a session-only start (the Preferences "Retry"). The open runs on
    /// a worker behind the same gate as the first one; on success a full sync follows. Err when it cannot start.
    VoidResult StartReopenLocalCache() override;
    VoidResult StartTakeOverOlderQueues() override;
    bool IsTakingOverOlderQueues() const override { return takingOverOlderQueues_; }
    /// TEST SEAM (headless AppController tests): the startup open for `dbPath` and cache key `cacheKey`, as
    /// `InitBackends` launches it, without a full `Initialize`. Raises the gate and sets the state to Opening. No
    /// production caller.
    void StartStartupCacheOpenForTest(const std::string& dbPath, const std::string& cacheKey,
                                      const std::vector<std::string>& legacyCandidates = std::vector<std::string>());
    /// TEST SEAM (headless AppController tests, bucket-E): publishes `status` as the cache's status; `notify` arms the
    /// one-shot startup notice for it. No production caller.
    void SetLocalCacheStatusForTest(const smatchet::persistence::LocalCacheStatus& status, bool notify = false) {
        SetLocalCacheStatus_(status, notify);
    }
    /// TEST SEAM: while set, each repair's first open throws right after the damaged file was moved aside, to exercise
    /// the retry that carries the queues over from the moved copy (the retry itself is unaffected). No production
    /// caller.
    void SetRepairFailAfterQuarantineForTest(bool fail) { repairFailAfterQuarantineForTest_ = fail; }
    /// TEST SEAM (headless AppController tests): the next `TickAllContexts` checks the cache retention sweep at once
    /// instead of after the startup delay. No production caller.
    void MakeCacheRetentionCheckDueForTest() { nextRetentionCheckAt_ = std::chrono::steady_clock::now(); }
    bool CacheRetentionSweepRunningForTest() const { return retentionSweepRunning_.load(); }
    void DropGoneIssueRowForTest(const std::string& backendKey, const std::string& issueKey) {
        dropGoneIssueRow_(backendKey, issueKey);
    }
    /// The next `count` cache-gate thread starts (the open or recreate worker, the parked-gate joiner) throw
    /// std::system_error as an exhausted thread pool would. UI thread.
    void FailCacheGateThreadStartsForTest(int count) { failCacheGateThreadStartsForTest_ = count; }
    /// True while a gate whose worker could not start waits for its sync threads to be joined.
    bool IsCacheGateParkedForTest() const { return parkedCacheGate_ != nullptr; }
    /// Before `Initialize`: false stops the one-time copy of a cache file left at an older location (an explicit
    /// `SMATCHET_USER_DATA` directory is a sandbox, not a place to adopt the user's real cache from).
    void SetLegacyCacheImportEnabled(bool enabled) { legacyCacheImportEnabled_ = enabled; }
    /// Why a durable offline enqueue is refused right now (`None` = allowed). Any thread; lock-free.
    smatchet::persistence::CacheEnqueueBlock LocalCacheEnqueueBlock() const;
    smatchet::persistence::LocalCacheStatus GetLocalCacheStatus() const override;
    /// One-shot startup notice for the user about the cache (a session-only run, a rebuild); "" when there is none, and
    /// after it has been taken. UI thread.
    std::string TakeLocalCacheStartupNotice();
    /// One-shot notice that a write on the open cache reported corruption and a repair is on offer (Preferences >
    /// General); "" when there is none, or once the same cache object has been reported. UI thread, no SQLite.
    std::string TakeLocalCacheRepairNotice();

    /// Bucket-E (ImGui Test Engine) opt-in: ensure a live LocalCacheManager + the
    /// owned offline-queue service exist so test scenarios that exercise the
    /// offline-queue UI (e.g. DataDependentWindowsSmoke case 8) can drive a real
    /// `QueueCreateOffline` write instead of falling back to the empty-guard path.
    /// Opens a throwaway in-memory SQLite cache only when `Cache` is currently unset
    /// (a normal boot already has a live file-backed cache, in which case this is a
    /// no-op beyond ensuring `WireCoreServices()` ran). UI-thread only; intended to
    /// be called from UiTestScenario::OnStart under the
    /// SMATCHET_UITEST_WITH_LOCAL_CACHE=1 env opt-in. Returns true if a live cache is
    /// present on return.
    bool EnsureLocalCacheForUiTest();

    /// TEST SEAM (headless AppController tests): opens a file-backed cache at `dbPath` and records it as the local
    /// cache database path, so `StartRecreateLocalCacheDatabase` has a real file to withdraw, wipe and reopen without
    /// a full `Initialize`. No production caller.
    bool OpenLocalCacheFileForTest(const std::string& dbPath);
    /// TEST SEAM (headless AppController tests): runs the cache path planner Initialize runs, without the rest of
    /// Initialize. No production caller.
    void PlanLocalCacheLocationForTest(const std::string& dbPath) { PlanLocalCacheLocation_(dbPath); }
    /// TEST SEAM (headless AppController tests): counts every time a pane's roster is brought up to date from the
    /// local cache (each time `RefreshLocalDataCheckedImpl_` reaches its read, and each time `ApplySavedRowToPane_`
    /// starts) into `counter`, which the test keeps past `~AppController` to see what the shutdown flush did. Set once
    /// before any worker runs. No production caller.
    void SetLocalDataRefreshCounterForTest(std::shared_ptr<std::atomic<std::uint32_t>> counter);
    /// TEST SEAM (UI tests): marks the queued field edit `id` as suspended on a conflict carrying `contextJson`,
    /// the state the replay's conflict gate writes, then asks for the queue view to be reread (on a worker, so
    /// the caller waits for `GetOfflineQueueSnapshot` to show it). Writes state only: no conflict logic runs.
    /// Returns false without a live cache or queue. No production caller.
    bool MarkFieldEditConflictForTest(std::int64_t id, const std::string& contextJson);
    /// TEST SEAM (headless AppController tests): runs the pane sync kick's catalog step for pane `paneId`, whose
    /// backend is already in place, as if the kick had resolved a view whose query is `ownViewQuery`: the project
    /// derivation, the off-thread fetch or saved-snapshot fallback, and the apply all run as in production. The
    /// caller pumps `mainThreadDispatcher` for the apply. No production caller.
    void KickPaneCatalogFetchForTest(const std::string& paneId, const TrackerConfig& cfg,
                                     const std::string& ownViewQuery);
    /// TEST SEAM (headless AppController tests): starts the startup restore of the saved field catalog for the
    /// focused pane exactly as InitFieldCatalog does (the latch, then the snapshot read on a worker), without the
    /// rest of Initialize. The caller calls PollStartupCatalogRestore until IsStartupCatalogRestorePending clears,
    /// which runs the production install. No production caller.
    void LaunchStartupCatalogRestoreForTest(const TrackerConfig& cfg, const std::string& activeTrackerType) {
        LaunchStartupCatalogRestore_(cfg, activeTrackerType);
    }
    /// TEST SEAM: how long a cache recreate waits for other owners of the old cache to let go, and for its close to
    /// finish, before it gives up without deleting anything (default 5 s). Set before StartRecreateLocalCacheDatabase.
    void SetCacheRecreateHolderWaitForTest(std::chrono::milliseconds wait) {
        cacheRecreateHolderWaitMs_.store(static_cast<long long>(wait.count()));
    }
    /// TEST SEAMS (headless AppController tests, cache-hardening RP-4): the owned id set operations the sync, save,
    /// purge and retirement paths call, the one-shot restore run on the calling thread, and a wait for the persist
    /// drain. No production caller.
    bool TryGetPaneOwnedTicketIdsForTest(const std::string& backendKey, const std::string& paneId,
                                         std::vector<std::string>& outIds) const {
        return TryGetPaneOwnedTicketIds(backendKey, paneId, outIds);
    }
    void SetPaneOwnedTicketIdsForTest(const std::string& backendKey, const std::string& paneId,
                                      const std::vector<std::string>& ids) {
        SetPaneOwnedTicketIds(backendKey, paneId, ids);
    }
    bool AddPaneOwnedTicketIdForTest(const std::string& backendKey, const std::string& paneId, const std::string& id) {
        return AddPaneOwnedTicketId(backendKey, paneId, id);
    }
    void DropPaneOwnedTicketIdsForTest(const std::string& backendKey, const std::string& paneId,
                                       const std::vector<std::string>& ids) {
        DropPaneOwnedTicketIds(backendKey, paneId, ids);
    }
    void ForgetPaneOwnedTicketIdsForTest(const std::string& paneId) { ForgetPaneOwnedTicketIds(paneId); }
    void RestorePaneOwnedIdsForTest() { EnsurePaneOwnedIdsRestored_(); }
    void MarkAllPaneOwnedDirtyForTest() { MarkAllPaneOwnedDirty_(); }
    bool PaneOwnedIdsKnownForTest() const { return PaneOwnedIdsKnown_(); }
    bool FlushPaneOwnedPersistForTest(std::chrono::milliseconds timeout) { return paneOwnedPersist_.Flush(timeout); }
    /// TEST SEAM (UI tests): a mark, and whether ticket `id` of the focused pane was edited by the user after it. UI
    /// thread. No production caller.
    std::uint64_t MarkUserEditsForTest();
    bool UserEditedSinceForTest(const std::string& id, std::uint64_t mark);
    /// TEST SEAM (headless AppController tests): queues `task` among the ticket saves, e.g. to hold back the ones
    /// behind it. No production caller.
    void QueueAmongTicketSavesForTest(std::function<void()> task) { (void)ticketSaves_.Post(std::move(task)); }
    /// TEST SEAM (headless AppController tests): the ticket saves not finished yet, the running one included.
    std::size_t PendingTicketSavesForTest() const { return ticketSaves_.PendingCount(); }
    /// TEST SEAM (headless AppController tests): waits for the queued ticket saves. No production caller.
    bool FlushTicketSavesForTest(std::chrono::milliseconds timeout) { return ticketSaves_.Flush(timeout); }
    /// Whether LaunchPaneOwnedRestore_ still has a restore in flight (tests wait for it to finish).
    bool PaneOwnedRestoreInFlightForTest() const { return paneOwnedRestoreLaunched_.load(); }
    /// Runs on the drain worker for each pane, after the drain copied the pane's state and before it takes the dirty
    /// lock: a test changes the store there to land a change between the two. Set only while no drain is queued.
    void SetPaneOwnedDrainAfterSnapshotHookForTest(std::function<void(const std::string& paneId)> hook) {
        paneOwnedDrainAfterSnapshotForTest_ = std::move(hook);
    }
    /// Counts the restores LaunchPaneOwnedRestore_ starts on a worker (null outside tests). Set before any launch.
    void SetPaneOwnedRestoreLaunchCounterForTest(std::shared_ptr<std::atomic<std::uint32_t>> counter) {
        paneOwnedRestoreLaunchCounterForTest_ = std::move(counter);
    }
    /// Runs on EnsurePaneLiveSyncStarted's worker with the rows its cache seed read for the pane, before they are
    /// posted to the UI thread. Set before the kick.
    void SetPaneSeedReadHookForTest(
        std::function<void(const std::string& paneId, const std::vector<CachedTicket>& seed)> hook) {
        paneSeedReadForTest_ = std::move(hook);
    }
    /// Runs on the worker that reads a pane's saved rows after a change of site or account, once per read, before the
    /// rows land. Set before the change.
    void SetPaneRereadHookForTest(std::function<void(const std::string& paneId)> hook) {
        paneRereadForTest_ = std::move(hook);
    }
    /// Runs on the UI thread when a pane sync kick's main-thread apply starts, before it decides whether the kick still
    /// applies; the apply has finished once the dispatcher drain that ran it returns. Set before the kick.
    void SetPaneKickApplyHookForTest(std::function<void(const std::string& paneId)> hook) {
        paneKickApplyForTest_ = std::move(hook);
    }

#if defined(SMATCHET_WITH_AI)
    /// Phase 3 of ai-chat-claude-desktop-parity. Thin pass-through to
    /// `LocalCacheManager::LoadChatMessages` so the AI panel's UI-side hydration path
    /// can pull persisted chat without needing direct access to the private `Cache`
    /// member. Output vectors are parallel — `outIds[i]` is the SQLite row id for
    /// `outMessages[i]`. Clears both vectors and returns false when the read failed or `Cache` is unset.
    bool LoadAiChatMessages(std::size_t cap, std::vector<AiMessage>& outMessages,
                            std::vector<std::int64_t>& outIds) const;
#endif

    /// Worker-to-UI-thread deferred task queue (BACKLOG_CODE_REVIEW.md §6.1). Post lambdas here from any
    /// thread; SmatchetUI::Draw drains them at the top of each frame. Use instead of ad-hoc atomics.
    MainThreadDispatcher mainThreadDispatcher;

    /// Phase 4b of docs/plans/shipped/smatchet-merge-watcher.md — localhost HTTP receiver for
    /// the merge-watcher daemon's in-app toast notifications. Off (null, no port open) unless the
    /// user opts in with SMATCHET_MERGE_WATCH_NOTIFY=1; then bound 127.0.0.1:7679;
    /// HTTP runs on cpp-httplib worker thread; toast appends post via
    /// mainThreadDispatcher. Started in Initialize(); stopped at the top of
    /// ~AppController BEFORE the dispatcher's BeginShutdown so in-flight POST
    /// callbacks observe a live dispatcher. Best-effort — bind failure logs WARN +
    /// continues (daemon falls back to Windows native toast).
    /// Full SmatchetMergeWatchNotifyServer header included below (not forward-
    /// declared) so unique_ptr's destructor instantiation sees the complete
    /// type in every TU that includes AppController.h (some consumers stack-
    /// allocate or unique_ptr<AppController>).
    std::unique_ptr<SmatchetMergeWatchNotifyServer> mergeWatchNotifyServer_;

    /** Call from plugins in OnEarlyInit only (before Initialize completes InitLua). */
    void AddAutomationLogSink(std::function<void(const std::string&)> sink) override;
    /** Drop all automation log AND error sinks, waiting for any still running on another thread. Call
     *  before destroying plugins to avoid dangling `[this]` captures. */
    void ClearAutomationLogSinks();

    /// Register a sink that receives Lua error messages (automation runner + setup script
    /// failures). Called with a clean message string — no `[LUA]` / `[ERROR]` prefix; sink
    /// is responsible for presentation. Safe to call from any thread (the background
    /// automation worker may invoke it); sinks themselves are expected to be UI-thread-safe
    /// (e.g. via mainThreadDispatcher). Call from OnEarlyInit only.
    void AddAutomationErrorSink(std::function<void(const std::string&)> sink) override;

    /// Atomically reads and clears the "open Scripting window" request that the background
    /// automation worker sets on a Lua error. UI-thread: call once per frame in OnDraw.
    /// Returns true if the plugin should bring the Scripting window to the foreground.
    bool ConsumeScriptingWindowRequest() override;

    /// The history of issues that left a view. Null only before Initialize.
    smatchet::LeftViewHistoryService* LeftViewHistory() override { return leftViewHistory_.get(); }

    /**
     * Optional host callback for launching URLs.
     * Use this when embedding in Unreal (avoids OS-level `system("start")` calls).
     */
    void SetOpenUrlHandler(std::function<void(const std::string&)> handler);

    /** Opens a URL using the handler if set; otherwise falls back to default browser. */
    void OpenUrl(const std::string& url) const override;

    /** The same; true when the launch was started or the URL was handed to the handler. A worker needs the answer:
     *  the "Link not opened" toast is shown only for a call on the UI thread. */
    bool TryOpenUrl(const std::string& url) const;

    /**
     * Optional host callback to hide the embedded overlay (e.g. Unreal plugin toggles Slate visibility).
     * Set by SmatchetImGuiHost; no-op when unset (standalone / tests).
     */
    void SetCloseEmbeddedUiHandler(std::function<void()> handler);
    void CloseEmbeddedUi();
    void SetRequestAppQuitHandler(std::function<void()> handler);
    void RequestAppQuit() const override;

    /** Standalone / embedded host: set so Preferences can start or stop MCP without app restart. */
    void SetRuntimePluginHost(PluginHost* host);
    PluginHost* RuntimePluginHost() const { return runtimePluginHost_; }

#if defined(SMATCHET_WITH_MCP)
    /** Bounded ring buffer of MCP-related actions (thread-safe). */
    void AppendMcpActivity(const std::string& line);
    std::vector<std::string> CopyMcpActivityLog() const override;
    /** MCP HTTP server: any routed request after auth gate (worker threads). */
    void NotifyMcpClientHttpActivity();
    /** @return false if no client request has been recorded yet this process. */
    bool TryGetMcpLastClientHttpActivity(std::chrono::steady_clock::time_point* out) const override;
    /** Increments once per MCP HTTP request after the auth pre-hook (distinct from activity-log lines). */
    std::uint64_t GetMcpHttpTrafficEpoch() const;
#endif

#if defined(SMATCHET_WITH_AI)
    /// Smatchet Assistant — Phase B. Owns the worker thread, conversation history, and the
    /// per-turn cancel atom. Constructed in `Initialize`; destroyed at the *top* of
    /// `~AppController` before any other join so its worker observes a live
    /// `mainThreadDispatcher` while in-flight callbacks drain.
    AiAssistantController& GetAiAssistantController();
    /// Phase B safety probe — false during early init before the controller is wired.
    /// Out-of-line (pImpl #19b): `aiAssistant_` now lives in the src-only AppController::Impl.
    bool HasAiAssistantController() const;
#endif

    /// Always-on no-op stubs (gated only on the implementation side via SMATCHET_WITH_AI).
    /// Phase E Lua glue calls these unconditionally; the OFF build silently no-ops so the
    /// Lua binder TU does not need a parallel SMATCHET_WITH_AI gate. Phase B: delegate to
    /// `aiAssistant_` when present; Phase C extends with real context-block plumbing.
    void AddAiContext(const AiContextBlock& block);
    void ClearAiContext();
    std::vector<AiContextBlock> GetAiContext() const;
    /// Equivalent to `aiAssistant_->Submit(prompt, {})` plus a UiDrawSession turn-gen bump.
    /// UI-thread only.
    void PromptAi(const std::string& prompt);

    /**
     * Optional host callback for showing tracker attachments inside Unreal.
     * If set, Smatchet will download the attachment bytes and save them to a local temp file,
     * then call this handler with the file path.
     */
    // Fan-in Phase 3b (docs/plans/appcontroller-fan-in.md): AttachmentDescriptor + the host-callback
    // aliases moved to Types/AttachmentTypes.h; re-exported in-class so consumers keep naming
    // AppController::AttachmentDescriptor / AppController::Attachment*Handler unchanged.
    using AttachmentViewerHandler = ::AttachmentViewerHandler;
    void SetAttachmentViewerHandler(AttachmentViewerHandler handler);
    using AttachmentPreviewHandler = ::AttachmentPreviewHandler;
    void SetAttachmentPreviewHandler(AttachmentPreviewHandler handler);
    using AttachmentDescriptor = ::AttachmentDescriptor;
    using AttachmentCollectionHandler = ::AttachmentCollectionHandler;
    void SetAttachmentCollectionHandler(AttachmentCollectionHandler handler);
    void ShowAttachmentCollection(const std::vector<AttachmentDescriptor>& attachments);

    /**
     * Optional host hook for native multi-file open (new-issue attachments, etc.).
     * Invoked on the UI thread; implementation may block (e.g. Win32 IFileDialog).
     * If unset, RequestOpenFilePaths completes with an empty vector.
     */
    using OpenFilePathsHandler = ::OpenFilePathsHandler; // moved to Types/AttachmentTypes.h (fan-in Phase 3b)
    void SetOpenFilePathsHandler(OpenFilePathsHandler handler);
    void RequestOpenFilePaths(bool allowMultiple, const std::string& initialDirectoryUtf8,
                              std::function<void(std::vector<std::string>)> onComplete) const;

    /**
     * Open an attachment (image/pdf/etc) without requiring Basic Auth headers in the browser.
     * - If AttachmentViewerHandler is set: downloads to a temp file and calls the handler.
     * - Otherwise, for image mime types: downloads and offers in-app preview handler.
     * - If no host/in-app handler path is available: falls back to OpenUrl(url).
     */
    AttachmentOpenOutcome OpenAttachment(const std::string& url, const std::string& filename,
                                         const std::string& mimeType) override;
    /** Forwarder to AttachmentAppUpdateService::OpenAttachmentInSystemViewer; see that
     *  header for the outcome contract. Blocking network I/O. */
    // SMATCHET_DEVIATION(rule=duplication; reason=forwarder mirrors service header; owner=ui; revisit=2027-04-15)
    bool OpenAttachmentInSystemViewer(const std::string& url, const std::string& filename, const std::string& mimeType,
                                      std::string* outError = nullptr, bool* outFellBackToUrl = nullptr,
                                      std::string* outRevealMessage = nullptr);
    bool DownloadAttachmentForPreview(const std::string& url, const std::string& filename, const std::string& mimeType,
                                      std::string* outError) override; // default (=nullptr) lives on IAppAttachments

    // ---- IAppAttachmentStaging (AppController_Attachments.cpp): tickets over the staging store ----
    std::uint64_t StageFilesAsync(const std::vector<std::string>& sourcePathsUtf8,
                                  smatchet::staging::StageOrigin origin) override;
    std::uint64_t StageClipboardAsync() override;
    bool PollStaged(std::uint64_t ticket, std::vector<StagedAttachmentEvent>& out) override;
    std::uint64_t ResolveStagedAsync(const std::vector<std::string>& stagedIds) override;
    void DiscardStaged(const std::vector<std::string>& stagedIds) override;
    smatchet::ClipboardAttachmentProbe ProbeClipboard() const override;
    bool FocusedBackendSupportsAttachments() const override;
    /// Tests: read the clipboard through `source` instead of the platform's.
    void SetClipboardAttachmentSourceForTests(std::unique_ptr<smatchet::IClipboardAttachmentSource> source);
    /// Tests: each staged-file check (ResolveStagedAsync) waits on its worker until `gate` is ready. Pass a
    /// default-constructed future to stop holding; the gate must open before the app closes.
    void HoldStagedResolveForTests(std::shared_future<void> gate);
    std::string GetAppVersion() const override;
    std::string GetGitHubReleaseRepo() const override;
    AppUpdateInfo CheckForAppUpdate(bool includePrerelease) const override; // default (=false) lives on IAppMeta
    /// Downloads + launches the installer. Blocking — callers must dispatch this on a worker
    /// thread via `LaunchBackgroundTask`. The optional `cancelFlag` is polled inside the cpr
    /// write callback; when set to `true` the download aborts cleanly and the partial file is
    /// removed. On cancel returns `VoidResult::Err("Download cancelled.")`; `VoidOk()` on launch.
    VoidResult DownloadAndLaunchInstallerUpdate(const std::string& downloadUrl, const std::string& assetName,
                                                std::shared_ptr<std::atomic<bool>> cancelFlag = {}) const;

    /// Opens the libraries + registers the binding surface on the member `lua` state.
    /// InitLuaCore / InitLuaUi / PrepareFreshLuaState / ReplayActiveSetupScripts moved onto
    /// AppController::Impl (hardening #19c) — they are sol-typed and no longer visible here.
    void InitLua();

    /// Resolve a script basename against the configured scripts directory. Rejects traversal /
    /// absolute / drive-qualified names, and fails closed (empty) when no scripts directory is
    /// configured — there is deliberately no cwd-relative fallback (an untrusted working
    /// directory's .lua files must never resolve for execution).
    std::string ResolveLuaScriptPath(const std::string& filename) const;
    /** Basenames of `*.lua` files in the configured scripts directory (non-recursive; empty when
     * no scripts directory is configured — no cwd-relative fallback). */
    std::vector<std::string> ListLuaScriptFiles() const;
    /// True once a scripts root is known, i.e. `ResolveLuaScriptPath` will produce a path rather
    /// than fail closed. Pure string work and silent, so a caller that ran before the root was
    /// configured (plugin `OnEarlyInit`, #2144) can poll it without logging a warning per frame.
    bool HasLuaScriptsDirectory() const;

    // --- First-run Lua script consent gate ---------------------------------------------------
    // A Scripts/*.lua file may only be executed once the user has approved its exact content
    // (path + sha-256). New or content-changed scripts are BLOCKED (fail closed) so a shared /
    // silently-dropped script cannot run the app's high-privilege Lua bindings unseen. See
    // docs/agent-rules and the LuaScriptConsent.h pure core.

    /// Approve a Scripts/*.lua file BY BASENAME at its current content, persisting the fingerprint
    /// so subsequent runs are permitted (until the content changes). Returns false with outError
    /// on an invalid name / unreadable file. Deliberate user action (CLI / console / palette).
    /// IAppAutomation facet override.
    VoidResult ApproveLuaScript(const std::string& scriptName) override;

    /// Revoke any approval for a Scripts/*.lua basename, so its next run is blocked again.
    /// IAppAutomation facet override.
    VoidResult RevokeLuaScript(const std::string& scriptName) override;

    /// Resolved paths of every currently-approved Lua script. IAppAutomation facet override.
    std::vector<std::string> ListApprovedLuaScriptPaths() const override;

    /// One-time migration: if the consent list has never been initialized, seed it with the
    /// fingerprints of the scripts that already exist in the scripts directory (trust-on-adoption
    /// so existing setups keep working) and mark it initialized. No-op afterwards. Runs at startup.
    void SeedLuaScriptConsentIfNeeded();

    /// Setup scripts (basenames, e.g. "SmatchetHooks.lua") the consent gate refused this session.
    /// The Scripting window lists them with an Approve button; a refused setup script is a quiet
    /// notice, not a Lua error. Thread-safe.
    std::vector<std::string> PendingLuaScriptApprovals() const;
    /// Releases the in-progress claim ApproveAndRunLuaSetupScriptAsync took for `scriptName`.
    /// Takes only the pending-list mutex (safe from a task destructor under the dispatcher lock).
    void ReleaseLuaApprovalClaim(const std::string& scriptName);
    void NotePendingLuaScriptApproval(const std::string& scriptName);
    void ClearPendingLuaScriptApproval(const std::string& scriptName);

    /// The Approve button: approves `scriptName` off the UI thread (file read + hash + config write),
    /// then runs exactly those approved bytes as a setup script on the main thread — no file I/O on
    /// the frame. Approves only the version the user could review at the click: the one `editor` holds
    /// when the script is open in the Scripting editor, else the version held back then. A file with
    /// any other content is refused. The row leaves the pending list at once (so a second
    /// click cannot start a second approve); on failure it comes back and the reason goes to the
    /// Lua error sinks (the Scripting window's error panel).
    void ApproveAndRunLuaSetupScriptAsync(const std::string& scriptName,
                                          const smatchet::lua_consent::EditorScriptVersion& editor);
    /// The Scripting editor showed `scriptName`: see LuaScriptLibraryService::NoteVersionInEditor.
    void NoteLuaScriptVersionInEditor(const std::string& scriptName, const std::string& sha256);

    /// Main-thread half of ApproveAndRunLuaSetupScriptAsync: run `bytes` (already approved, read
    /// from `resolvedPath`) as the setup script `scriptName`, unless a revoke landed since the
    /// approval (`revokeGenerationAtApprove` no longer current). No file I/O. No-op without Lua.
    void RunApprovedLuaSetupScript(const std::string& scriptName, const std::string& resolvedPath,
                                   const std::string& bytes, std::uint64_t revokeGenerationAtApprove);

    /**
     * Resolve a local path for field icons / Lua `imgui.image`. The file must lie under the Lua scripts directory
     * or the runtime asset directory; anything else, an http(s) URL included, gives an empty string. Which URLs an
     * icon may use is decided in SmatchetFieldIconRender. Looks at the text only: before the file is opened,
     * FieldIconDiskCheck must accept it. UI thread only.
     */
    std::string ResolveFieldIconAssetPath(const std::string& pathOrUrl) const;

    /// UI thread: the check a worker runs on such a path before it opens the file. It follows links and returns the
    /// real path, or empty when that lies outside both directories. The check does file I/O and holds no reference
    /// to this object.
    std::function<std::string(const std::string&)> FieldIconDiskCheck() const;

    // processAll=true runs the script across every loaded ticket (ignores selectedIds).
    // With an empty selectedIds and processAll=false the job refuses to run (Issue #824):
    // no silent mass-modify, no silent no-op.
    // processAll default is intentionally mirrored on BOTH IAppAutomation::RunAutoScript and
    // this override: LuaConsolePlugin.cpp calls through a concrete AppController& with the
    // 2-arg form (static binding needs the default here), while automation.* calls through the
    // facet (needs it there). Keep the two in sync if the default ever changes.
    void RunAutoScript(const std::string& scriptPath, const std::vector<std::string>& selectedIds,
                       bool processAll = false) override;
    void RunFlatScriptAsync(const std::string& scriptPath) override;

    std::string GetAutomationScriptContent();
    bool SaveAutomationScriptContent(const std::string& content, std::string& outError);

    /** Run a Lua file once (e.g. SmatchetHooks.lua) to register UI hooks; errors go to automation log sinks. */
    void RunLuaSetupScript(const std::string& scriptPath) override;

    /** Present with or without Lua build; no-op / empty when `SMATCHET_WITH_LUA_AUTOMATION` is off. */
    std::vector<std::string> GetLuaTicketActionNames() const;
    void ExecuteLuaTicketAction(const std::string& name, const std::string& issueId);
    std::vector<std::string> GetLuaGlobalActionNames() const override;
    void ExecuteLuaGlobalAction(const std::string& name);
    /**
     * Run a one-off Lua chunk from the automation UI (same globals as hooks: smatchet, ui, tracker, …).
     * On failure sets @p outError; on success clears @p outError and may set @p outResultSummary from the
     * first return value (short string / JSON, truncated when long).
     */
    bool ExecuteLuaConsoleSnippet(const std::string& code, std::string& outError,
                                  std::string& outResultSummary) override;
    /** Lua `register_field_icon_map`; returns false when Lua automation is disabled. */
    bool TryGetFieldIconMapTarget(const std::string& fieldId, const TrackerField* field, const std::string& rawValue,
                                  std::string& outPathOrUrl) const override;

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    // NOTE (hardening #19c): every sol-typed Lua binding method (LuaGetTicketBind /
    // LuaDecodeJsonBind / LuaCreateIssueBind / LuaMcpRegisterToolBind / the UI binds /
    // ParseMcpToolDef / GetLuaMcpTools / ResolveLuaFieldProvider / Init* / the automation
    // quartet) moved onto AppController::Impl (AppControllerImpl.h) behind ILuaBindingHost.
    // Only the sol-FREE Lua API stays on AppController; the Impl forwards to these via app_.

    /** Active-ticket snapshot for `smatchet.get_active_tickets` (sol-free; Impl forwards here). */
    std::vector<CachedTicket> LuaGetActiveTicketsBind();
    void ClearLuaTicketContextGlue();

    std::string ExecuteLuaMcpTool(const std::string& name, const std::string& paramsJson, std::string& outError);
    std::string ExecuteLuaSnippetForMcp(const std::string& code, const nlohmann::json& args, std::string& outError);
    std::string ExecuteLuaScriptForMcp(const std::string& scriptName, const nlohmann::json& args,
                                       std::string& outError);
    void DrawLuaWindows();

    /// DrawLuaWindows helper — (re-)record one Lua window's draw fn into its cached cmd-list,
    /// updating the cache generations and error state. Runs only on a dirty / gen-mismatch frame.
    void RecordLuaWindow(smatchet::lua::LuaWindowEntry& w, std::uint64_t curDataGen, std::uint64_t curProviderGen);

    /// TryRenderCachedLuaField helper — surface a Lua cell-provider error to the persistent
    /// errors panel, scrolling log, and auto-open the Scripting window.
    void SurfaceLuaFieldError(const std::string& fieldName, const std::string& issueId, const std::string& errMsg);
#endif

    /**
     * Recorded-cmd-list cell entry. When a Lua provider is registered for `fieldId` (or for
     * the display name resolved via `fieldMeta->Name`), invokes it on cache miss to build a
     * draw recording, then replays the cached recording on every subsequent frame until one
     * of the cache-key inputs (rawValue, fieldName, intAvailWidth, isReadOnly, providerGen)
     * changes. The 6th + 7th provider args are `isReadOnly` (combined catalog + editmeta +
     * grid-level `allowEdits`) and the `draw` recorder.
     *
     * Declared outside the SMATCHET_WITH_LUA_AUTOMATION guard so unconditional call sites
     * (TicketFieldEditor) link in the stub build; stub returns false. See
     * docs/plans/shipped/lua-recorded-cmd-list.md § Removal of legacy.
     *
     * @return true if the handler ran and returned a Lua-truthy value (cell fully handled).
     */
    bool TryRenderCachedLuaField(const std::string& fieldId, const CachedTicket& ticket, const std::string& rawValue,
                                 float availWidth, const TrackerField* fieldMeta, bool allowEdits);

    /**
     * Bumps `luaWindowDataGen_`. Cached Lua windows whose `cachedDataGen` lags the bump
     * re-record on their next paint. Stub is empty (no Lua → no windows to dirty).
     *
     * Hook sites: `RefreshLocalData()` and UpdateTicket's in-memory row patch, both in
     * `AppController_CatalogAndFieldEdit.cpp`.
     * `TicketSyncService` coalesces a fetch session's many `ApplyIssueFetchPack` calls into
     * one bump at session end. See plan §Invalidation strategy.
     */
    void NotifyLuaTicketDataChanged();
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    /// What a cached Lua window compares its content with; moves with every NotifyLuaTicketDataChanged.
    std::uint64_t LuaTicketDataGenerationForTest() const { return luaWindowDataGen_.load(); }
#endif

    /// Lua-driven window dirty bump. Safe from any thread: off-UI hops the dispatcher; on-UI
    /// mid-iteration enqueues onto pendingLuaWindowOps_ (drained after the loop, same frame).
    /// Declared unconditionally so non-Lua call sites (future MCP / Unreal hooks) can also
    /// drive window invalidation; stub is empty in the no-Lua build.
    void LuaUiInvalidateWindowBind(const std::string& name);

    /// Scenario hook: bind the Lua function `luaFnName` as the cached field-display provider for
    /// `fieldId`, as `register_field_display_cached` would. Used by perf / fuzz scenarios that need a
    /// Lua-driven render path without manual script edits. The name must be `render_` plus more text
    /// (LuaScenarioProviderNamePure.h): it comes from command arguments. A global of that name wins;
    /// otherwise `SmatchetHooks.lua`, then every name in `extraScripts`, is taken from the configured
    /// scripts root, consent-checked and run in a sandbox until one defines the function. Returns false
    /// with `outError` set when the name is refused, nothing callable is found or Lua is disabled.
    /// No-op stub in the no-Lua build.
    bool ScenarioRegisterLuaCachedProvider(const std::string& fieldId, const std::string& luaFnName,
                                           const std::vector<std::string>& extraScripts,
                                           std::string& outError) override;
    /// Convenience overload — equivalent to passing an empty `extraScripts`.
    bool ScenarioRegisterLuaCachedProvider(const std::string& fieldId, const std::string& luaFnName,
                                           std::string& outError) override;
    /// Inverse of `ScenarioRegisterLuaCachedProvider`. Restores the user-side provider that
    /// was displaced at register time (if any), or erases the entry if no prior existed. Also
    /// drops every cache entry for that field so the restored provider re-records cleanly.
    /// No-op if not registered via the scenario surface, or in the no-Lua build.
    void ScenarioUnregisterLuaCachedProvider(const std::string& fieldId) override;

    /// Scenario hook: clear every `luaFieldCache_` entry so subsequent cells re-record. Used
    /// by fuzz scenarios that need to exercise the recorder path each frame (otherwise the
    /// cache hit-rate becomes 100% after first paint and only the initial visible cells are
    /// fuzzed). No-op stub in the no-Lua build.
    void ScenarioInvalidateLuaFieldCache() override;

    // LuaUiInvalidateFieldCacheBind(sol::optional<std::string>, sol::optional<std::string>) moved
    // onto AppController::Impl (#19c) — its sol::optional signature can't be declared here.

    /**
     * Sync issues from the tracker into the local cache.
     * Pass the in-memory UI config + views store when syncing from the app so JQL/fields match
     * the active view without relying on an immediate disk round-trip.
     */
    void SyncWithBackend(const TrackerConfig* configOverride = nullptr,
                         const ViewsStore* viewsOverride = nullptr) override;
    /** SyncWithBackend with an explicit mode: Delta (default above) or a forced Full re-download. */
    void SyncWithBackendMode(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                             smatchet::sync::SyncMode mode) override;

    /** Process queued streaming ticket batches on the UI thread (frame-budgeted). */
    void TickStreamingApply();

    /** Clears the live ticket-sync warning banner (e.g. before kicking off a background fetch). */
    void ClearLastTrackerTicketSyncWarning();

    /**
     * Runs FetchIssues under an internal mutex (safe with concurrent UI-triggered syncs).
     * Does not touch the SQLite cache; the result is applied by the streaming sync path.
     */
    TrackerIssueFetchPack FetchIssuesForActiveView(const TrackerConfig* configOverride = nullptr,
                                                   const ViewsStore* viewsOverride = nullptr) override;

    void RefreshLocalData() override;
    void RefreshLocalDataAsync() override;
    // Generation-checked refreshes (issue #1081) go through RefreshLocalDataCheckedImpl_,
    // private on purpose: every checked caller must pass the GridLiveContext it latched the
    // generation from (UpdateTicket's queued save; replay workers via the friend
    // GridContextDepsAdapter). A ctx-less public overload re-resolved focusedContext() at
    // apply time — per-context generation counters can be equal-by-coincidence across panes,
    // passing the gate while focus moved.
    /// Replace `ticket`'s row in the focused pane at once; its local-cache write and the saved row's
    /// apply to the grid run on a worker, in call order (Pillar 2). UI thread.
    void UpdateTicket(const CachedTicket& ticket);

    /// From now on GetActiveTickets, GetActiveTicketsSnapshot, GetPaneTicketsSnapshot and the list of issues that left
    /// a view give no Linear rows but `shown`'s, whoever asks: the pane's own rows only go once its next sync starts,
    /// which is seconds after the settings name another user (ADR 0028). UI thread; cheap enough for every frame.
    void ShowLinearRowsOf(const smatchet::cache_keys::ShownLinearRows& shown);

    std::vector<CachedTicket> GetActiveTickets() const;
    /** Cheap read: shared_ptr to last published ticket list (thread-safe with MCP / workers). */
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override;
    std::uint64_t GetActiveTicketsRevision() const { return focusedContext().ActiveTicketsRevision.load(); }
    /// De-inlined as of item 11 Phase 1C: the streaming-sync state lives on TicketSyncService.
    /// Defined in AppController.cpp where TicketSyncService.h is included; delegates to
    /// `ticketSync_->IsActive()`.
    bool IsStreamingSyncActive() const;
    /// `IsStreamingSyncActive()`, or a sync the focused pane was asked for is still on its way: its config or saved
    /// views are being read on a worker, before any session starts. A caller that waits for a requested sync to
    /// settle waits on this one; `IsStreamingSyncActive()` is false in that window. Delegates to
    /// `ticketSync_->HasPendingWork()`.
    bool IsSyncPendingOrActive() const;

    /** Bumped when the field catalog changes (fetch, error clear, etc.); UI sort cache should invalidate. */
    std::uint64_t GetFieldCatalogRevision() const { return fieldCatalog().TrackerFieldCatalogRevision.load(); }

    /// Refetches the focused pane's catalog, scoped to the project it is scoped to now (none: unscoped).
    bool RefreshFieldCatalog(const TrackerConfig& cfg) override;
    /** Refetch the catalog scoped to a specific project. The project key is plumbed to
     *  the fetcher via a transient capture on the backend cfg snapshot (see TrackerFieldCatalog
     *  and PlaneClient single-capture sites) and used by SetFieldCatalog to land the snapshot
     *  under the right per-project cache entry. Empty projectKey ≡ unscoped. */
    bool RefreshFieldCatalog(const TrackerConfig& cfg, const std::string& projectKey);
    /// UI thread: loads `projectKey`'s catalog on a worker of `threading`, for the pane focused now. Focus may move
    /// before the worker starts; the catalog still lands in this pane. The project pickers call this on a change.
    void StartFieldCatalogRefresh(IAppThreading& threading, const TrackerConfig& cfg, const std::string& projectKey);
    /// The refresh for the pane `latch` (LatchGridCatalogFetch) names, not the one focused when this runs. Nothing is
    /// fetched, and false is returned, when the pane has switched tracker, been retired or had its catalog cleared
    /// since the latch.
    bool RefreshFieldCatalog(const GridCatalogFetchLatch& latch, const TrackerConfig& cfg,
                             const std::string& projectKey);
    bool FetchFieldCatalog(const TrackerConfig& cfg, TrackerFieldCatalogResult& outCatalog,
                           std::string& outError) const;
    /** Scoped fetch overload. Used by the startup / view-switch catalog refresh in SmatchetUI
     *  to plumb the active view's project key into createmeta + status enrichment so
     *  priority/status dropdowns render with their option lists. Empty projectKey ≡ unscoped,
     *  identical to the 2-arg overload. */
    bool FetchFieldCatalog(const TrackerConfig& cfg, const std::string& projectKey,
                           TrackerFieldCatalogResult& outCatalog, std::string& outError) const;

    std::string BuildIssueBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const;
    /// The address of an issue on the site `paneId` shows (the focused pane's, when it is closed); empty when `cfg`
    /// names another site. UI thread; makes no request.
    std::string BuildPaneIssueBrowseUrl(const std::string& paneId, const TrackerConfig& cfg,
                                        const std::string& issueKey) const;
    /// The focused tracker's own search page for a view query; empty when it has none. Makes no request.
    std::string BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const;
    /// A view query, in the syntax of the tracker `backendKey` names, that lists only `issueKey`; empty when that
    /// tracker cannot write one. Independent of the panes' live contexts, which a hidden pane loses. No I/O.
    static std::string BuildIssueKeyQuery(const std::string& backendKey, const std::string& issueKey);

    /// The focused catalog as an immutable snapshot: the pointer is copied under the catalog mutex, so a catalog
    /// fetch, snapshot restore or backend switch landing on a worker thread swaps in a new generation instead of
    /// rewriting the one the caller holds. Keep the returned pointer alive for as long as anything reads the
    /// vector — never bind `*GetAvailableFields()` in a range-for or to a reference that outlives the statement.
    std::shared_ptr<const std::vector<TrackerField>> GetAvailableFields() const override {
        const GridContextFieldCatalog& cat = fieldCatalog(); // latch once (Pillar 3)
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        return cat.AvailableFields;
    }
    /// GetAvailableFields plus the project that snapshot was fetched for ("" = unscoped), read together under one
    /// lock so they always describe the same catalog. The grid builds its shared frame index from the snapshot and
    /// keeps the key beside it, so a components cell never compares against another catalog's project.
    std::shared_ptr<const std::vector<TrackerField>> GetAvailableFields(std::string& outProjectKey) const {
        const GridContextFieldCatalog& cat = fieldCatalog(); // latch once (Pillar 3)
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        outProjectKey = cat.currentCatalogProjectKey_;
        return cat.AvailableFields;
    }
    /// When the field catalog restored at startup was saved from a live fetch (epoch seconds); 0 when none was
    /// restored or its age is unknown. The grid uses it to skip the startup fetch while the snapshot is fresh.
    std::int64_t StartupCatalogSnapshotSavedUnix() const { return startupCatalogSavedUnix_.load(); }
    /// The project scope that startup snapshot was restored under ("" = the unscoped fallback). The startup fetch
    /// may only be skipped for a view that resolves to the same project.
    const std::string& StartupCatalogSnapshotProjectKey() const { return startupCatalogProjectKey_; }
    /// Last-fetched user catalog. May be empty before the first catalog fetch completes
    /// or when the active backend doesn't surface a users endpoint.
    const std::vector<TrackerUser>& GetAvailableUsers() const { return fieldCatalog().AvailableUsers; }
    std::string GetFieldCatalogError() const override { return fieldCatalog().ErrorCopy(); }
    std::string GetFieldCatalogWarning() const { return fieldCatalog().WarningCopy(); }
    /** Set when a live JQL refresh failed with a transport-style error; UI may show cached tickets.
     *  A copy, safe on any thread; delegates to ConnectivityMonitorService.
     *  De-inlined (Phase 3) — the body lives in AppController.cpp where the service is a complete type. */
    std::string GetLastTicketSyncWarning() const override;
    smatchet::sync::SyncSessionStats GetLastSyncSessionStats() const override;

    /**
     * One banner for field-catalog error/warning, ticket-list cache warning, and optional session note
     * (e.g. Views dashboard users-fetch warning). Prefer this over separate `GetFieldCatalogWarning` /
     * `GetLastTicketSyncWarning` lines in headers.
     */
    TrackerConnectivityBannerForUi
    GetTrackerConnectivityBannerForUi(const std::string* sessionCatalogNote = nullptr) const;

    /** Last outcome of periodic tracker probe (UI thread). Defined in Types/ConnectivityTypes.h. */
    using TrackerConnectivityState = ::TrackerConnectivityState; // moved (fan-in Phase 3)
    /** Rate-limited background probe; updates connectivity state and recovery latch. */
    void TickTrackerConnectivityMonitor(const TrackerConfig& cfg);
    /** Latest reachability from background probe (or after a successful live backend request).
     *  De-inlined (Phase 3) — delegates to ConnectivityMonitorService (a complete type only in the .cpp). */
    TrackerConnectivityState GetLastTrackerConnectivityState() const override;
    /// Any thread: run the next connectivity probe on the next tick instead of waiting out the
    /// probe interval (Pillar 6: after a live transport failure, or when a test restores the network).
    void RequestTrackerProbeNow();
    /**
     * One-shot: true when reachability improved to authenticated-reachable (including from
     * transport-down, service-unavailable, or auth/config errors, and cold-start when a catalog
     * offline banner is still set). Clears ticket sync + field-catalog warnings and nudges
     * offline replay timers. UI should run catalog refetch on the same frame and follow
     * `TakeRecoveryResync` for the issues.
     */
    bool ConsumeTrackerConnectivityRecovery();
    /// True once after a consumed recovery when the focused pane should sync again: at once after a loss a probe had
    /// seen, else only for a pane whose own sync failed, after its retry window (DecideRecoverySync, #2992). Ask it
    /// every frame. UI thread.
    bool TakeRecoveryResync();
    /**
     * One-shot: true after a successful live `SyncWithBackend` issue fetch cleared a stale offline
     * field-catalog banner. UI should set `triggerCatalogRefetch` (same as connectivity recovery).
     */
    bool ConsumeFieldCatalogRefetchAfterLiveTicketSync();
    /**
     * Main-thread: Dispatches any deferred UI notifications or results from background
     * tracker HTTP work (including from background workers). Call once per frame
     * early in `SmatchetUI::Draw`.
     */
    /** @return true if a deferred notify was applied this call (live tracker request succeeded). */
    bool ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny();
    void SetFieldCatalog(std::vector<TrackerField> fields, std::vector<TrackerComponent> components,
                         const std::string& error, bool errorTransient = false);
    void SetFieldCatalog(std::vector<TrackerField> fields, std::vector<TrackerComponent> components,
                         std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta, const std::string& error,
                         bool errorTransient = false);
    /// Empty the focused catalog in memory (fields, components, issue-type metadata, user roster, banners) for a
    /// tracker / site switch. Unlike SetFieldCatalog with empty arrays it never writes the offline
    /// snapshot — that would overwrite the site's saved catalog with an empty one (Pillar 6) — and does
    /// no disk I/O, so it is safe on the UI thread.
    void ClearFieldCatalogInMemory();
    /// UI thread, once per frame: installs the startup catalog restore once its file read has finished.
    void PollStartupCatalogRestore();
    /// True from startup until the saved field catalog has been read and installed (or found missing). The
    /// grid's fetch-or-skip decision for the startup catalog waits for it: it reads the restored snapshot.
    bool IsStartupCatalogRestorePending() const { return startupCatalogRestoreInFlight_; }
    /// True while a saved field catalog is being read from disk for pane `paneId` (the focused pane's when the id is
    /// unknown): the startup restore, which was launched for the pane that was focused at startup, or the restore
    /// after a failed refresh with no catalog in memory, which belongs to the pane that was focused when it failed.
    /// Drives that pane's "loading saved fields" cue; another pane is not affected. UI thread.
    bool IsFieldCatalogRestoring(const std::string& paneId) const;
    /// `IsFieldCatalogRestoring` for the focused pane.
    bool IsFieldCatalogRestoring() const;
    /// Blocks until every field-catalog snapshot save and restore queued so far has finished (tests that read the
    /// snapshot back right after SetFieldCatalog / RefreshFieldCatalog, and the destructor). A finished error-path
    /// restore still lands on the UI thread: drain `mainThreadDispatcher` after it. Never call it per frame.
    /// Returns false when `timeout` passed first.
    bool FlushFieldCatalogSnapshotIo(std::chrono::milliseconds timeout = std::chrono::seconds(30));
    /// SetFieldCatalog helper — handle the non-empty-error branch (transport-error
    /// snapshot restore vs hard catalog clear) and publish the matching warning/error
    /// state. `backendKey` is the caller's NormalizeViewsBackendKey result (names the backend in
    /// the banner; "Plane" also selects the Plane catalog fix-ups).
    void HandleFieldCatalogError(const std::string& error, bool errorTransient, const std::string& catalogCacheKey,
                                 const std::string& backendKey);
    /// UI thread, as a field-catalog fetch starts: latches the focused pane, its backend generation, catalog epoch
    /// and cache namespace, for ApplyGridFieldCatalogResult or RefreshFieldCatalog.
    GridCatalogFetchLatch LatchGridCatalogFetch();
    /// True when `latch` was taken for the pane that is focused now (UI thread).
    bool IsGridCatalogFetchForFocusedPane(const GridCatalogFetchLatch& latch) const;
    /// True when `latch` was taken for pane `paneId`'s live context, focused or not (UI thread): the grid fetch it
    /// names is that pane's catalog load, even after focus has moved to another pane.
    bool IsGridCatalogFetchForPane(const GridCatalogFetchLatch& latch, const std::string& paneId) const;
    /// UI thread: applies the grid's field-catalog fetch result to the pane `latch` names, the way RefreshFieldCatalog
    /// applies its own: the snapshot is keyed by `fetchCfg` and `projectKey` (the configuration and project the fetch
    /// ran with, not whatever is configured when it lands), the Jira-vs-Plane fixups follow `fetchCfg`'s tracker, and
    /// the project is pinned with the catalog. Dropped when `fetchCfg` names another tracker or site than the pane
    /// runs, or the pane has switched tracker or site, been retired, had its catalog cleared or started a
    /// RefreshFieldCatalog since the latch (#2328). A non-empty `error` takes the failure path for that pane and
    /// project (restoring its saved catalog when memory is empty). Returns true when a catalog was applied.
    bool ApplyGridFieldCatalogResult(const GridCatalogFetchLatch& latch, const TrackerConfig& fetchCfg,
                                     const std::string& projectKey, std::vector<TrackerField> fields,
                                     std::vector<TrackerComponent> components,
                                     std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta, const std::string& error,
                                     bool errorTransient);
    /// Replace the cached user list (e.g. after a successful `FetchUsers`). Surfaces to
    /// `GetAvailableUsers()` for the JQL autocomplete to suggest assignees / reporters.
    /// Idempotent; safe to call with an empty vector to clear the cache.
    void SetAvailableUsers(std::vector<TrackerUser> users);
    /// UI thread. Save a live user roster (smatchet::lookup::SerializeUsers output) to the lookup cache
    /// under `cacheBackendKey`, on a worker, for offline use (Quality Pillar 6). An empty payload saves
    /// nothing, so an empty or failed fetch never replaces a saved roster. Saves for one backend are
    /// latest-wins: a newer roster replaces one still waiting to be written, so the stored row is always the
    /// newest and no obsolete write reaches SQLite.
    void SaveAvailableUsersForOfflineAsync(const std::string& cacheBackendKey, std::string usersPayloadJson);
    /// Blocks until every queued roster save has run, or `timeout` passes (true: none left). Shutdown and tests.
    bool FlushUsersRosterSaves(std::chrono::milliseconds timeout);
    /// UI thread. When the focused pane has no users yet, load the roster saved by an earlier session
    /// on a worker and apply it on the UI thread, unless a live roster (or another tracker) got there
    /// first. Lets the JQL autocomplete and assignee names work before, or without, a live fetch.
    void SeedAvailableUsersFromStoreAsync();

    /** Read-only accessor used by UI sites (e.g. `ResolveProjectForDraft`) to call
     *  `ITrackerConnectivity::ExtractProjectFromQuery` / `GetTrackerType`. May be null before
     *  `Initialize` has wired up the factory. Do not retain the pointer past the current frame. */
    // All reads of the `Backend` member go through std::atomic_load and all writes through
    // std::atomic_store (ADR 0012): the slot is reassigned live on a tracker swap, and a
    // shared_ptr *instance* is not itself thread-safe to copy/assign concurrently (C++14).
    const ITrackerBackend* GetTrackerBackend() const { return std::atomic_load(&focusedContext().Backend).get(); }
    // Non-const accessor for callers that invoke mutating client methods (e.g.
    // ListProjects() which populates a per-client in-memory cache).
    ITrackerBackend* GetTrackerBackendMutable() { return std::atomic_load(&focusedContext().Backend).get(); }
    /** Strong (shared) handle to the active backend, for OFF-THREAD work that must
     *  outlive a live tracker swap. `Backend` is reassigned live on a tracker change
     *  (`SyncWithBackend`→`SetBackend`), which frees the old object; a worker that
     *  captured only a raw pointer would dangle. Capture this `shared_ptr` instead so
     *  the old backend stays alive until the worker drops it. Atomic-loaded so the
     *  snapshot itself can't race the swap. See ADR 0012. */
    std::shared_ptr<ITrackerBackend> BackendShared() const { return std::atomic_load(&focusedContext().Backend); }

    // ---- Create issue flow -------------------------------------------------

    /**
     * Build a draft seeded from the last ticket currently displayed + the
     * configured TrackerConfig defaults. Safe to call from the UI thread.
     */
    IssueDraft BuildDraftFromLastTicket(const TrackerConfig& cfg) const;

    /**
     * Resolve the required-field set for a draft using cached createmeta.
     * Falls back to the hard minimum (project/issuetype/summary) if unknown.
     */
    RequiredFieldSet GetRequiredFieldSet(const std::string& projectKey, const std::string& issueTypeId,
                                         const std::string& issueTypeName) const;
    /// The createmeta part of GetRequiredFieldSet, for drawing: memory only, never loads the configuration.
    RequiredFieldSet GetCreateMetaFieldSet(const std::string& projectKey, const std::string& issueTypeId,
                                           const std::string& issueTypeName) const;
    /// The focused pane's createmeta list, to look up many rows: a copy, since a worker replaces the list. For a
    /// gesture, not for every frame.
    std::vector<TrackerIssueTypeCreateMeta> CopyIssueTypeCreateMeta() const;

    /**
     * Fire-and-forget create. Seeds the cache with the new issue on success and
     * publishes a refreshed snapshot. Returns a future so bulk-import callers
     * can await per-row completions.
     *
     * `cancel` is a cooperative cancel handle (WS-A): when signalled before the
     * worker reaches the create, the worker returns a benign cancelled result
     * without running the network create or the expensive post-create refresh /
     * hydration — so a bulk-import `.clear()` or app shutdown drains promptly.
     * Defaulted so non-bulk callers (Lua) need not supply one.
     */
    // CancelToken default mirrored on IAppTicketMutations::CreateIssueAsync (kept here too:
    // concrete-typed callers — AppController_LuaBindings, SmatchetNewIssueDraftUi — use the
    // 1-arg form, which static-binds this declaration's default).
    std::future<IssueCreateResult>
    CreateIssueAsync(const IssueDraft& draft, smatchet::ui::CancelToken cancel = smatchet::ui::CancelToken()) override;
    /// CreateIssueAsync, except that a create / update the tracker could not be reached for is saved to the
    /// offline queue on the same worker (Quality Pillar 6), under the backend latched at the call; the result
    /// then carries its QueuedOfflineId. For the New Issue draft and Bulk Import.
    std::future<IssueCreateResult>
    CreateOrQueueIssueAsync(const IssueDraft& draft,
                            smatchet::ui::CancelToken cancel = smatchet::ui::CancelToken()) override;

    /**
     * Persist `draft` to SQLite and return the queued row id. Useful when the
     * user wants to stage creates before going online, or when a create fails
     * due to connectivity errors. Replayed by `TickOfflineCreates`.
     */
    std::int64_t QueueCreateOffline(const IssueDraft& draft) override;
    std::int64_t QueueCreateOffline(const IssueDraft& draft, std::string& outError) override;
    /// Same, under the cache namespace `backendKey` latched by the caller (empty: the focused pane's, read now).
    std::int64_t QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                    std::string& outError) override;
    std::string OfflineCreateRefusal() const override;

    /**
     * Replay any queued offline creates. No-op when the queue is empty or the
     * backend is unreachable. Intended to be polled from the main tick.
     */
    void TickOfflineCreates();

    /** Current depth of the offline create queue (SQLite row count). */
    size_t GetPendingCreateCount() const override;
    /** Active offline create rows (`pending_creates`), oldest first. */
    std::vector<PendingCreate> GetPendingCreates() const override;
    size_t GetDeadPendingCreateCount() const;
    std::vector<DeadPendingCreate> GetDeadPendingCreates() const override;
    /** The create and field-edit queues as last read by a worker; never null. Per-frame UI reads use this,
     *  never the SQLite getters above (Quality Pillar 2). */
    std::shared_ptr<const OfflineQueueSnapshot> GetOfflineQueueSnapshot() const;

    using DeadLetterRestoreSummary = ::DeadLetterRestoreSummary; // moved to Sync/OfflineQueueTypes.h
    /** Move selected dead-letter rows back to the active offline queue (attempts reset to 0). */
    DeadLetterRestoreSummary RestoreDeadPendingCreates(const std::vector<std::int64_t>& originalIds);
    /** One-shot startup message from legacy max-attempt pending drop; empty if none. */
    std::string TakeLegacyPendingStartupBanner();

    /// See `OfflineQueueService::HoldPendingCreate`; null without a queue service.
    std::shared_ptr<const smatchet::sync::PendingCreateHold> HoldPendingCreate(const PendingCreate& row);

    using DeadLetterDeleteSummary = ::DeadLetterDeleteSummary; // moved to Sync/OfflineQueueTypes.h
    /** Permanently remove dead-letter rows by `pending_creates_dead.dead_id`. */
    DeadLetterDeleteSummary DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) override;

    using PendingQueueDeleteSummary = ::PendingQueueDeleteSummary; // moved to Sync/OfflineQueueTypes.h
    /** Permanently remove active offline-queue rows by `pending_creates.id`. */
    PendingQueueDeleteSummary DeletePendingCreates(const std::vector<std::int64_t>& pendingIds);

    /** Delete or restore the rows in `request` on a worker, then run `onDone` with the counts on the UI thread: each
     * row can wait seconds for a locked database (#2984). A worker that cannot start fails every row, in this call. UI
     *  thread. */
    void RunOfflineRowActionAsync(OfflineRowActionRequest request,
                                  std::function<void(const OfflineRowActionResult&)> onDone);

    /** `ResolveFieldEditConflict` on a worker, in the database that is open now; `onDone(requeued)` runs on the UI
     *  thread. A worker that cannot start answers false, in this call. UI thread. */
    void ResolveFieldEditConflictAsync(FieldEditResolution resolution, std::function<void(bool)> onDone);

    /**
     * Persist a tracker field payload for later replay when connectivity returns.
     * @param fieldsPayloadJson JSON object map (field id -> backend-specific value).
     */
    std::int64_t QueueFieldEditOffline(const std::string& issueKey, const std::string& fieldId,
                                       const std::string& fieldsPayloadJson, std::string& outError,
                                       const std::string& originalRichValue = std::string(),
                                       const std::string& originalValue = std::string(), bool hasOriginalValue = false);

    /** Replay queued offline field edits (rate-limited; called from UI tick). */
    void TickOfflineFieldEdits();

    // Pending-action queue (comments, worklogs, watches; Quality Pillar 6) — PendingActionQueueService
    // delegators. Every tracker comment, worklog and watch goes through them: sent now, or saved and
    // replayed on reconnect. They block on the network while online — call them from a worker, with a
    // target latched where the user acted.
    /** Replay queued actions (rate-limited; called from UI tick next to TickOfflineFieldEdits). */
    void TickPendingActions();
    PendingActionTarget LatchPendingActionTarget() const override;
    /// The tracker of pane `paneId` with its site, and nothing else: cheap enough to ask on every frame, which the two
    /// write targets are not (on Linear they read the settings). Without a live context: no backend. UI thread.
    LatchedBackend LatchPaneBackend(const std::string& paneId) const;
    /// The pane `paneId` as a write target, for an edit made in a pane that may not hold focus (the grid).
    /// A pane without a live context yields a target with no backend, so the write fails rather than
    /// landing in another pane. UI thread.
    PendingActionTarget LatchPendingActionTargetForPane(const std::string& paneId) const override;
    PendingActionSubmitResult SubmitOrQueueComment(const PendingActionTarget& target, const std::string& issueKey,
                                                   const std::string& body) override;
    PendingActionSubmitResult
    SubmitOrQueueCommentWithAttachments(const PendingActionTarget& target, const std::string& issueKey,
                                        const std::string& body, const std::vector<PendingAttachmentRef>& files,
                                        std::vector<AttachmentSubmitOutcome>* outPerFile) override;
    PendingActionSubmitResult SubmitOrQueueWorklog(const PendingActionTarget& target, const std::string& issueId,
                                                   const std::string& timeSpent, const std::string& timeRemaining,
                                                   const std::string& adjustEstimate,
                                                   const std::string& workDescription,
                                                   const std::string& startedDate) override;
    /// Add the current user as a watcher of `issueKey`.
    PendingActionSubmitResult SubmitOrQueueWatch(const PendingActionTarget& target, const std::string& issueKey);
    std::shared_ptr<const PendingActionsSnapshot> GetPendingActionsSnapshot() const override;
    /// Queue id of an action of `kind` for `issueKey` on the focused backend that still waits in the offline
    /// queue (including one saved in an earlier session), or 0. Reads the in-memory snapshot only (UI thread,
    /// per frame).
    std::int64_t FindQueuedPendingActionId(PendingActionKind kind, const std::string& issueKey) const;
    /// Cache key of the focused backend; it namespaces the offline queues, so UI state tied to a queued row is
    /// scoped by it too.
    std::string FocusedCacheBackendKey() const override;
    /// True when an open view, focused or not, shows the tracker site `backendKey` names. Its field options are what a
    /// queued edit's conflict is resolved with (#2979). Never blocks on I/O.
    bool HasOpenViewOf(const std::string& backendKey) const;
    /// The cache namespace key of pane `paneId`'s context (the focused one's when the pane has none). UI thread.
    std::string PaneCacheBackendKey(const std::string& paneId) const;
    std::vector<std::string> LiveCacheBackendKeys() const override;
    /// Latched strong handle to the lookup cache (the offline copies of tracker lookups), or null before the
    /// cache exists. For workers: its reads and writes hit disk.
    std::shared_ptr<ILookupCache> LookupCacheShared() const;
    /// The same local cache as its ticket-store interface (null while the cache is not open). A worker holds the
    /// handle for its whole run, so a cache swap cannot free it underneath.
    std::shared_ptr<ISyncCache> SyncCacheShared() const;
    smatchet::sync::QueuedRowDiscards* QueueDiscards() override;
    void DiscardPendingActions(const std::vector<std::int64_t>& ids) override;
    void RestoreDeadPendingActions(const std::vector<std::int64_t>& originalIds) override;
    void DeleteDeadPendingActions(const std::vector<std::int64_t>& deadIds) override;
    void SendPendingActionAgain(std::int64_t id) override;
    void SendHeldRow(const smatchet::sync::HeldRowSend& send,
                     std::function<void(smatchet::sync::HeldRowSendResult)> onDone) override;
    void RetryOfflineQueuesNow() override;
    OfflineReplayStart ReplayOfflineQueuesNow(bool dryRun) override;

    std::vector<PendingFieldEditRecord> GetPendingFieldEdits() const override;
    std::vector<DeadPendingFieldEdit> GetDeadPendingFieldEdits() const override;
    /// Replace the queued payload with a user-resolved version and clear the conflict flag.
    /// The edit will be retried on the next TickOfflineFieldEdits pass. `kind` (text|scalar|
    /// unverified, per ADR-0016) selects how the resolution is applied: `text` reconverts
    /// `resolvedValue` Markdown→ADF/HTML via `richKind` (`markdown`: unchanged) into the payload key; `scalar` rebuilds
    /// the payload for `resolvedValue` (the field's own shape; no Markdown conversion); `unverified` ("Force Mine")
    /// ignores `resolvedValue`, replays the existing queued payload (an Original Estimate edit without its copy
    /// of the remaining estimate) and clears the conflict state + bases. Returns true when the edit was re-queued;
    /// false when it stays suspended (see OfflineQueueService::ResolveFieldEditConflict).
    bool ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedValue, const std::string& richKind,
                                  const std::string& kind = std::string("text"));

    using PendingFieldEditDeleteSummary = ::PendingFieldEditDeleteSummary; // moved to Sync/OfflineQueueTypes.h
    PendingFieldEditDeleteSummary DeletePendingFieldEdits(const std::vector<std::int64_t>& ids);

    /// Reads one issue again from the tracker site `cacheBackendKey` names, through any live pane on that site, and
    /// updates the local copy and the panes that show it: a dropped queued edit of `droppedFieldId` leaves its value on
    /// the row until then. No row is added to a pane or taken from it. The row's recorded
    /// tracker version is dropped first, so when the read cannot run now (offline, no live pane on the site) the
    /// site's next sync downloads the issue even if it has not changed. Worker thread: the version is dropped
    /// before this returns, so it is also done when the app is closing; the read itself starts from the UI thread and
    /// is left out then.
    void RefetchIssueOfSite(const std::string& cacheBackendKey, const std::string& issueKey,
                            const std::string& droppedFieldId);

    using DeadFieldEditDeleteSummary = ::DeadFieldEditDeleteSummary; // moved to Sync/OfflineQueueTypes.h
    DeadFieldEditDeleteSummary DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) override;

    using DeadFieldEditRestoreSummary = ::DeadFieldEditRestoreSummary; // moved to Sync/OfflineQueueTypes.h
    /** Move selected dead-letter field-edit rows back to the active queue (attempts reset to
     * 0), each keeping its ORIGINAL `backend_key` — the field-edit twin of
     * `RestoreDeadPendingCreates`. */
    DeadFieldEditRestoreSummary RestoreDeadPendingFieldEdits(const std::vector<std::int64_t>& originalIds);

    /**
     * Background-fetch issues by key (Jira search) and merge into the local cache.
     * Used so bulk-import update rows can show field diffs when keys are outside the current JQL.
     */
    void PrefetchIssueTicketsForKeys(const std::vector<std::string>& issueKeys, bool includeAlreadyActive = false);
    /// True while a prefetch of `issueKey` from the focused pane's tracker is in flight. UI thread, per row.
    bool IsBulkImportPrefetchInFlight(const std::string& issueKey) const;

    /// The focused pane's catalog field with this id, or null. Any thread. The handle shares the lifetime of
    /// the catalog generation the field was found in, so the field stays readable while the handle is held,
    /// even after a worker replaces the catalog or a tracker switch clears it.
    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const override;

    /** Component options for one Jira project key (e.g. "PROJ") in the focused tracker, from
     *  ProjectComponentsCacheService (Quality Pillar 6): the live list, else the list saved from an
     *  earlier session, else none (`options` null), with its freshness. Never touches the network;
     *  cheap enough for every frame. When nothing is cached the grid falls back to the catalog's own
     *  components only if the catalog was fetched for that same project (IsFieldCatalogScopedToProject),
     *  never to another project's list. */
    struct ProjectComponentsLookup GetComponentOptionsForProject(const std::string& projectKey) const;

    /** True when the focused context's field catalog was fetched for `projectKey` (compared without
     *  case), so the catalog's component options are that project's own. Read under
     *  availableFieldsMutex_. */
    bool IsFieldCatalogScopedToProject(const std::string& projectKey) const;

    /** The project the focused context's field catalog was fetched for ("" = unscoped). Read under
     *  availableFieldsMutex_. */
    std::string GetFieldCatalogProjectKey() const;

    /** The project grid pane `paneId`'s OWN context catalog was fetched for ("" = unscoped); the
     *  focused context's for an unknown pane. A pane whose cells read its own catalog (the per-pane
     *  catalog routing) compares a row's project against this, resolved once per pane per frame, so
     *  another project's components never stand in for the row's (ComponentOptionsPickPure.h). */
    std::string GetPaneFieldCatalogProjectKey(const std::string& paneId) const;

    /** True when the focused context's field catalog was fetched for the Jira backend WITHOUT a
     *  project scope (#2146): the active view's JQL resolved to no single project, so createmeta
     *  enrichment was skipped and every project-scoped option list (versions, project custom-field
     *  options; components have their own lazy per-project path) is empty by construction. The
     *  grid editors use this to explain an empty dropdown instead of showing a bare "(no options)".
     *  Reads the catalog's project key under availableFieldsMutex_. */
    bool FieldCatalogLacksProjectScope() const;

    /** Start a background fetch of one Jira project's component options when one is allowed: not live
     *  yet, not in flight, not offline, not inside the failure backoff. Non-blocking; the HTTP and the
     *  lookup-cache write run on a worker, and the saved lists are loaded once per tracker. The
     *  components editor and cells call it instead of falling back to another project's list. True
     *  when this call changed the project's entry (a fetch started, or failed to start), so the caller
     *  re-reads it. */
    bool EnsureProjectComponentsLoaded(const std::string& projectKey);
    /** The components editor's Refresh: asks the tracker for `projectKey`'s components now, even while a saved
     *  list is still inside its lifetime or a failure backoff is pending. True when a fetch started. */
    bool RefreshProjectComponents(const std::string& projectKey);
    /** The tracker's own label names for a labels field of `projectKey` (LabelListCacheService): live or saved, with
     *  how fresh it is. Starts a background fetch when one is allowed, so
     *  call it while a labels list is open, not per closed cell. Never blocks. */
    LabelListLookup TrackerLabelsForProject(const std::string& projectKey) const override;

    /**
     * Per-issue tracker edit metadata: true if the field may be edited for this issue.
     *
     * For Jira, we handle special cases:
     * `status`: never allow direct edit via field editmeta (Jira does not list status
     * like a normal settable field; updates use transitions).
     * `priority`: if editmeta is loaded but omits `priority`, allow edit
     * (Jira omits it inconsistently).
     *
     * Returns true when editmeta is not loaded yet (optimistic) or for
     * non-Jira backends (e.g. Plane). After a failed editmeta fetch for an issue, returns false for fields not in the
     * bypass list.
     * @param fieldMeta optional catalog row for fieldId (avoids lookup; same as nullptr + catalog).
     */
    bool CanEditFieldForIssue(const std::string& issueId, const std::string& fieldId,
                              const TrackerField* fieldMeta = nullptr,
                              const std::string* issueTypeKeyOverride = nullptr) const;
    /// Same check against the tracker namespace `backendKey` and the given issue type, never the focused pane's
    /// (a pane-bound write, #2260). An empty `issueTypeKey` skips the per-issue-type fallback. Memory read only.
    bool CanEditFieldForIssueWithType(const std::string& backendKey, const std::string& issueId,
                                      const std::string& fieldId, const TrackerField* fieldMeta,
                                      const std::string& issueTypeKey) const;

    // Field-edit pipeline delegators — forward to `fieldEdit_` (FieldEditPipelineService, god-object
    // decomposition Phase 2). Every field edit is bound to the pane the user acted in (#2260).
    /// Edit one field of `issueId` in `target`'s pane: saved now, or queued and replayed on reconnect when
    /// the tracker is unreachable (Quality Pillar 6). The conflict base comes from that pane's ticket; the
    /// local update is applied on the UI thread. Blocks on the network while online — call it from a worker
    /// or a command thread (commands, MCP, Lua, Annotate).
    PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget& target, const std::string& issueId,
                                                     const TrackerField& field,
                                                     const std::vector<std::string>& values) override;
    /// The same for "assign this person": where an issue holds several assignees they are kept and `accountId` is
    /// added, elsewhere that person becomes the assignee.
    PendingActionSubmitResult AssignPersonOrQueue(const PendingActionTarget& target, const std::string& issueId,
                                                  const TrackerField& assigneeField, const std::string& accountId);
    /// The same edit queued offline with no network request (IAppTicketMutations; the bulk command's quit path).
    PendingActionSubmitResult QueueFieldEditWithoutSending(const PendingActionTarget& target,
                                                           const std::string& issueId, const TrackerField& field,
                                                           const std::vector<std::string>& values) override;
    PendingActionSubmitResult SubmitFieldEditWithBase(const PendingActionTarget& target, const std::string& issueId,
                                                      const TrackerField& field, const std::vector<std::string>& values,
                                                      const std::string& base, bool queueOnly) override;
    void SubmitFieldEditBatch(const PendingActionTarget& target, const TrackerField& field,
                              const std::vector<std::string>& values, const std::vector<std::string>& issueIds,
                              const std::function<void(std::size_t, PendingActionSubmitResult&&)>& onRow) override;
    /// Worker-safe commit-or-queue seam (FieldEditPipelineService::CommitOrQueue, Quality Pillar 6):
    /// queue-first while the tracker is offline, else network-first with a queue fallback. The types
    /// are only forward-declared here; callers include FieldEditPipelineService.h.
    FieldEditCommitOutcome CommitOrQueueFieldEdit(const FieldEditCommitRequest& req);
    /// Worker-safe: writes `req` to the offline queue without sending it (FieldEditPipelineService::
    /// QueueWithoutSending), for a save before the app is suspended. Failed, with Error set, when the queue cannot
    /// hold the field or the Read-only preference is on.
    FieldEditCommitOutcome QueueFieldEditRequestWithoutSending(const FieldEditCommitRequest& req);
    std::size_t FieldEditBulkChunkSize(const PendingActionTarget& target, const TrackerField& field,
                                       const std::vector<std::string>& values) const override;
    /// The same for many issues that get one value (FieldEditPipelineService::CommitBatchOrQueue). A quit stops the
    /// sending; the rest is queued. Worker only.
    void CommitFieldEditBatchOrQueue(const FieldEditBatchRequest& batch,
                                     const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow);
    /// Shutdown, UI thread (#2448): keep the grid edits a quit left unsent. ~AppController queues them on a worker
    /// once every commit worker is joined, so they replay on the next start. Returns the stash it replaces (empty
    /// unless a stash was already held).
    UnsentFieldEdits StashUnsentFieldEdits(UnsentFieldEdits edits);
    /// IAppTicketMutations (#2700): keep the rows of a field-edit job a quit destroyed unrun. ~AppController queues
    /// them after the grid's unsent edits, once every background worker is joined. Any thread; one leaf lock.
    void StashUnrunFieldEdits(UnrunFieldEditJob job) override;
    /// The same for a comment, worklog or create.
    void StashUnrunWrite(UnrunWrite write) override;
    std::shared_ptr<smatchet::cmd::SerialWorkLane> TicketWriteLane() override;
    /// Apply a saved or queued edit to `target`'s pane (UI thread; see FieldEditPipelineService).
    VoidResult ApplyFieldEditResult(const PendingActionTarget& target, const std::string& issueId,
                                    const FieldEditResult& result);
    /** Best-effort async warmup so edit controls can reflect per-issue permissions sooner. */
    void WarmIssueEditMetaAsync(const std::string& issueId);

    // Editmeta-cache delegators — forward to `editMeta_` (EditMetaCacheService, god-object
    // decomposition Phase 1). Signatures preserved verbatim from the pre-extraction surface; see
    // EditMetaCacheService.h for the issueTypeKeyOverride / configSnapshot contract and the
    // VoidResult (Ok / Err) semantics.
    VoidResult EnsureIssueEditMetaLoaded(const std::string& issueId, const std::string* issueTypeKeyOverride = nullptr,
                                         const TrackerConfig* configSnapshot = nullptr);
    VoidResult RefreshIssueEditMeta(const std::string& issueId, const std::string* issueTypeKeyOverride = nullptr);
    void InvalidateIssueEditMeta(const std::string& issueId);
    /// Same, for the tracker namespace `backendKey`: a pane's remote-change invalidation must not land in the
    /// focused pane's namespace.
    void InvalidateIssueEditMeta(const std::string& backendKey, const std::string& issueId);
    void PruneEditMetaCacheToActiveTickets();
    /** Post-sync warm: per-issue-type edit permissions (EditMetaCacheService) and each active project's
     * component options (ProjectComponentsCacheService); both load their saved copies first.
     * @param trackerCfgForWorker credentials/settings copy for background fetch (never ConfigManager::Load inside
     * worker). */
    void WarmIssueTypeEditMetaAtStartAsync(TrackerConfig trackerCfgForWorker);

    /// Issue-transitions delegators — forward to `transitions_` (IssueTransitionsCacheService). The lookup and the
    /// fetch ask `source`'s tracker: latch it from the pane the row belongs to (LatchPendingActionTargetForPane), so a
    /// split over two trackers never asks the focused pane's tracker about the other pane's rows (#2489).
    struct TransitionsLookup GetAvailableTransitionsForIssue(const TransitionsQuery& query,
                                                             const PendingActionTarget& source) const;
    void EnsureIssueTransitionsLoaded(const TransitionsQuery& query, const PendingActionTarget& source) const;
    void InvalidateIssueTransitions(const std::string& issueId);
    void InvalidateIssueTransitions(const std::string& backendKey, const std::string& issueId);

    Result<std::vector<TrackerUser>> FetchIssueWatchers(const std::string& issueKey) const override;
    /// FetchIssueWatchers with the error kind kept (Transport when the tracker is unreachable), so the
    /// watchers window can keep the list it has and say "offline" (Quality Pillar 6). Workers only.
    Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchersTyped(const std::string& issueKey) const;

    Result<TrackerIssueVotes> FetchIssueVotes(const std::string& issueKey) const override;
    /// FetchIssueVotes with the error kind kept, like FetchIssueWatchersTyped. Workers only.
    Result<TrackerIssueVotes, TrackerError> FetchIssueVotesTyped(const std::string& issueKey) const;

    Result<std::vector<TrackerUser>> SearchUsersByQuery(const std::string& query) const override;
    /// SearchUsersByQuery with the error kind kept (Transport when the tracker is unreachable), so a lookup can
    /// say "offline" instead of "no such user" (Quality Pillar 6). Blocks on the network: workers only.
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQueryTyped(const std::string& query) const;
    /// SearchUsersByQueryTyped bound to one pane: the focused pane is latched once and the search is refused
    /// (InvalidRequest, no request sent) unless its cache backend key equals `expectedCacheBackendKey` — the key
    /// the caller latched when it opened, and unless the configuration still names that Jira site. A focus change or
    /// a site switch between keystroke and send must not answer with another site's account ids, since a wrong id in
    /// a mention notifies the wrong person. Blocks on the network: workers only.
    Result<std::vector<TrackerUser>, TrackerError>
    SearchUsersForBackendTyped(const std::string& expectedCacheBackendKey, const std::string& query) const;
    bool FocusedBackendSupportsMentions() const override;
    /// The people behind `accountIds`, bound to one pane like SearchUsersForBackendTyped and refused the same way.
    /// Blocks on the network: workers only.
    Result<std::vector<TrackerUser>, TrackerError>
    FetchUsersByAccountIdsForBackendTyped(const std::string& expectedCacheBackendKey,
                                          const std::vector<std::string>& accountIds) const;

    /// issue-comments PR-A — off-UI read wrapper around
    /// `ITrackerCollaboration::FetchIssueComments`. Latches the focused backend,
    /// returns the backend-agnostic comment list on success. No read-only guard
    /// (pure read). `error()` carries the user-facing message on no backend / no
    /// collaboration support / backend error.
    Result<std::vector<TrackerIssueComment>> FetchIssueComments(const std::string& issueKey);

    /// FetchIssueComments with the backend's TrackerError kept (Quality Pillar 6): the comments
    /// modal tells a Transport failure (keep the saved thread, probe connectivity) from a
    /// permanent one. A missing backend / collaboration support is InvalidRequest. Worker-safe.
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueCommentsTyped(const std::string& issueKey);
    /// The same from `target`'s tracker, whichever pane is focused by the time the worker asks. Worker-safe.
    Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueCommentsTyped(const PendingActionTarget& target,
                                                                                   const std::string& issueKey);

    /// issue-comments fix (#1291, extended) — push a freshly-fetched comment thread into the
    /// cached ticket: the numeric `comments` count AND the flattened `comment` tooltip blob
    /// (FormatCommentBlob), so the grid Comments cell and its hover tooltip update after a
    /// modal fetch / post or a first-hover lazy fetch, without a full re-sync. The blob is
    /// built HERE, once per fetch — the grid cell only references the stored string per
    /// frame. UI-thread only (mirrors the optimistic-update path). No-op when both values
    /// are unchanged, unless `afterOwnPost`.
    /// `paneKey`: the cache key of the pane the thread was read for. Once the focused pane shows another site's or
    /// another Linear user's rows, the thread is dropped: the same issue key can be another issue there, and one user's
    /// answer is not saved among another's rows.
    /// `afterOwnPost`: the thread was read again because the user posted to it, so a sync or change check answered
    /// before the post does not take the comment away again.
    void UpdateCachedCommentsFromThread(const std::string& paneKey, const std::string& issueId,
                                        const std::vector<TrackerIssueComment>& comments, bool afterOwnPost = false);
    /// The same for the ticket in `target`'s pane; nothing is changed once that pane closed or switched tracker, or
    /// while the settings name another Linear user than its rows are of.
    void UpdateCachedCommentsFromThread(const PendingActionTarget& target, const std::string& issueId,
                                        const std::vector<TrackerIssueComment>& comments, bool afterOwnPost = false);

    /// Group names for `accountId` via the focused backend's ITrackerActivity. `error()` carries the
    /// user-facing message on no backend / no activity support / backend error. Off-UI (blocks on HTTP).
    Result<std::vector<std::string>> FetchUserGroupNames(const std::string& accountId) const;

    // --- Per-pane activity delegators (user-info-window Slice 3, plan item 15) ----------
    // The User Info window opens FROM a grid pane: each delegator resolves THAT pane's
    // backend (gridContexts_ lookup, falling back to the focused context for an unknown /
    // retired pane id) and null-checks its Activity() role — the FetchUserGroupNames guard
    // pattern, per-pane. The fetches block on HTTP — worker thread only (Pillar 2).
    // A fetch is refused when the settings name another site than the pane shows, and, with a `siteKey`
    // (PaneCacheBackendKey), when the pane or its fallback does not show that site: account ids and group names of
    // one site mean nothing, or someone else, on another (#2990). `cancelled` ends a fetch at any time, also before its
    // first request (see ITrackerActivity); a cancelled fetch is an error, but no failure to log.

    /// Whether `paneId`'s backend exposes the activity role (UI gates the window on this).
    bool PaneSupportsActivity(const std::string& paneId) const;

    /// Recent tracker activity for `accountId` via the pane's ITrackerActivity (see that
    /// header for the dayFrom/dayTo/projectScope and `progress` contracts).
    Result<std::vector<TrackerActivityEntry>>
    FetchPaneUserActivity(const std::string& paneId, const std::string& accountId, const std::string& dayFrom,
                          const std::string& dayTo, const std::string& projectScope, TrackerActivityProgress& progress,
                          const std::string& siteKey = std::string(),
                          const std::function<bool()>& cancelled = nullptr) const;

    /// Group names for `accountId` via the pane's ITrackerActivity: the account belongs to that pane's tracker,
    /// whatever pane has the focus by now (#3280),
    /// unless the pane has been closed: then the fallback above applies.
    Result<std::vector<std::string>> FetchPaneUserGroupNames(const std::string& paneId, const std::string& accountId,
                                                             const std::string& siteKey = std::string(),
                                                             const std::function<bool()>& cancelled = nullptr) const;

    /// Cancel the pane's in-flight FetchPaneUserActivity (safe from any thread; no-op
    /// when the pane has no activity role).
    void ClearPaneUserActivity(const std::string& paneId) const;

    /// Group-member lookup through the pane context's lazy GridContextGroupRoster cache
    /// (hit = no HTTP; miss = ITrackerActivity::FetchGroupMembers, then cached). `error()`
    /// carries the user-facing message on no backend / no activity support / backend error. `forceReload` asks the
    /// tracker again and replaces the cached answer.
    Result<std::vector<TrackerUser>> FetchPaneGroupMembers(const std::string& paneId, const std::string& groupName,
                                                           bool forceReload = false,
                                                           const std::string& siteKey = std::string(),
                                                           const std::function<bool()>& cancelled = nullptr);

  private:
    // DR6: shared_ptr (not unique_ptr) so off-UI-thread workers (Lua automation / MCP pool,
    // off-thread offline-queue create) can atomic_load a snapshot and hold the cache alive
    // across their whole use while the cache recreate swaps it. The recreate withdraws it on the UI thread
    // (std::atomic_exchange, so no UI code holds a raw pointer into it afterwards) and installs the new one from its
    // worker (std::atomic_store); every read goes through std::atomic_load. Mirrors
    // the ADR-0012 Backend atomic-swap pattern (GridLiveContext::Backend).
    std::shared_ptr<LocalCacheManager> Cache;
    std::unique_ptr<ITrackerBackendFactory>
        backendFactory_; ///< Lazy-initialized in `Initialize` if not pre-set via `SetBackendFactory`.
    // `Backend` moved into GridLiveContext (multi-grid Slice 1, ADR-0018) — access via
    // `focusedContext().Backend`, keeping the ADR-0012 atomic_load/atomic_store discipline.
    /// Defer-free graveyard (ADR 0012): a live tracker swap retires the OLD backend here
    /// instead of freeing it, so raw subobject pointers (Reader/Mutations/Connectivity)
    /// captured by in-flight workers before the swap stay valid. Drained only in
    /// `~AppController` (after `JoinBackgroundTasks` joins all workers). Tracker switches are
    /// rare user actions, so this holds at most a handful of small backend objects per session.
    std::mutex retiredBackendsMutex_;
    std::vector<std::shared_ptr<ITrackerBackend>> retiredBackends_;

    /// Shutdown/abort cancel token handed to each backend's Mutations() at create time
    /// (ITrackerIssueMutations::SetMutationCancelToken). Raised in `~AppController` BEFORE the bounded
    /// automation-worker join so an in-flight blocking tracker mutation (UpdateIssueFields) inside an
    /// automation job aborts promptly — the worker unwinds and the unconditional join() completes fast
    /// (no .detach). Mutation-path twin of the search-path cancel plumbing (#1529). Allocated once in
    /// the ctor; a single shared_ptr<atomic<bool>> shared across backend swaps.
    std::shared_ptr<std::atomic<bool>> automationShutdownCancel_;

    /// The one path into PendingActionQueueService::SubmitOrQueue. A send that was queued after failing
    /// on the network also schedules a connectivity probe (posted: the probe schedule is UI-thread state).
    PendingActionSubmitResult SubmitPendingAction(PendingActionKind kind, const PendingActionTarget& target,
                                                  const std::string& issueKey, const std::string& payloadJson);

  public:
    /// Retire a swapped-out backend into the defer-free graveyard (see `retiredBackends_`).
    /// Called by `GridContextDepsAdapter::SetBackend`. Thread-safe.
    void RetireBackend(std::shared_ptr<ITrackerBackend> old);

  private:
    /// UI thread: fills ctx's empty user roster from another live pane on the same site. False when none has one.
    bool CopyUsersFromSiblingPane_(GridLiveContext& ctx);
    /// Reads the saved user roster of ctx's site on a worker, for every pane of that site that has none.
    void SeedUsersFromStore_(GridLiveContext& ctx);
    /// The client each pane's latest activity scan runs on, so a cancel reaches it after the pane switched tracker.
    mutable std::mutex activityScansMutex_;
    mutable std::map<std::string, std::weak_ptr<ITrackerBackend>> activityScans_;

    /// Implements `IOfflineQueueDeps` + `ITicketSyncDeps`. Constructed eagerly in `Initialize`
    /// before `offlineQueue_` / the context's `ticketSync_` so they can capture an interface
    /// reference at construction time. The adapter never outlives this AppController (owned by
    /// it), and the `GridLiveContext&` it stores refers to the default context created in the
    /// constructor and destroyed only by ~AppController (declared below the adapter, so the
    /// context — and its TicketSyncService — is destroyed first).
    std::unique_ptr<GridContextDepsAdapter> depsAdapter_;
    /// Owns the offline-create / offline-field-edit replay queues and their dead-letter management.
    /// Constructed lazily in `Initialize`. Public AppController methods (`QueueCreateOffline`,
    /// `GetPendingCreates`, etc.) are thin delegators that forward to this service. See
    /// BACKLOG_CODE_REVIEW.md §1.7 / §7 item 12.
    std::unique_ptr<OfflineQueueService> offlineQueue_;
    /// Owns the pending-action queue (comments, worklogs and watches) saved while the tracker is
    /// unreachable. Constructed next to `offlineQueue_` in `Initialize`, on the same deps adapter.
    std::unique_ptr<PendingActionQueueService> pendingActions_;
    /// Owns the per-issue + per-issue-type editmeta cache (`editMetaMutex_` + its three
    /// containers) and the load/refresh/invalidate/prune/warm methods. Constructed eagerly in
    /// `Initialize` after `depsAdapter_`. Public AppController methods (`CanEditFieldForIssue`,
    /// `EnsureIssueEditMetaLoaded`, etc.) are thin delegators forwarding to this service. See the
    /// AppController god-object decomposition plan (Phase 1).
    std::unique_ptr<EditMetaCacheService> editMeta_;
    /// Owns the per-issue transitions cache (issueTransitionsMutex_ + its containers) and the
    /// load/invalidate/query methods. Constructed eagerly in `Initialize` after `editMeta_`
    /// (FieldEditPipelineService calls InvalidateIssueTransitions after a field edit). Public
    /// AppController methods (GetAvailableTransitionsForIssue, EnsureIssueTransitionsLoaded,
    /// InvalidateIssueTransitions) are thin delegators forwarding to this service. Mirrors the
    /// EditMetaCacheService decomposition pattern. MUST be declared before `fieldEdit_` since
    /// FieldEditPipelineService holds a reference to it.
    std::unique_ptr<IssueTransitionsCacheService> transitions_;
    /// Owns the per-project component options (one KeyedLookupCache keyed by tracker and project, saved
    /// to the lookup cache for offline use). Constructed eagerly in `Initialize` on the focused-pane deps
    /// adapter; GetComponentOptionsForProject / EnsureProjectComponentsLoaded forward to it, and the
    /// post-sync warm (WarmIssueTypeEditMetaAtStartAsync) warms it next to the editmeta cache.
    std::unique_ptr<ProjectComponentsCacheService> components_;
    /// Owns the tracker's own label lists (per site or per project, saved for offline use) behind
    /// TrackerLabelsForProject. Constructed eagerly in `Initialize` on the focused-pane deps adapter.
    std::unique_ptr<LabelListCacheService> labelLists_;
    /// Owns the field-edit network pipeline (SubmitFieldEdit / SubmitFieldEditNetworkOnly /
    /// TryPrepareOfflineFieldEdit / ApplyFieldEditResult + their branch helpers). Constructed
    /// eagerly in `Initialize` after `editMeta_` and `transitions_` (it holds an
    /// `EditMetaCacheService&` and an `IssueTransitionsCacheService&`, declared after both so it
    /// destructs first). Public AppController field-edit methods are thin delegators forwarding to
    /// this service. See the AppController god-object decomposition plan (Phase 2).
    std::unique_ptr<FieldEditPipelineService> fieldEdit_;
    /// GLOBAL singleton owning the tracker connectivity-probe FSM (probe state + recovery latch +
    /// the live ticket-sync warning + the per-frame offline banner formatter). Constructed eagerly
    /// in `Initialize` after `depsAdapter_`; every per-pane adapter forwards its connectivity writes
    /// into this one instance (N writers, one service). Public AppController connectivity methods are
    /// thin delegators forwarding here. See the god-object decomposition plan (Phase 3).
    std::unique_ptr<ConnectivityMonitorService> connectivity_;
    /// Owns the attachment-open + GitHub app-update logic (ShowAttachmentCollection / OpenAttachment /
    /// OpenAttachmentInSystemViewer / DownloadAttachmentForPreview + GetAppVersion /
    /// GetGitHubReleaseRepo / CheckForAppUpdate / DownloadAndLaunchInstallerUpdate). Constructed
    /// eagerly in `Initialize` after `depsAdapter_`. Public AppController methods are thin delegators
    /// forwarding here. See the AppController god-object decomposition plan (Phase 4).
    std::unique_ptr<AttachmentAppUpdateService> attachmentAppUpdate_;
    /// Default pane id ("main" — matches ConfigManager_Panes bootstrap). The default
    /// context is PERMANENT: created in the constructor, never retired (offlineQueue_
    /// holds a deps-adapter reference chain into it), so focusedContext() fallback and
    /// every delegator stay valid for the controller's whole lifetime.
    static const std::string kDefaultPaneId;
    /// PANE-FROZEN deps adapters, one per live pane INCLUDING the default one (`depsAdapter_`
    /// above is the separate focus-following adapter the process-wide services use). Each pane's
    /// TicketSyncService must keep talking to the context it was created for even while another
    /// pane holds focus. Declared BEFORE `gridContexts_` so each context (whose TicketSyncService
    /// teardown joins the sync worker and may call back into its deps) is destroyed BEFORE the
    /// adapter it references.
    std::map<std::string, std::unique_ptr<GridContextDepsAdapter>> paneAdapters_;
    /// Per-pane live engine bundles (backend + TicketSyncService + ActiveTickets snapshot +
    /// field catalog; see GridLiveContext.h), keyed by GridPane id. Visibility-driven
    /// lifecycle (multi-grid Slice 3, plan item 17): visible pane → EnsurePaneContextLive;
    /// pane not drawn → no new syncs; hidden past the grace window → retired (backend to the
    /// ADR-0012 graveyard) by TickAllContexts. The kDefaultPaneId entry is permanent.
    std::map<std::string, std::unique_ptr<GridLiveContext>> gridContexts_;
    /// Guards the STRUCTURE of gridContexts_ (find / emplace / erase / iterate), distinct from
    /// the per-context content mutexes (groupRoster.rosterMutex_, activeTicketsMutex_,
    /// fieldCatalog.availableFieldsMutex_) which guard a single context's payload. Issue #1457:
    /// the User Info worker (FetchPaneGroupMembers / FetchPaneUserActivity off std::async) resolves
    /// a context by id concurrently with the UI thread's retire-erase / EnsurePaneContextLive
    /// emplace, so every off-UI-thread map access takes this mutex. Lock ordering is map-mutex
    /// OUTERMOST then a per-context mutex; the worker snapshots the raw pointer under this mutex and
    /// releases it BEFORE taking the per-context mutex, so it never holds both at once.
    mutable std::mutex gridContextsMutex_;
    /// `paneId`'s own live context, or null; any thread. The lock is released before the return, so no caller holds it
    /// with a per-context mutex. Off the UI thread the pane can be retired by then: its context stays alive (ADR-0012).
    GridLiveContext* FindPaneContext_(const std::string& paneId) const;

    /// The context global actions target (permanent focused-pane semantics, ADR-0018).
    /// Cached raw pointer (focused-pane lookups sit under per-frame delegators — keep O(1));
    /// re-pointed by SetFocusedPane / EnsurePaneContextLive / context retirement, and falls
    /// back to the permanent default context when the focused pane has no live context
    /// (design addendum § 6.2).
    GridLiveContext& focusedContext() { return *focusedContextPtr_.load(); }
    const GridLiveContext& focusedContext() const { return *focusedContextPtr_.load(); }
    /// `paneId`'s live context, falling back to focusedContext() when the pane has none
    /// (unknown id / retired mid-flight). Never null — the default context is permanent.
    GridLiveContext& paneContextOrFocused_(const std::string& paneId);
    const GridLiveContext& paneContextOrFocused_(const std::string& paneId) const;
    /// `paneId`'s backend for a worker thread (Issue #1457): found as paneContextOrFocused_ does, but under
    /// gridContextsMutex_, and latched after that is released. The latch (ADR-0012) is all the caller carries across
    /// its blocking call. Its client may be null.
    LatchedBackend latchPaneBackendOffUi_(const std::string& paneId) const;
    /// Ticket ids held by every live context OTHER than `self` that shares `self`'s cache
    /// backend key. Keeps the row of an issue one
    /// pane learned is deleted while a sibling pane still displays it (the SQLite
    /// cache is one shared backend-keyed namespace, ADR-0018 decision 4, while each pane syncs
    /// its own query). Follows the issue-#1457 lock order: snapshot the context pointers under
    /// gridContextsMutex_, release it, THEN take each per-context activeTicketsMutex_.
    std::vector<std::string> CollectTicketIdsRetainedByOtherContexts(const GridLiveContext& self) const;
    /// The ids the live panes of `backendKey`'s site show, `except` left out. `existing`, when not empty, names the
    /// panes that count. Any thread.
    std::vector<std::string>
    CollectTicketIdsShown_(const std::string& backendKey, const GridLiveContext* except,
                           const std::set<std::string>& existing = std::set<std::string>()) const;
    /// The same plus the ids every other pane recorded. Any thread.
    std::vector<std::string> CollectTicketIdsHeld_(const std::string& backendKey, const GridLiveContext* except) const;
    /// The panes that exist: those the saved panes file names, and the live ones that have a tab. Empty when the file
    /// does not say. Takes gridContextsMutex_, so no lock may be held.
    std::set<std::string> existingPaneIds_(const PersistentPanesFile& panes) const;
    /// Published roster snapshot of every LIVE context, across all cache namespaces. Backs the
    /// editmeta-cache prune: that cache is process-wide, so pruning it to ONE pane's snapshot
    /// evicts entries the other panes' open editors still need. Returns shared_ptr snapshots (not
    /// ids) because the prune also unions the issue-type keys off each ticket.
    std::vector<std::shared_ptr<const std::vector<CachedTicket>>> CollectActiveTicketSnapshotsAcrossContexts() const;
    /// --- Per-pane owned-ticket-id sets (multi-pane cache scoping) --------------------------
    /// The SQLite cache is ONE backend-keyed namespace shared by every pane (ADR-0018 decision
    /// 4), so `GetAllTickets(backendKey)` returns the union of all panes' queries. These record
    /// which ids each pane's own sync actually kept, so a namespace-wide read can be filtered
    /// back down to the pane that asked. Keyed `backendKey + '\n' + paneId`; survives LRU
    /// eviction of a hidden pane's context (the context is gone but its rows are still in the
    /// shared cache and count as in use), and tombstoned on 30 s
    /// retirement via ForgetPaneOwnedTicketIds. Thin forwarders onto the header-only store, which
    /// owns the (innermost) lock and is where the state machine is unit-tested.
    void SetPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                               const std::vector<std::string>& ids);
    /// The tracker's accepted answer for the pane is no rows: records an empty set and saves it empty, so a restart
    /// shows nothing instead of the pane's last non-empty set (#3006). Any thread.
    void RecordPaneOwnsNothing_(const std::string& backendKey, const std::string& paneId);
    /// False = this pane has NEVER recorded a set (the caller falls back to what the other
    /// panes of the site hold, or to the whole namespace when none has a set). True with an empty `outIds` = a
    /// retired-and-revived pane, which must not fall back to it (issue #2063).
    bool TryGetPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                                  std::vector<std::string>& outIds) const;
    /// Atomic single-id append (issue #2050) — re-reads the entry under the store's lock, so a
    /// concurrent PublishOwnedTicketIds is extended rather than clobbered by a stale copy.
    /// No-op (false) when the pane has no recorded set yet.
    bool AddPaneOwnedTicketId(const std::string& backendKey, const std::string& paneId, const std::string& id);
    /// Subtract specific ids from one pane's recorded set without disturbing the rest — used when
    /// a 404 reconcile purges cache rows, so the set stops whitelisting (and pinning) dead ids.
    void DropPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                                const std::vector<std::string>& ids);
    /// Keyed by pane id ACROSS every backend key: a pane that switched tracker kind filed its set
    /// under the key live at publish time, not the one live at retirement (issue #2049).
    void ForgetPaneOwnedTicketIds(const std::string& paneId);
    /// Owns the innermost lock in the hierarchy — never take gridContextsMutex_ or a per-context
    /// mutex while inside one of its methods.
    smatchet::PaneOwnedTicketIdStore paneOwnedTicketIds_;

    /// --- Owned id sets across restarts (cache-hardening RP-4, AppController_PaneOwnedPersist.cpp) ----------------
    /// Each pane's owned id set (the ids its own syncs admitted, never the change monitor's session-only tracked set)
    /// is saved as `lookup_cache` rows of kind `pane_owned_ids`, one per (backend key, pane id), and restored once per
    /// process by one blocking restore across every backend. Set/Add/Drop/Forget mark the pane Changed, Erase marks
    /// it Erased. The saved rows keep the pane's last non-empty set under the backend key its latest Set published
    /// under (an emptying Set and a retirement keep it; a Drop removes the dropped ids from it, and a Drop that empties
    /// the set, or an accepted empty answer of the tracker, saves an empty set under that key: a restart then shows
    /// nothing in the pane, not every pane's rows).
    /// Lock order: paneOwnedRestoreMutex_ -> paneOwnedDirtyMutex_ -> the store's mutex (innermost). Every store change
    /// the saved rows follow runs under paneOwnedDirtyMutex_ together with its mark, so a restore or a drain never
    /// sees one without the other. The connection guard is taken under paneOwnedRestoreMutex_ only, never under
    /// paneOwnedDirtyMutex_.
    enum class PaneOwnedDirtyReason { Changed, Erased };
    /// A saved set, shared between paneOwnedSaved_ and a drain's write so neither copies the ids under the lock.
    using PaneOwnedIdsPtr = std::shared_ptr<const std::vector<std::string>>;
    /// Worker thread (blocks while another thread restores). One-shot: loads every saved set, seeds the store with
    /// each one the pane does not hold yet (SeedIfAbsent) and settles; a row it skips (unreadable, empty, or of a
    /// pane erased before the restore ran) is deleted by the drain that follows. Returns at once once settled; does
    /// nothing (and stays unsettled) while there is no cache, the cache is a session-only one, or the read fails: a
    /// failed read is retried by the next caller, and until then the row clean-up and writes keep waiting.
    void EnsurePaneOwnedIdsRestored_();
    /// Any thread, from a cache publish or a finished sync: runs EnsurePaneOwnedIdsRestored_ on a worker when
    /// it is still owed (one launch at a time). Once settled it posts the persist drain instead, so marks a withdrawn
    /// cache or a failed write left behind are written to the cache now in place.
    void LaunchPaneOwnedRestore_();
    /// Any thread: queues every pane with a saved set for rewriting, after the cache file was replaced (recreate)
    /// or reopened from a session-only start, so the file holds what the panes own now.
    void MarkAllPaneOwnedDirty_();
    /// Caller holds paneOwnedDirtyMutex_. Queues `paneId` for the persist drain; an erase also drops its saved sets.
    void NotePaneOwnedDirtyLocked_(const std::string& paneId, PaneOwnedDirtyReason reason);
    /// Caller holds paneOwnedDirtyMutex_: a Changed mark, keeping `emptiedFrom` (the non-empty set the change just
    /// emptied under `backendKey`, if any) as the pane's last non-empty set there.
    void NotePaneOwnedChangedLocked_(const std::string& paneId, const std::string& backendKey,
                                     std::vector<std::string>&& emptiedFrom);
    /// Caller holds paneOwnedDirtyMutex_: a Changed mark for a Drop of `dropped` under `backendKey`, which also
    /// removes those ids from the saved set there. When the drop emptied the store's set (`emptiedStore`), the pane
    /// saves an empty set under that key, whatever older set paneOwnedSaved_ held (one the drain had not replaced
    /// yet, or the file's row a later restore would bring back), so a restart restores a pane that shows nothing.
    void NotePaneOwnedDroppedLocked_(const std::string& paneId, const std::string& backendKey,
                                     const std::vector<std::string>& dropped, bool emptiedStore);
    /// Caller holds paneOwnedDirtyMutex_: a Set under `backendKey` makes it the pane's live key; the saved sets under
    /// every other key are dropped, so a pane that moved to another site stops restoring (and pinning) the old one.
    void NotePaneOwnedLiveKeyLocked_(const std::string& paneId, const std::string& backendKey);
    /// Caller holds paneOwnedDirtyMutex_: moves every non-empty set of `current` into paneOwnedSaved_[paneId], except
    /// a set under a key other than the pane's live key (when it has one).
    void MergeNonEmptyPaneOwnedLocked_(const std::string& paneId,
                                       std::map<std::string, std::vector<std::string>>&& current);
    /// Posts one drain to paneOwnedPersist_ unless one is queued already, and only once the restore has settled.
    void PostPaneOwnedPersistDrain_();
    /// paneOwnedPersist_ task body (worker): writes every pane marked dirty, newest state, one transaction each. A
    /// pane whose write fails is marked again (it is retried by the next post: a mark, a cache publish, a flush).
    void DrainPaneOwnedPersist_();
    /// Whether the clean-up of old rows may trust the owned id sets: the restore has settled, or the cache is a
    /// session-only one (nothing durable to restore). Any thread.
    bool PaneOwnedIdsKnown_() const;
    /// Held for the whole restore, so a refresh worker that needs the restored sets waits for it (the blocking gate).
    std::mutex paneOwnedRestoreMutex_;
    /// True once the restore read a durable cache. Read lock-free by the row clean-up and the drain post.
    std::atomic<bool> paneOwnedRestoreSettled_{false};
    /// A restore launched by LaunchPaneOwnedRestore_ has not finished (or been dropped) yet.
    std::atomic<bool> paneOwnedRestoreLaunched_{false};
    /// A drain is posted and has not started yet (coalesces the marks of a burst into one drain).
    std::atomic<bool> paneOwnedDrainQueued_{false};
    struct PaneOwnedDirty {
        bool ClearSaved = false; ///< erased since the last drain: a restore must not seed the old pane's rows
    };
    /// Guards paneOwnedDirty_ and paneOwnedSaved_. Taken before the store's lock, never under it.
    std::mutex paneOwnedDirtyMutex_;
    std::map<std::string, PaneOwnedDirty> paneOwnedDirty_; ///< pane id -> what its next drain must do
    /// pane id -> backend key -> the last NON-EMPTY set written (or restored) for it: what the saved rows hold. A
    /// null entry means nothing is saved under that key (a Drop emptied the set): the drain writes no row for it, and
    /// the restore does not put the file's older row back in its place.
    std::map<std::string, std::map<std::string, PaneOwnedIdsPtr>> paneOwnedSaved_;
    /// pane id -> the backend key its latest Set this session published under. Guarded by paneOwnedDirtyMutex_.
    std::map<std::string, std::string> paneOwnedLiveKey_;
    /// SetPaneOwnedDrainAfterSnapshotHookForTest; empty in production.
    std::function<void(const std::string& paneId)> paneOwnedDrainAfterSnapshotForTest_;
    /// SetPaneOwnedRestoreLaunchCounterForTest's counter; null in production.
    std::shared_ptr<std::atomic<std::uint32_t>> paneOwnedRestoreLaunchCounterForTest_;
    /// SetPaneSeedReadHookForTest; empty in production.
    std::function<void(const std::string& paneId, const std::vector<CachedTicket>& seed)> paneSeedReadForTest_;
    /// SetPaneRereadHookForTest; empty in production.
    std::function<void(const std::string& paneId)> paneRereadForTest_;
    /// SetPaneKickApplyHookForTest; empty in production.
    std::function<void(const std::string& paneId)> paneKickApplyForTest_;
    /// Shared body of the RefreshLocalData paths (issue #1081): null = unchecked UI-thread
    /// refresh; non-null = drop the replace (under ctx.activeTicketsMutex_) when ctx's
    /// backendGeneration_ no longer matches the captured value. `ctx` MUST be the context the
    /// generation was captured from — callers latch it once and do
    /// capture + check + apply on the SAME context. Worker-safe: a reference latched before
    /// retirement stays valid via the retiredContexts_ husk graveyard (until ~AppController).
    /// The full-table cache read runs OUTSIDE the mutex; only the re-check + swap-in lock it.
    /// `savedId` (empty = none) is a ticket id that must survive the pane-scoping filter even
    /// though this pane's last recorded sync set predates it — the row UpdateTicket just saved.
    /// `rostersBeforeRead` (null = not asked) is the pane's `syncRostersRecorded_` from before the call: the rows of a
    /// sync that runs meanwhile then win over the saved copies, every other row on screen stays too, and when a sync
    /// ended since, nothing is changed and false is returned, for the caller to read again. True in every other case.
    bool RefreshLocalDataCheckedImpl_(GridLiveContext& ctx, const std::uint64_t* capturedBackendGeneration,
                                      const std::string& savedId = std::string(),
                                      const std::uint64_t* rostersBeforeRead = nullptr);
    /// CreateIssueAsync / CreateOrQueueIssueAsync body; `queueOnNetworkFailure` selects the latter.
    std::future<IssueCreateResult> LaunchIssueCreate_(const IssueDraft& draft, smatchet::ui::CancelToken cancel,
                                                      bool queueOnNetworkFailure);
    /// Makes the staging tickets and the platform clipboard source, once, right after the staging store.
    void InitAttachmentStagingTickets_();
    /// Runs `submit` on the pending-action service ("still starting" without one) and asks for a connectivity probe
    /// when it queued after a network failure.
    PendingActionSubmitResult
    SubmitThroughPendingActions_(const std::function<PendingActionSubmitResult(PendingActionQueueService&)>& submit);
    /// UpdateTicket's body for `ctx`, gated on `capturedGeneration` (the #1081 capture-then-check). Patches
    /// the row in memory at once and queues the SQLite save (then the saved row's apply to the grid) on `ticketSaves_`.
    /// `userEdit` false: `ticket` only gained what was read from the tracker, so a sync's newer row still replaces it.
    /// `queued`: the edit waits in the offline queue, so the tracker does not have it yet.
    void UpdateTicketInContext_(GridLiveContext& ctx, std::uint64_t capturedGeneration, const CachedTicket& ticket,
                                bool userEdit = true, bool queued = false);
    /// Replace the row with `ticket.id` in ctx's grid, unless the pane switched tracker or the row is gone.
    /// Records the edit in ctx's refresh gate and returns its number there (0: nothing recorded).
    std::uint64_t PatchActiveTicketInPlace_(GridLiveContext& ctx, std::uint64_t capturedGeneration,
                                            const std::string& capturedKey, const CachedTicket& ticket, bool userEdit,
                                            bool queued);
    /// What ReadPaneRosterFromCache_ read: the pane's rows, and whether the pane had a recorded owned-id set.
    struct PaneRosterReadResult {
        std::vector<CachedTicket> Rows;
        bool HadOwnedSet = false;
    };
    /// Worker: the rows pane `paneId` shows from `cache` under `cacheKey`. A recorded owned-id set (looked up once)
    /// reads exactly those ids, plus `admitId` (empty = none), in the recorded order; for a pane that was retired these
    /// include the ids it held then (#2980); an EMPTY set with no `admitId` reads nothing (issue #2063); no recorded
    /// set reads what the other panes of the site hold plus `shownWithoutSet`, and the whole namespace only when no
    /// pane has a set (a cold start). Throws what the cache throws.
    /// For a view that names its issues (`rule`) it reads those and nothing else, whatever is recorded.
    PaneRosterReadResult
    ReadPaneRosterFromCache_(LocalCacheManager& cache, const std::string& cacheKey, const std::string& paneId,
                             const std::string& admitId, const smatchet::sync::PaneRowRule& rule,
                             const std::vector<std::string>& shownWithoutSet = std::vector<std::string>()) const;
    /// UI thread: from here on `ctx` shows only rows that pass the rule of the view in `cfg`. When that view or the one
    /// before names its issues, the rows that do not belong leave at once and the saved ones are read on a worker.
    void applyAskedView_(GridLiveContext& ctx, const TrackerConfig& cfg);
    /// The rule for reading cached rows into `ctx`, never null. Before the first sync request it is that of the pane's
    /// saved view, read from the config files; the UI thread does not read them and gets the rule that passes every
    /// row.
    std::shared_ptr<const smatchet::sync::PaneRowRule> paneRowRule_(const GridLiveContext& ctx) const;
    /// Worker (`ticketSaves_`), after `ticket` was written under `capturedKey`: puts the saved row into ctx's roster
    /// in memory (replacing it, or appending it when the pane did not show it) and records it in the refresh gate's
    /// overlay, so a wholesale read that started before the save cannot bring the older row back. Dropped when the
    /// pane's backend generation moved since `capturedGeneration`.
    /// `edit` is the number PatchActiveTicketInPlace_ gave it: once a later edit of the ticket is on screen the roster
    /// row stays as it is, and only the owned id is recorded. A row read from the tracker passes 0, so any edit still
    /// waiting for its save stays on screen. `onlyIfShown`: a pane without the row is left alone.
    /// `userEdit` as for UpdateTicketInContext_: false neither replaces a shown row of another tracker
    /// version nor adds one that is not shown.
    void ApplySavedRowToPane_(GridLiveContext& ctx, std::uint64_t capturedGeneration, const std::string& capturedKey,
                              const CachedTicket& ticket, std::uint64_t edit, bool onlyIfShown = false,
                              bool userEdit = true);
    /// Worker (`ticketSaves_`): write `ticket` under `capturedKey` into the cache it was queued against, then apply
    /// the saved row to ctx's roster (ApplySavedRowToPane_).
    void SaveTicketThenRefresh_(GridLiveContext& ctx, std::uint64_t capturedGeneration, const std::string& capturedKey,
                                const CachedTicket& ticket, const std::weak_ptr<LocalCacheManager>& queuedCache,
                                std::uint64_t edit, bool userEdit);
    /// ITicketSyncDeps::ResaveShownRows for `ctx`: queues a save of the rows it shows then for `ids` on `ticketSaves_`,
    /// behind the edits already waiting there. Any thread, without the roster lock held. Dropped when the pane switched
    /// tracker, was retired or the cache was replaced: the next sync then repairs the row.
    void ResaveShownRows_(GridLiveContext& ctx, const std::vector<std::string>& ids);
    /// The live context `target` was latched from, or null when that pane was retired or switched tracker
    /// since (its backend generation moved). Any thread: the map is read under gridContextsMutex_, and a
    /// context is never freed while the app runs (retired ones become husks).
    GridLiveContext* liveContextForTarget_(const PendingActionTarget& target) const;
    /// Show rows that were just saved in the cache in `target`'s pane: `ids` join the ids that pane owns (its reads are
    /// limited to those, #2982), then the pane is read again. Nothing happens when the pane was closed or switched
    /// tracker since `target` was latched: the rows stay cached. A worker only (reads SQLite).
    void ShowSavedTicketsInPane_(const PendingActionTarget& target, const std::vector<std::string>& ids);
    /// IFieldEditDeps backing (via GridContextDepsAdapter): `target`'s pane tickets / optimistic update.
    /// A script or command that shows the rows asks TicketsSnapshotForScript, which hides those of a Linear user the
    /// settings no longer name. The edits do not: a write goes to the account its target was latched with.
    std::shared_ptr<const std::vector<CachedTicket>> TicketsSnapshotForTarget_(const PendingActionTarget& target) const;
    void UpdateTicketForTarget_(const PendingActionTarget& target, const CachedTicket& ticket, bool queued);
    /// SubmitFieldEditOrQueue / QueueFieldEditWithoutSending body: build the request from `target`'s pane, commit or
    /// (queueOnly) only queue it, then apply a saved or queued edit locally on the UI thread.
    PendingActionSubmitResult SubmitFieldEdit_(const PendingActionTarget& target, const std::string& issueId,
                                               const TrackerField& field, const std::vector<std::string>& values,
                                               bool queueOnly, const std::string* base = nullptr);
    /// Its second half, for a request that is already built.
    PendingActionSubmitResult CommitAndApplyFieldEdit_(const FieldEditCommitRequest& req, bool queueOnly);
    /// Turns an edit's outcome into the caller's result, and applies a saved or queued value on the UI thread.
    PendingActionSubmitResult FinishFieldEditSubmit_(const PendingActionTarget& target, const std::string& issueId,
                                                     const std::string& fieldId, FieldEditCommitOutcome&& outcome);
    /// The commit request for that edit: `target` (the focused pane's when it names none) and the conflict base and
    /// estimate / issue-type snapshots from the ticket as that pane shows it. Any thread.
    FieldEditCommitRequest BuildFieldEditRequest_(const PendingActionTarget& target, const std::string& issueId,
                                                  const TrackerField& field,
                                                  const std::vector<std::string>& values) const;
    /// ~AppController, after JoinBackgroundTasks: queue the grid's unsent edits (#2448), then the rows of every
    /// field-edit job a quit destroyed unrun (#2700) and the other unrun writes (#2826), on one joined worker.
    void QueueUnsentFieldEditsAfterJoin_();
    /// That queueing's second half: the rows of `jobs`, in order, through QueueUnsentFieldEdits. A row that cannot be
    /// built is logged and lost on its own. Returns how many were queued. Worker.
    std::size_t QueueUnrunFieldEditJobs_(const std::vector<UnrunFieldEditJob>& jobs);
    /// Re-resolve focusedContextPtr_ from focusedPaneId_ (default-context fallback).
    void refreshFocusedContextPtr_();
    /// Atomic: workers (MCP / Lua / replay) read focusedContext() while the UI thread
    /// re-points it on a pane-focus switch. The pointee outlives any latched read — retired
    /// contexts park as defer-free husks in retiredContexts_ until ~AppController.
    std::atomic<GridLiveContext*> focusedContextPtr_{nullptr};
    std::string focusedPaneId_;
    /// Defer-free husks of retired pane contexts (sync torn down, tickets cleared, backend
    /// moved to retiredBackends_) — the ADR-0012 graveyard pattern applied to contexts so a
    /// worker that latched focusedContextPtr_ pre-switch never dereferences freed memory.
    std::vector<std::unique_ptr<GridLiveContext>> retiredContexts_;

  public:
    /// UI thread, pane-CREATION path. Erase every owned-ticket-id record for `paneId`, tombstone
    /// included — the counterpart to the private ForgetPaneOwnedTicketIds, which deliberately
    /// LEAVES a tombstone at retirement so a revived pane renders empty rather than inheriting
    /// the namespace-wide cold-start seed.
    /// Public because the pane-creation chokepoint lives in the UI layer
    /// (SmatchetGridPaneWindows::ApplyPaneAddAndCloseRequests), and because pane ids are
    /// RECYCLED: GenerateUniquePaneId hands back the lowest unused id, so a new pane routinely
    /// lands on a closed pane's id. Without this it inherits that pane's tombstone, is denied its
    /// cold-start seed, and stays blank until a non-empty full sync completes — never, if the
    /// user is offline or the tracker is down.
    void ErasePaneOwnedTicketIds(const std::string& paneId);
    /// Records `ids` as the rows a pane created this frame shows before its first sync answers: its cache seed
    /// then reads exactly those cached rows, never the whole site's (the cold-start seed of a pane with no
    /// recorded set). For a pane opened for known issue keys (the Jira link gesture). `paneKey` is the pane's
    /// tracker kind; it is resolved to the site and account `cfg` names, the key the pane's sync stamps. A
    /// context a closed pane left under this recycled id is reset first, so its rows never show in the new
    /// pane. Call after ErasePaneOwnedTicketIds, before the pane first draws. Does nothing for an empty list.
    void SeedNewPaneOwnedTicketIds(const std::string& paneId, const TrackerConfig& cfg, const std::string& paneKey,
                                   const std::vector<std::string>& ids);

    // --- Multi-grid Slice 3: visibility-driven context lifecycle (plan item 17) ---------
    /// UI thread. Record which pane drives global actions; falls back to the default
    /// context when that pane has no live context yet.
    void SetFocusedPane(const std::string& paneId);
    /// UI thread. Ensure a live GridLiveContext exists for `paneId` (constructs the
    /// per-context deps adapter + TicketSyncService on first sight — backend instantiation
    /// happens inside the first sync's SwapBackendIfTrackerChanged, which runs on the UI
    /// thread when the sync starts and bumps the context's backend generation) and
    /// stamp it visible this frame. A brand-new context whose `backendKey` matches the
    /// default context's gets the default's field catalog copied in (one-time, pane-show —
    /// duplicate/same-backend panes render dropdowns immediately instead of raw values).
    /// Returns the context (never null after return).
    /// Reads the saved settings for a pane seen for the first time, so a draw path passes its own `cfg` instead.
    GridLiveContext* EnsurePaneContextLive(const std::string& paneId, const std::string& backendKey) override;
    /// Same, with the site of a new pane taken from `cfg`: no settings or secrets are read from disk (#3094).
    GridLiveContext* EnsurePaneContextLive(const std::string& paneId, const std::string& backendKey,
                                           const TrackerConfig& cfg);
    /// UI thread. One-shot per context generation: kick the pane's FIRST sync against its
    /// own (config, views) pair. The smatchet_views.json bucket load runs on a worker
    /// (Pillar 2 — no disk I/O on the UI thread), then hops back via mainThreadDispatcher
    /// to start the sync on the pane's own TicketSyncService.
    void EnsurePaneLiveSyncStarted(const std::string& paneId, const TrackerConfig& paneCfg, const std::string& viewId);
    /// UI thread. True when `paneId` has a live GridLiveContext whose own first sync was
    /// already kicked (EnsurePaneLiveSyncStarted latch). Consumed by the pane-focus-switch
    /// path: a sync-live pane's data is already fresh from its OWN context, so adopting its
    /// view on focus must not kick a redundant SyncWithBackend (Slice-3 follow-up).
    bool IsPaneSyncLive(const std::string& paneId) const;
    /// UI thread. After the active Jira site switched to the one `cfg` names (#2446), or the workspace of the Linear
    /// API key changed or became known (#3421): re-arm the first-sync latch of every Jira or Linear pane context still
    /// on another site, account or workspace, so the frame loop syncs it again on the active one. The Jira client sends
    /// every request to the active site, so until it does such a pane shows one site's rows while its writes reach the
    /// other. The sync's backend swap replaces its rows with the active site's cached ones; no rows or snapshots are
    /// cleared here. The focused context is left out when `skipFocused` (the caller syncs it itself); a hidden pane
    /// syncs when it is shown. Returns how many contexts were re-armed.
    ///
    /// Race guards (#2446 follow-up): a pane whose last kick named another site is re-armed too, even while its stamp
    /// already names the active one (a fresh pane, or A -> B -> A with B's sync queued), and every re-arm advances the
    /// pane's sync-kick epoch so a kick prepared for another site is dropped at apply. A non-focused pane on another
    /// site has its in-memory field catalog reset, and a catalog request (stored, parked or in flight) for another site
    /// is superseded. The saved snapshots are untouched.
    std::size_t ResyncPanesOffActiveSite(const TrackerConfig& cfg, bool skipFocused);
    /// UI thread. The JQL the pane context's most-recent kicked sync used (empty when the
    /// pane has no live context or its sync failed — the session-end deps hook clears it).
    /// The focus-switch path compares it against the adopted view's saved JQL: a mismatch
    /// (view edited after the context synced, or a failed first sync) re-kicks instead of
    /// adopting stale rows (review MEDIUM-1/2).
    std::string GetPaneLastSyncedJql(const std::string& paneId) const;
    /// UI thread. True when the pane is sync-live but its rows answer another query than `jql`: its view's query was
    /// changed through another pane that shows the same view. False while the pane's first sync is being prepared.
    bool PaneRanAnotherQuery(const std::string& paneId, const std::string& jql) const;
    /// UI thread. Stamp the pane context as sync-kicked for `jql`. Called by the pane
    /// focus-switch path when it decides to KICK (mismatch/cold) so the next focus switch
    /// onto the same pane sees a matching JQL and adopts without a redundant re-fetch.
    void RecordPaneSyncKick(const std::string& paneId, const std::string& jql);
    /// Any pane's live published snapshot (null when the pane has no live context yet).
    std::shared_ptr<const std::vector<CachedTicket>> GetPaneTicketsSnapshot(const std::string& paneId) const;
    /// Snapshot only when the pane still has the target's captured backend generation.
    std::shared_ptr<const std::vector<CachedTicket>>
    TicketsSnapshotForTarget(const PendingActionTarget& target) const override {
        return TicketsSnapshotForTarget_(target);
    }
    bool RowsHiddenFromScript(const PendingActionTarget& target) const override {
        return !ShowsRowsOf_(target.BackendKey);
    }
    void AddUnappliedFieldEdits(const PendingActionTarget& target, CachedTicket& ticket) const override;
    /// Per-pane ActiveTickets revision (0 when the pane has no live context).
    std::uint64_t GetPaneTicketsRevision(const std::string& paneId) const;
    /// The pane context's OWN resolved ViewDefinition (from its backend bucket), published
    /// by the pane's first-sync worker; null until that sync lands. Lets a cross-backend
    /// pane build ITS OWN columns even when the focused ViewState bucket can't see its view
    /// (multi-grid Slice 4 cold-start frozen-capture hole). UI thread only.
    std::shared_ptr<const ViewDefinition> GetPaneResolvedView(const std::string& paneId) const;

    // --- Per-pane field-catalog READ routing (per-pane-catalog-value-read-routing) ----------
    // The single focused catalog (GetAvailableFields / GetFieldCatalogRevision above) is
    // insufficient for a cross-backend pane: it renders Jira field metadata against a Plane
    // pane's raw values. These per-pane variants resolve THROUGH the pane's OWN
    // GridLiveContext::fieldCatalog (populated by EnsurePaneContextLive's same-backend seed and
    // the per-pane first-sync catalog fetch), so a cross-backend pane resolves its option
    // labels / display names against its own backend's catalog. All UI-thread only, O(map
    // lookup) — meant to be resolved ONCE per pane per frame (SmatchetUI::resolvePaneCatalog),
    // never per cell (Pillar 1). A pane with no live/populated context falls back to the
    // focused catalog (identical to today's shared read — never worse).
    /// Per-context field-catalog revision (0 when the pane has no live context). Bumped by the
    /// pane's catalog seed/fetch; the read-routing cache keys on it so same-backend duplicate
    /// panes rebuild when the focused catalog refetch re-seeds them (staleness invalidation).
    std::uint64_t GetPaneFieldCatalogRevision(const std::string& paneId) const;
    /// True once the pane context's OWN catalog has been populated (seed or fetch). While
    /// false the read-routing must use the focused catalog (the pane context is still empty).
    bool IsPaneFieldCatalogPopulated(const std::string& paneId) const;
    /// Immutable snapshot of the pane context's AvailableFields (the pointer is copied under the
    /// catalog mutex; the context's fetch worker swaps in a new generation rather than rewriting
    /// this one, so a TrackerFieldCatalogIndex built from it stays valid while the snapshot is
    /// held). Falls back to the focused catalog's snapshot when the pane has no populated context.
    std::shared_ptr<const std::vector<TrackerField>> GetPaneAvailableFields(const std::string& paneId) const;
    /// GetPaneAvailableFields plus the project that snapshot was fetched for ("" = unscoped), read under the same
    /// lock. The grid caches the key beside the per-pane index it builds from the snapshot, so a components cell
    /// never pairs that index with another catalog's project (e.g. a re-created context at the same revision).
    std::shared_ptr<const std::vector<TrackerField>> GetPaneAvailableFields(const std::string& paneId,
                                                                            std::string& outProjectKey) const;
    /// The pane context's own user roster; an empty list when the pane has no live context. GetAvailableUsers
    /// answers for the focused pane only. UI thread; do not hold the reference across frames (a hidden pane's
    /// context can be retired).
    const std::vector<TrackerUser>& GetPaneAvailableUsers(const std::string& paneId) const;
    /// The pane context's own last finished sync session; an invalid record when the pane has no live context.
    /// Each pane's sync service counts its own request ids, so a pane reads its own stats here, never through
    /// the focused-pane GetLastSyncSessionStats. UI thread.
    smatchet::sync::SyncSessionStats GetPaneLastSyncSessionStats(const std::string& paneId) const;
    /// The pane's own catalog and its catalog fetch, for the grid's read-only cue (UI thread).
    struct PaneCatalogFetchStatus {
        bool OwnCatalogPopulated = false; ///< loaded or restored (IsPaneFieldCatalogPopulated)
        bool InFlight = false;            ///< the pane's own catalog fetch is running
        /// The pane's last own catalog fetch failed with no saved copy the pane took, or its result was owed; or, with
        /// no catalog in the pane, the session's grid catalog fetch for it failed (the focused pane's).
        bool Failed = false;
        bool CanRetry = false; ///< the pane has a stored catalog-fetch configuration for Retry, and none is parked
        /// The fetch is parked until the pane's backend is installed (its first sync is held back); it starts on its
        /// own then, so this is a wait, not a failure.
        bool AwaitingBackend = false;
        std::string LastError;
    };
    /// UI thread. All false for a pane with no live context. `withLastError` false leaves LastError empty, so a
    /// caller that reads the status every frame (the grid's read-only cue) copies no string; it asks again with the
    /// error when it needs the text.
    PaneCatalogFetchStatus GetPaneCatalogFetchStatus(const std::string& paneId, bool withLastError = true) const;
    /// UI thread. Fetches the pane's catalog again with its latest stored configuration (PaneCatalogFetchState::
    /// Config); a no-op while a fetch runs or is parked until the pane's backend is installed, when no configuration
    /// was stored, or when the pane already has a live catalog. When that configuration names another site than the
    /// pane serves now, nothing is fetched with it: a sync already running brings the new site's catalog, otherwise the
    /// pane's sync kick is re-armed so the frame loop kicks it with its current configuration. The fetch runs on a
    /// worker.
    void RetryPaneFieldCatalog(const std::string& paneId);
    /// Kick a sync on ONE pane's context with its own (config, views) pair — the per-pane
    /// twin of SyncWithBackend (which targets the focused context).
    void SyncPaneWithBackend(const std::string& paneId, const TrackerConfig* configOverride,
                             const ViewsStore* viewsOverride,
                             smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta);
    /// Once per frame (replaces the bare TickStreamingApply call): drain every live
    /// context's streaming applies under one shared deadline (rotating start order so a
    /// busy early context cannot systematically starve later ones), then retire contexts
    /// hidden past the grace window whose sync is idle. See plan § Performance / item 18.
    void TickAllContexts();

    // --- Ticket-change monitor (ticket-change-monitor plan, S1c-2, items 8/10/17) --------
    /// UI thread, once per frame (hosted next to TickTrackerConnectivityMonitor in SmatchetUI).
    /// For each recently-visible live pane whose change-poll gate is open
    /// (smatchet::ShouldPollForChanges — monitor enabled, backend reachable, window focused,
    /// pane recently visible, sync idle, interval elapsed), dispatch ONE off-thread change probe
    /// (sync::RunChangeProbeCycle) and stamp nextChangePollAt forward as the in-flight guard. The
    /// first poll per context establishes a silent baseline (seeds the anchor, no fetch/toast).
    /// Results hop back to applyChangeProbeOnMainThread_. No-op when cfg disables the monitor.
    void TickChangeMonitors(const TrackerConfig& cfg);
    /// Any-thread setter for the OS window focus signal (plan item 17). The Standalone host
    /// feeds GLFW_FOCUSED each frame; targets with no focus signal leave it true. Read by
    /// TickChangeMonitors' poll gate so a backgrounded window stops polling.
    void SetWindowFocused(bool focused);
    /// False while another program has the keyboard. True on targets with no focus signal.
    bool IsWindowFocused() const { return windowFocused_.load(); }

  private:
    /// Main-thread completion of a change probe: re-find the pane context (dropped if retired)
    /// and re-check its backendGeneration_ against `capturedGeneration` (dropped if swapped
    /// mid-flight), diff the fetched rows against the pane's current ActiveTickets cache
    /// (DiffChangedTickets over the resolved salient roster), fold in the membership `verdicts`
    /// (ClassifyMembershipRemovals → erase resident rows from ActiveTickets, drop the shared cache
    /// row on each 404, republish + bump revision), notify on any salient delta, then advance
    /// changeSinceAnchor and re-stamp nextChangePollAt. UI thread. The result is also dropped when
    /// the pane's sync session epoch moved past `capturedSyncEpoch` or a sync is active (its rows are
    /// newer than the probe's), and a probe row whose `updated` is older than the resident row's
    /// never replaces it (Sync/RemoteVersionPure.h). Nor does one for a ticket edited here since `editMark`, taken
    /// from the refresh gate when the probe was issued.
    void applyChangeProbeOnMainThread_(const std::string& paneId, std::vector<CachedTicket> fetched,
                                       std::vector<smatchet::MembershipRemovalVerdict> verdicts,
                                       std::chrono::system_clock::time_point polledAt, std::uint64_t capturedGeneration,
                                       std::uint64_t capturedSyncEpoch, std::uint64_t editMark, bool addNewRows,
                                       const smatchet::sync::ChangeProbeCycleNotes& notes,
                                       const TrackerConfig& probedCfg);
    /// Records the departures a change probe found, in the history of issues that left a view, when the probe ran
    /// the query the view's last reload answered and the key is one that reload listed. Anything else is not
    /// provably a departure and stays out of the history. UI thread. AppController_LeftViewHistory.cpp.
    void recordMonitorDepartures_(GridLiveContext& ctx, const std::string& paneId,
                                  const std::vector<CachedTicket>& prev, const smatchet::MembershipReconcilePlan& plan,
                                  const TrackerConfig& probedCfg);
    /// A complete reload finished: hands its listing to the history. UI thread.
    void onViewListingCompleted_(GridLiveContext& ctx, ViewListingCompletion completion);
    /// The change monitor added rows the view's roster listed: the saved listing names them from now on. UI thread.
    void noteMonitorRowsAdded_(GridLiveContext& ctx, const std::vector<std::string>& addedKeys,
                               const TrackerConfig& probedCfg);
    smatchet::LeftViewCapture makeLeftViewCapture_(GridLiveContext& ctx, const std::string& viewId,
                                                   const std::string& viewName, const std::string& query,
                                                   const TrackerConfig& cfg);
    void initLeftViewHistory_();
    void onReloadDepartures_(const std::vector<smatchet::LeftViewRecord>& rows);
    /// applyChangeProbeOnMainThread_ halves: drop the shared cache rows of 404'd keys no sibling pane retains,
    /// and persist the rows a probe updated (worker write, latched cache handle). UI thread.
    void dropUnheldCacheRows_(const GridLiveContext& ctx, const std::string& paneId, const std::string& backendKey,
                              const std::vector<std::string>& goneKeys);
    /// The left-view history learned that an issue no longer exists: drops its cache row, unless a pane still shows it
    /// (that pane learns it on its own poll). UI thread.
    void dropGoneIssueRow_(const std::string& backendKey, const std::string& issueKey);
    /// Deletes the rows of deleted issues on a worker; a row with a queued offline write stays until that is sent.
    void deleteGoneCacheRows_(const std::string& backendKey, std::vector<std::string> goneKeys);
    void persistProbeRows_(const std::string& paneId, const std::string& backendKey,
                           std::vector<CachedTicket> updatedTickets);
    /// The cache files were deleted: a pane's rows from its last sync are no longer kept over what the new file holds
    /// (GridLiveContext::syncAppliedIds_). UI thread.
    void ForgetSyncAppliedRows_();
    /// The cache recreate failed after it deleted the cache files: refresh the focused pane and the queue
    /// snapshots so nothing keeps showing rows that are gone. UI thread.
    void RefreshAfterPartialCacheWipe_();
    /// After the cache files were replaced (a recreate that finished, or failed after wiping): every live pane OTHER
    /// than the focused one still shows rows from the file that is gone and has a cancelled sync. Re-reads each from
    /// the new database on a worker (or empties it when there is none) and re-arms its first-sync latch, so a visible
    /// pane syncs again on the next frame. The focused pane is refreshed and re-synced by FinishCacheRecreate_ itself.
    void RefreshOtherPanesAfterCacheWipe_();
    /// UI thread, after Retry opened the cache file in place of the session's memory-only cache: every pane keeps the
    /// rows it shows (a pane without rows reads the file) and the other panes' first syncs are re-armed. The caller
    /// starts the focused pane's full sync.
    void KeepPaneRowsAndResyncAfterReopen_();
    /// OS window focus latch (plan item 17). Defaults true so targets without a focus signal
    /// always poll. Written by SetWindowFocused (any thread), read by TickChangeMonitors.
    std::atomic<bool> windowFocused_{true};

    /// Resets the context a closed pane left under a recycled pane id, for a new pane that must not show that
    /// pane's rows: empties the roster, cancels the running session without joining it, moves the backend
    /// generation (work captured for the closed pane is then dropped when it lands) and re-arms the sync kick
    /// under a new epoch. No-op for the default pane and for an id with no context. UI thread.
    void resetLeftoverPaneContext_(const std::string& paneId);

    /// ResyncPanesOffActiveSite's per-pane step (UI thread); true when the pane's first-sync latch was re-armed.
    bool resyncPaneForActiveSite_(GridLiveContext& ctx, const TrackerConfig& cfg, bool isFocused, bool skipFocused);
    /// Records the site a sync request for `ctx` names (`cfg`; a null configuration names none and records nothing)
    /// in GridLiveContext::lastKickSiteKey. UI thread.
    static void noteRequestedSyncSite_(GridLiveContext& ctx, const TrackerConfig* cfg);
    /// Records what a sync request for `ctx` asks and forgets how the last one ended (#3008). UI thread.
    static void noteSyncRequest_(GridLiveContext& ctx, const TrackerConfig& cfg, const std::string& viewId);
    smatchet::RecoverySyncStep nextRecoverySyncStep_() const;
    void releaseRefusedPanes_();
    bool recoverySyncUndecided_ = false; ///< a consumed recovery whose resync is still open. UI thread only.
    /// SyncWithBackend / SyncWithBackendMode: one explicit request for the focused pane. UI thread.
    void syncFocusedPane_(const TrackerConfig* cfg, const ViewsStore* views, smatchet::sync::SyncMode mode);
    /// What a pane's sync kick captured on the UI thread when it was launched; checked when its post lands.
    struct PaneKickCapture {
        std::uint64_t Generation = 0; ///< the context's backend generation (issue #1081)
        std::uint64_t Epoch = 0;      ///< its sync-kick epoch (a Jira site switch or a recycled pane id advances it)
        /// Request id of the pane's last finished sync session, 0 when it has none: a session that finishes
        /// cleanly after the kick was launched has answered, so the kick's cache seed is then out of date.
        std::uint64_t LastSessionRequestId = 0;
    };
    /// EnsurePaneLiveSyncStarted's main-thread completion: capture-then-check the backend
    /// generation (issue #1081 — stale kick dropped + latch re-armed), then kick the live
    /// fetch and seed the cleared ActiveTickets from the durable cache snapshot. UI thread.
    void applyPaneSyncKickOnMainThread_(const std::string& paneId, TrackerConfig cfgCopy, const ViewsStore& views,
                                        const std::string& viewId, const PaneKickCapture& captured,
                                        std::vector<CachedTicket> seedTickets);
    /// After a sync's backend swap took the previous site's rows out of `ctx`'s roster: reads the rows saved for the
    /// pane under its new key on a worker and puts them there while the pane still has that backend. The swap's own
    /// sync runs at the same time: its rows win, and a read it overtook by ending starts again. Does nothing for an
    /// empty roster while a pane sync kick that brings cached rows is applying: it seeds the roster itself. UI thread.
    void seedRosterAfterBackendSwap_(GridLiveContext& ctx);
    /// The pane whose sync kick is being applied and brings cached rows; empty outside that call. UI thread.
    std::string paneKickSeeding_;
    /// Populate a pane context's OWN fieldCatalog after its first sync created the backend
    /// (per-pane-catalog-value-read-routing). Cross-backend panes start with an empty catalog
    /// (the same-backend seed in EnsurePaneContextLive doesn't apply), so their grid renders
    /// raw field values until focus refetches the focused catalog. This kicks an off-thread
    /// catalog fetch against the pane's OWN backend + config and writes the result INTO the
    /// captured GridLiveContext (NOT fieldCatalog()). The backend generation and catalog epoch are latched
    /// here, together with the backend handle the fetch runs on, so a swap or retirement during the fetch
    /// drops the apply while the swap that SyncPaneWithBackend makes before this call does not (the
    /// generation the kick captured before that swap is already stale here). UI thread only. It always
    /// stores cfgCopy and projectKey as the pane's latest catalog-fetch request, even while a fetch runs or
    /// when none can start, unless the pane already has a live catalog for that scope (then a fetch still
    /// in flight is superseded: PaneCatalogFetchSeq moves). A pane with no backend yet is recorded as failed
    /// for the grid's Retry. cfgCopy carries the pane's own backend endpoint fields (flat TrackerConfig holds
    /// every backend's endpoint simultaneously). `projectKey` scopes the fetch and its saved-snapshot
    /// fallback key: the single project the pane's own resolved view names (smatchet::catalog::
    /// PaneCatalogProjectKey), "" when it names zero or several (unscoped: no createmeta enrichment).
    /// `refetchAttempt` counts the re-fetches a dropped apply has made (smatchet::DecidePaneCatalogApply).
    void populatePaneCatalogAfterSync_(const std::string& paneId, const TrackerConfig& cfgCopy,
                                       const std::string& projectKey, unsigned refetchAttempt);
    /// The catalog step of the pane sync kick: scopes pane `paneId`'s own catalog fetch to the project
    /// `ownViewQuery` (the query of the view the kick resolved for the pane, "" for none) names, read
    /// with the pane's own backend parser, and hands it to populatePaneCatalogAfterSync_. UI thread,
    /// after the kick's SyncPaneWithBackend.
    /// With no backend installed yet (the pane's first sync is held back), the request is parked instead
    /// (PaneCatalogFetchState::AwaitingBackend) until resumePaneCatalogFetch_ runs it.
    void kickPaneCatalogFetch_(const std::string& paneId, const TrackerConfig& cfg, const std::string& ownViewQuery);
    /// Called by GridContextDepsAdapter::SetBackend after it installs a context's backend. Any thread: posts
    /// resumePaneCatalogFetch_ for `paneId` to the UI thread as a completion (never dropped).
    void notePaneBackendInstalled_(const std::string& paneId);
    /// UI thread: starts the catalog fetch parked for pane `paneId` while it had no backend, scoped with the installed
    /// backend's parser (kickPaneCatalogFetch_). A no-op when nothing is parked, the context is gone, or there is still
    /// no backend.
    void resumePaneCatalogFetch_(const std::string& paneId);
    /// What a pane catalog fetch worker hands to the main thread.
    struct PaneCatalogFetchResult {
        std::vector<TrackerField> Fields; ///< catalog corrections already applied (ApplyCatalogCorrections)
        std::vector<TrackerComponent> Components;
        std::vector<TrackerIssueTypeCreateMeta> IssueTypeMeta;
        /// The project the catalog that lands describes ("" = unscoped): the fetch's own, unless the unscoped
        /// snapshot stood in for the project's (smatchet::sync::RestoredSnapshotScope).
        std::string ProjectKey;
        std::string RestoredWarning; ///< non-empty: the saved snapshot the worker fell back to after a failed fetch
        bool Failed = false;         ///< the fetch failed and no saved copy exists; Error says why
        std::string Error;
    };
    /// Worker body of populatePaneCatalogAfterSync_: fetches the catalog scoped to `projectKey`, falls back to the
    /// saved snapshot (the project's, else the unscoped one) when the fetch fails, and applies the catalog
    /// corrections. Never throws: a failure, a throw included, comes back as Failed so the apply clears InFlight.
    static PaneCatalogFetchResult fetchPaneCatalogOnWorker_(const std::string& paneId, ITrackerBackend& backend,
                                                            const TrackerConfig& cfg, const std::string& projectKey);
    /// What writePaneCatalog_ did with a usable result.
    enum class PaneCatalogWriteOutcome : std::uint8_t {
        Written, ///< the result is the pane's catalog now
        /// Not written, nothing owed: a live catalog covering the requested scope landed first, or the pane already
        /// shows this same saved copy (offline, each sync kick restores it again).
        AlreadyAnswered,
        KeptExisting, ///< not written: a saved copy never replaces another scope's loaded catalog, so the request is
                      ///< owed
    };
    /// Writes a usable pane catalog `result` into `cat` under its mutex, pinning the result's project. Coverage is
    /// judged against `requestedProject`, the scope the fetch was started for. `previousWarning` receives the catalog
    /// warning the write replaced. Does not bump the catalog revision.
    static PaneCatalogWriteOutcome writePaneCatalog_(GridContextFieldCatalog& cat, const std::string& requestedProject,
                                                     PaneCatalogFetchResult& result, std::string& previousWarning);
    /// The tail of applyPaneCatalogOnMainThread_ for a usable result fetched for `requestedProject`: writes it
    /// (writePaneCatalog_), settles the pane's fetch state (a saved copy the pane does not take leaves the request
    /// failed and retryable), bumps the catalog revision after a write, and logs. UI thread.
    void landPaneCatalog_(const std::string& paneId, GridLiveContext& ctx, const std::string& requestedProject,
                          PaneCatalogFetchResult result);
    /// Main-thread apply of populatePaneCatalogAfterSync_'s off-thread fetch (smatchet::DecidePaneCatalogApply):
    /// writes the result into the pane's context when it is still the pane's latest fetch (`fetchSeq` against
    /// PaneCatalogFetchSeq, so an older view's fetch never lands last), its backend generation and catalog epoch are
    /// unchanged, it was fetched for the site the pane serves, and no live catalog covering its scope landed
    /// meanwhile; the catalog's project is pinned with it. An unusable result for a pane that still has no catalog
    /// fetches again with the pane's latest request when that names the pane's site, else it is recorded as failed
    /// for the cue. A restored snapshot (RestoredWarning) is applied only to a pane with no catalog, becomes the
    /// pane's catalog warning, and leaves the catalog "not loaded" so the next sync kick retries the live fetch.
    void applyPaneCatalogOnMainThread_(const std::string& paneId, std::uint64_t fetchToken, std::uint64_t fetchSeq,
                                       std::uint64_t capturedGeneration, std::uint64_t capturedEpoch,
                                       const std::shared_ptr<const TrackerConfig>& cfg, unsigned refetchAttempt,
                                       PaneCatalogFetchResult result);
    /// Source of GridLiveContext::PaneCatalogFetchState::FetchToken: one per pane catalog fetch, never reused.
    /// UI thread only (populatePaneCatalogAfterSync_).
    std::uint64_t paneCatalogFetchSeq_ = 0;
    /// TickAllContexts phase 2 — retire non-default contexts hidden longer than
    /// kHiddenContextGraceMs whose sync is idle (backend → ADR-0012 graveyard).
    void retireExpiredHiddenContexts_(std::chrono::steady_clock::time_point now);
    /// TickAllContexts phase 3 — hidden-pane LRU memory cap (multi-grid Slice 5a, plan item 21):
    /// when more than hiddenPaneResidentCap_ HIDDEN contexts still hold an in-memory ticket
    /// snapshot, drop the least-recently-visible idle one's ActiveTickets (rows survive in
    /// tickets_v2 — re-showing re-seeds losslessly via EnsurePaneLiveSyncStarted). Visible /
    /// focused / busy-sync contexts are never evicted. `now` distinguishes visible-this-frame
    /// (lastVisibleAt fresh) from hidden.
    void evictHiddenPanesOverCap_();
    std::size_t tickRotation_ = 0;
    /// Monotonic source for GridLiveContext::lastVisibleOrder (UI thread only). Bumped in
    /// EnsurePaneContextLive each frame a pane is visible so the LRU eviction order is the
    /// reverse visibility order.
    std::uint64_t paneVisibilityClock_ = 0;
    /// Per-FRAME counter (bumped once at the top of TickAllContexts, UI thread). A pane stamps
    /// GridLiveContext::lastVisibleFrame with it when drawn; the hidden-pane cap treats a pane
    /// as visible when its stamp is within one frame of this — FPS-independent, unlike the
    /// wall-clock lastVisibleAt window (which misclassifies a visible pane as hidden at low FPS).
    std::uint64_t paneFrameClock_ = 0;
    /// Max HIDDEN contexts that may retain an in-memory ticket snapshot before the LRU cap
    /// frees the least-recently-visible one. Resolved from cfg.HiddenPaneResidentCap at
    /// InitConfig (0/negative → default 4). Visible + focused panes are exempt.
    std::size_t hiddenPaneResidentCap_ = 4;
    // `luaHost_` (unique_ptr<LuaAutomationHost>) moved into AppController::Impl (pImpl #19b).
    /// Unified Command System registry — owns the catalog of named commands and dispatches them to
    /// CLI / MCP / Lua / Palette callers. Constructed eagerly in `Initialize` after the tracker
    /// backend so handlers can capture `*this` and safely call AppController methods.
    std::unique_ptr<smatchet::cmd::CommandRegistry> commandRegistry_;
    std::unique_ptr<smatchet::cmd::ScenarioRunner> scenarioRunner_;
    // ActiveTickets + activeTicketsPublished_ + ActiveTicketsRevision (and their
    // activeTicketsMutex_) moved into GridLiveContext (multi-grid Slice 1, ADR-0018) —
    // access via `focusedContext()`.
    // The in-memory field-catalog block (TrackerFieldCatalogRevision / AvailableFields /
    // AvailableComponents / AvailableIssueTypeMeta / AvailableUsers / catalog error+warning /
    // currentCatalogProjectKey_ and availableFieldsMutex_) moved into GridLiveContext::fieldCatalog
    // (multi-grid Slice 3, plan item 17 + slice1-design § 3.1): it was semantically single-backend, so two live
    // different-backend panes would have overwritten each other's catalog. Access via the
    // fieldCatalog() accessor below (focused-context routing — same delegator semantics as
    // the rest of the engine state, ADR-0018).
    GridContextFieldCatalog& fieldCatalog() { return focusedContext().fieldCatalog; }
    const GridContextFieldCatalog& fieldCatalog() const { return focusedContext().fieldCatalog; }
    // LastTrackerTicketSyncWarning moved into ConnectivityMonitorService (Phase 3) as its single
    // owner; reached via `connectivity_->LastTicketSyncWarning()` / `SetLastTicketSyncWarning(...)`.
    // `AutomationLogSinks` moved to LuaAutomationHost in Phase 1A of the item 14 extraction.
    /// Log sinks registered via AddAutomationLogSink before luaHost_ is constructed
    /// (i.e. during OnEarlyInit which fires before Initialize). Drained into luaHost_ once
    /// Initialize constructs it; cleared immediately after.
    std::vector<std::function<void(const std::string&)>> pendingLogSinks_;

    /// Error sinks registered via AddAutomationErrorSink — called on any Lua error in
    /// the automation runner or setup path. Unconditional (no Lua guard) so the plugin can
    /// register regardless of build config. Registered on the UI thread (OnEarlyInit, the
    /// debug.lua_log_test command) and invoked on the background automation worker as well as
    /// the UI thread, so the list is a StringSinkList: an invocation iterates an immutable
    /// snapshot, never a vector a concurrent registration is reallocating (#2307). The sinks
    /// themselves must be UI-thread-safe (e.g. post via mainThreadDispatcher).
    smatchet::StringSinkList errorSinks_;
    /// Atomically set by the background automation worker on Lua error; consumed once per
    /// frame by LuaConsolePlugin::OnDraw to open + focus the Scripting window.
    std::atomic<bool> scriptingWindowOpenRequested_{false};
    /// Basenames of setup scripts the consent gate refused (see PendingLuaScriptApprovals).
    mutable std::mutex pendingLuaApprovalsMutex_;
    std::vector<std::string> pendingLuaApprovals_;
    /// Basenames with an Approve-and-run in progress (claimed until it runs, fails or is dropped).
    /// Hidden from PendingLuaScriptApprovals, and a second Approve for one of them does nothing.
    std::vector<std::string> luaApprovalsInFlight_;
    /// RunLuaSetupScript / RunApprovedLuaSetupScript shared tail: register `scriptName` as an
    /// active setup script and run `bytes` on the main Lua state. Defined only in the Lua build
    /// (AppController_LuaBindings.cpp), as is ReportLuaSetupError_: never call either from a TU
    /// that also compiles with SMATCHET_WITH_LUA_AUTOMATION off.
    void RunLuaSetupChunk_(const std::string& scriptName, const std::string& resolvedPath, const std::string& bytes);
    /// A setup-script failure: file log, Lua console sink, error sinks, Scripting window request.
    void ReportLuaSetupError_(const std::string& detail);
    // Phase 0 (appcontroller-god-object-decomposition): the 7 optional host callbacks are grouped
    // into one HostCallbacks struct (Types/HostCallbacks.h). The 7 public setters above are
    // unchanged and assign into this member; consumers read through it. Publish-once discipline
    // (host sets once at setup on the UI thread; read on the UI thread) is unchanged.
    HostCallbacks hostCallbacks_;

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    // Recorder + replay value types live in `AppController_LuaTypes.h`; the `AppController::`
    // `using` aliases were removed in hardening #19c (they aliased sol-backed types and forced
    // sol2 into this header). Call sites now use the canonical `smatchet::lua::*` names, and the
    // alias shorthands live on AppController::Impl. ApplyOrQueueLuaWindowOp takes the value type
    // by a forward-declared name (complete only in the binding TUs).
  public:
    /// UI-thread helper: applies a window register / unregister / invalidate op immediately
    /// when DrawLuaWindows is not iterating, otherwise enqueues onto pendingLuaWindowOps_
    /// for in-frame drain. Off-thread callers must hop the dispatcher BEFORE this.
    void ApplyOrQueueLuaWindowOp(smatchet::lua::PendingLuaWindowOp op);

  private:
    // pImpl (hardening #19, step 19b): the sol-typed STORAGE for this Lua block (`sol::state lua`
    // + the three `sol::protected_function` maps + the field-cache / window / mcp-tool / action /
    // icon-map containers + their mutexes) moved into `struct AppController::Impl` (defined in
    // AppControllerImpl.h, included only by the AppController*.cpp TUs). The member-order /
    // shutdown-destruction invariant (`sol::state lua` declared FIRST so it tears down LAST,
    // after the protected_function containers) is preserved verbatim inside Impl. Only these
    // NON-sol-typed generation/iteration scalars stay here (hot, read per-cell; no sol2 needed):
    /// Bumped on provider (un)register. Init to 1 so cached entries with `providerGen=0`
    /// always miss on first compare.
    std::atomic<std::uint64_t> luaProviderGen_{1};
    /// Bumped by NotifyLuaTicketDataChanged; cells use per-entry comparison instead.
    std::atomic<std::uint64_t> luaWindowDataGen_{1};
    /// True while inside DrawLuaWindows iteration. Callbacks fired during replay route
    /// register/unregister/invalidate ops into pendingLuaWindowOps_ instead of mutating
    /// luaWindows_ directly. Plain bool — UI-thread-only.
    bool inDrawLuaWindows_ = false;

#endif

  private:
    /// Coalesced fetch-session window-dirty signal. TicketSyncService flips this in each
    /// ApplyIssueFetchPack + streaming-state-changed scope, then fires
    /// NotifyLuaTicketDataChanged() once at session end. Plain bool — UI-thread only. Lives
    /// outside the Lua guard so TicketSyncService (friend) reads/writes it unconditionally;
    /// NotifyLuaTicketDataChanged is a no-op in the stub build.
    bool pendingLuaWindowBump_ = false;

    /** Absolute path to the `Scripts` folder (trailing slash). Latched by `InitFieldCatalog`;
     * empty until then (and whenever no runtime asset directory is configured at all). */
    std::string luaScriptsDirectory_;

    /// The scripts root every Lua-script path resolution goes through: `luaScriptsDirectory_`
    /// once `Initialize` has latched it, otherwise the same value derived from
    /// `ConfigManager::GetRuntimeAssetDirectory()` on the spot. The fallback exists because
    /// plugin `OnEarlyInit` runs BEFORE `Initialize` (#2144): hosts configure the runtime asset
    /// directory during bootstrap, so the root is knowable there even though the member is not
    /// assigned yet. Returns empty — never a cwd-relative path — when no asset directory is
    /// configured, keeping resolution and enumeration fail-closed. Delegates to LuaScriptLibraryService.
    std::string LuaScriptsRootDirectory() const;

    /// The Lua script-file + consent service. Owned by Impl and built in the ctor, so it is live for the
    /// pre-Initialize plugin OnEarlyInit callers (#2144). Defined in AppController.cpp, where Impl is complete.
    LuaScriptLibraryService& luaScriptLibrary() const;

    /// UI thread: the second half of RefetchIssueOfSite, once the recorded version is gone.
    void LaunchDroppedEditReread_(const std::string& cacheBackendKey, const std::string& issueKey,
                                  const std::string& droppedFieldId);

    /// What a prefetch is for. FillMissing asks for rows the pane does not show, every frame while a window is open, so
    /// a key that was answered a moment ago is not asked for again (#2983). Reread wants the tracker's newest values
    /// (after a create, a worklog or an edit) and always sends.
    enum class PrefetchPurpose : unsigned char { FillMissing, Reread };
    /// Prefetch `issueKeys` from `target`'s latched backend into its cache namespace (not the focused pane's), and show
    /// them in its pane. Skips keys already in flight, and keys whose last prefetch failed less than
    /// `kLookupRetryAfterSeconds` ago. `droppedFieldId`: set by RefetchIssueOfSite, whose rows update every pane of the
    /// site that shows them.
    void PrefetchIssueTicketsFrom(const PendingActionTarget& target, const std::vector<std::string>& issueKeys,
                                  PrefetchPurpose purpose, const std::string& droppedFieldId = std::string());
    /// Background-task body of PrefetchIssueTicketsFrom: fetch the keys off the UI thread, clear
    /// their in-flight markers (`inFlightKeys`, as inserted), then queue the save of the results under the target's
    /// cache key (SaveAndShowPrefetchedRows_) and show them in the target's pane: FillMissing adds them to it, Reread
    /// only updates the rows it has.
    void FetchAndCachePrefetchedTickets(const std::vector<std::string>& toFetch,
                                        const std::vector<std::string>& inFlightKeys, const PendingActionTarget& target,
                                        PrefetchPurpose purpose, const std::string& droppedFieldId);
    /// A pane of the site a read asks, and the LocalRefreshGate mark taken in it before the read. Contexts are never
    /// freed while the app runs.
    using HeldEditMark = std::pair<GridLiveContext*, std::shared_ptr<const std::uint64_t>>;
    /// Any thread, before a read: marks the edits of every pane on `cacheBackendKey` for DropRowsEditedSince_.
    std::vector<HeldEditMark> HoldEditsOfSite_(const std::string& cacheBackendKey);
    /// Drops the rows edited since `marks` were taken, in a marked pane or in one that came to the site later: the
    /// tracker may have answered before the edit. An edit is not known any more once its pane was closed or given a new
    /// backend. A dropped row is not read again here: the next sync brings it.
    void DropRowsEditedSince_(const std::string& cacheBackendKey, const std::vector<HeldEditMark>& marks,
                              std::vector<CachedTicket>& rows);
    /// Worker (`ticketSaves_`): stores the prefetched `tickets` that were not edited since `editMarks`, then shows
    /// them. Runs among the saves of the edits, so no edit is saved between the check and the write.
    void SaveAndShowPrefetchedRows_(LocalCacheManager& cache, const PendingActionTarget& target,
                                    PrefetchPurpose purpose, const std::string& droppedFieldId,
                                    const std::vector<std::string>& toFetch, const std::vector<HeldEditMark>& editMarks,
                                    std::vector<CachedTicket> tickets);
    /// The live panes on `cacheBackendKey`, each with its backend generation.
    std::vector<std::pair<GridLiveContext*, std::uint64_t>> PanesOfCacheKey_(const std::string& cacheBackendKey);
    /// Clears `inFlightKeys` from the in-flight set and marks them answered, under one lock.
    void NotePrefetchAnswered_(const std::vector<std::string>& inFlightKeys);
    /// Worker: puts the saved `rows` into every live pane on `cacheBackendKey` that shows them, focused or not. The
    /// roster is not read again: during a sync the recorded ids are older than the rows on screen.
    void ShowRowsInPanesOfCacheKey_(const std::string& cacheBackendKey, const std::vector<CachedTicket>& rows);

    /// Memoised result of `ResolveFieldIconAssetPath` keyed on the raw path input: the same few paths are
    /// normalised every frame from `LuaDrawList::Replay` and from grid cells. Both base directories
    /// (`luaScriptsDirectory_`, `ConfigManager::GetRuntimeAssetDirectory`) are set once at startup and never
    /// re-assigned, so the function is pure w.r.t. its input string for the process lifetime. UI-thread only. Size cap:
    /// `limits::Get().FieldIconPathCacheMax` (cleared wholesale when reached).
    mutable std::unordered_map<std::string, std::string> fieldIconAssetPathCache_;

    // The IssueEditMetaCache struct + editMetaMutex_ + its three containers + the editmeta
    // load/refresh/invalidate/prune/warm methods + ResolveIssueTypeKeyForIssue +
    // WarmIssueTypeEditMetaWorker moved into EditMetaCacheService (god-object decomposition
    // Phase 1). Accessed via `editMeta_`; the public delegators below preserve the prior surface.

    // Every correction an applied catalog of `trackerType` gets before it is published, live or restored —
    // the focused apply, the error-path and startup snapshot restores and a pane's own catalog all call it:
    // every tracker but Plane gets its non-editable timetracking fields marked read-only, Jira's legacy
    // `comment` field (an ADF blob that duplicated the Comments column, #1291) erased, and the synthetic
    // History (#823) and Comments columns added; Plane as fetched. Works on a vector that is not published
    // yet (the caller publishes it in one swap under the catalog mutex). Static and stateless, so a pane
    // catalog worker calls it before posting its result.
    static void ApplyCatalogCorrections(std::vector<TrackerField>& fields, const std::string& trackerType);
    // TryBuildFieldEditPayloadForNetwork + SubmitFieldEditCtx + the three SubmitFieldEdit branch
    // helpers (Sprint/Timetracking/Regular) moved into FieldEditPipelineService (god-object
    // decomposition Phase 2). Accessed via `fieldEdit_`; the public delegators above preserve the
    // prior surface.

  public:
    /// IAppThreading — spawn `task` on a tracked background thread. Threads are
    /// joined either when the producer completes or in `JoinBackgroundTasks`
    /// before destruction — never detached. Post results back to the UI thread
    /// via `PostToMainThread` inside `task`.
    /// Public so non-member callers (grid field-edit pipeline, etc.) can
    /// dispatch HTTP / SQLite work off the UI thread without re-implementing
    /// thread-bookkeeping.
    void LaunchBackgroundTask(std::function<void()> task) override;

    /// True once shutdown has begun. Public so `EditMetaCacheService` (via the deps adapter) can
    /// poll it from its warm worker to bail out of long loops (god-object decomposition Phase 1).
    /// Also true once BeginClosing ran: a worker the host is about to join (an MCP call, a bulk job) stops sending.
    bool IsShuttingDown() const override { return closing_.load() || shuttingDown_.load(); }

    /// The host's first shutdown step, on the UI thread once the frame loop has stopped and before it stops the
    /// plugins (PluginHost::OnStop joins their workers). From here IsShuttingDown is true, so a bulk job queues its
    /// unsent rows offline instead of sending them and the quit does not wait on their round-trips (#2698). It also
    /// releases the main-thread dispatcher's queued tasks: no frame drains them any more, and a plugin worker blocked
    /// on one would keep that join waiting. Idempotent; the app never reopens after it.
    void BeginClosing();

    /// UI thread. Waits up to `budget` (shared by every queue) for the queued writes that reach the local cache:
    /// UpdateTicket's saves, the left-view history, the user-roster saves and the edit-permissions saves. A task a
    /// refused launch left queued runs on the caller. For the Android host's APP_CMD_SAVE_STATE, where the process
    /// may be killed once backgrounded. True when every queue drained.
    bool FlushPendingCacheWrites(std::chrono::milliseconds budget);

  private:
    void JoinBackgroundTasks();
    /// Join + erase any background workers whose task has completed (their `done` flag is set,
    /// so the join returns immediately — no UI-thread stall). Called on each new launch so the
    /// worker vector stays bounded mid-session instead of accumulating dead-but-joinable
    /// std::thread objects until shutdown (memory-budget-and-lifetime-hardening § Phase 4).
    /// Caller MUST hold `backgroundWorkersMutex_`.
    void reapFinishedBackgroundWorkersLocked_();

    // The connectivity-probe FSM (DrainProbeFuture / ApplyProbeResult / MapReachabilityProbeKind /
    // IsConnectivityDegradedForProbeInterval / PushOfflineReplayTimersDuringTransportOutage /
    // requestDeferred / applyLive) and its 9 state members were lifted into ConnectivityMonitorService
    // (god-object decomposition Phase 3). They live on `connectivity_` below; the public connectivity
    // methods above are thin delegators forwarding into that service.

    // The deferred-success-notify forwarder kept on AppController so its many in-class callers (and
    // the adapter's CONST RequestDeferredLiveTrackerBackendSuccessNotify override) stay one-line; it
    // forwards into the global connectivity service.
    void requestDeferredLiveTrackerBackendSuccessNotify_() const;

    /// Runs `work` on a worker and hands its answer to `onDone` on the UI thread; `failed` is the answer when `work`
    /// threw, no worker could start (then in this call), or there is no offline queue. Defined next to its callers in
    /// AppController_Connectivity.cpp.
    template <typename Answer>
    void RunOfflineQueueWork_(const char* what, Answer failed, std::function<Answer()> work,
                              std::function<void(const Answer&)> onDone);
    /// Runs `call` on the focused tracker's collaboration surface with the error kind kept. The backend is
    /// latched for the call (a live tracker swap must not free it mid-call, ADR 0012); a missing backend
    /// or collaboration support is InvalidRequest; a failure is logged with `what` and `subject`; a
    /// success tells the connectivity service the tracker answered. Defined and used only in
    /// AppController_CatalogAndFieldEdit.cpp.
    template <typename T>
    Result<T, TrackerError>
    callFocusedCollaboration_(const char* what, const std::string& subject,
                              const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const;
    /// callFocusedCollaboration_ on an already-latched backend (null is refused).
    template <typename T>
    Result<T, TrackerError>
    callCollaborationOnBackend_(const std::shared_ptr<ITrackerBackend>& backend, const char* what,
                                const std::string& subject,
                                const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const;
    /// callFocusedCollaboration_ on an already-latched pane context (the backend is latched from `ctx`).
    template <typename T>
    Result<T, TrackerError>
    callCollaborationOn_(const GridLiveContext& ctx, const char* what, const std::string& subject,
                         const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const;
    /// The people calls bound to one pane: the check, the call and the check after it (SearchUsersForBackendTyped).
    Result<std::vector<TrackerUser>, TrackerError> callPaneBoundPeople_(
        const char* what, const std::string& subject, const std::string& expectedCacheBackendKey,
        const std::function<Result<std::vector<TrackerUser>, TrackerError>(ITrackerCollaboration&,
                                                                           const TrackerConfig&)>& call) const;
    // Kept as a delegator: the adapter's ITicketSyncDeps::PushOfflineReplayTimersDuringTransportOutage
    // override forwards here, and AppController routes it on into the connectivity service (which adds
    // the transport-down delay + the null-queue-guarded deps push).
    void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now);

    std::atomic<bool> shuttingDown_{false};
    /// Set by BeginClosing, before the host joins the plugin workers; shuttingDown_ follows in ~AppController.
    std::atomic<bool> closing_{false};
    /// One tracked background worker. `done` flips true when the task returns, so the pool can
    /// reap finished threads mid-session (a finished thread's join() is instant) instead of
    /// letting joinable-dead std::thread objects pile up until shutdown.
    struct BackgroundWorker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<BackgroundWorker> backgroundWorkers_;
    mutable std::mutex backgroundWorkersMutex_;
    /// UpdateTicket's cache writes, in call order, off the UI thread (Pillar 2). Drains run as background
    /// tasks, and one already running holds the cache, which a recreate waits for. At shutdown the
    /// destructor flushes the queue before setting shuttingDown_, which would otherwise drop a queued drain.
    smatchet::SerialTaskQueue ticketSaves_{
        [this](std::function<void()> task) { LaunchBackgroundTask(std::move(task)); }};
    /// The field-catalog snapshot file's writes (and, once restores move here, its reads), in call order, off the
    /// UI thread (Pillar 2). Drains are background tasks, so JoinBackgroundTasks waits for them; the destructor
    /// also flushes the queue before shutdown flags the pool, so a save still queued reaches the file.
    smatchet::SerialTaskQueue catalogSnapshotIo_{
        [this](std::function<void()> task) { LaunchBackgroundTask(std::move(task)); }};
    /// SetLocalDataRefreshCounterForTest's counter (null outside tests). Set once, before any worker runs.
    std::shared_ptr<std::atomic<std::uint32_t>> localDataRefreshCounterForTest_;
    /// The user roster's saves (`SaveAvailableUsersForOfflineAsync`), off the UI thread (Pillar 2). A save sets the
    /// backend's slot in `pendingRosterByBackend_` and posts a task that writes whatever the slot holds then, so
    /// the newest roster wins and the queue never writes an obsolete one. Declared after `ticketSaves_` and
    /// `catalogSnapshotIo_` only for readability: each queue is flushed explicitly at shutdown.
    smatchet::SerialTaskQueue usersRosterIo_{
        [this](std::function<void()> task) { LaunchBackgroundTask(std::move(task)); }};
    /// The owned id sets' saves (RP-4 persist drain), off the UI thread. Declared after `ticketSaves_` (and the other
    /// queues), so it is destroyed first; flushed explicitly at shutdown with the other cache-write queues.
    smatchet::SerialTaskQueue paneOwnedPersist_{
        [this](std::function<void()> task) { LaunchBackgroundTask(std::move(task)); }};
    /// One roster waiting to be written: the cache it was meant for (weak: a save never keeps a replaced
    /// database file open) and its payload.
    struct PendingRoster {
        std::weak_ptr<LocalCacheManager> Store;
        std::string Payload;
    };
    std::mutex pendingRosterMutex_; ///< guards pendingRosterByBackend_ (a leaf lock)
    std::unordered_map<std::string, PendingRoster> pendingRosterByBackend_; ///< cache backend key -> newest roster
    /// usersRosterIo_ task body: write (and clear) the roster waiting under `cacheBackendKey`, if any.
    void WritePendingRoster_(const std::string& cacheBackendKey);

    // Offline-replay throttle + in-flight guards + legacyPendingStartupBanner_ all moved to
    // OfflineQueueService (item 12 extraction phases 1A / 1C). Accessed via offlineQueue_.

    mutable std::mutex bulkImportPrefetchKeysMutex_;
    /// Prefetches in flight, keyed "<cache backend key>\x1f<issue key>" (the same key on two trackers is two tickets).
    std::unordered_set<std::string> bulkImportPrefetchKeysInFlight_;
    /// Same keys: when a failed prefetch may be retried (Pillar 6 backoff). The bulk panel asks every frame,
    /// so without it a reachable-but-failing tracker got the same request each frame. Cleared on
    /// connectivity recovery; guarded by bulkImportPrefetchKeysMutex_.
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> bulkImportPrefetchRetryAfter_;
    /// Same keys and mutex: until when a FillMissing prefetch counts as answered, whether or not the tracker had the
    /// issue. Expired entries are dropped when a prefetch lands.
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> bulkImportPrefetchAnsweredUntil_;

    PluginHost* runtimePluginHost_ = nullptr;

#if defined(SMATCHET_WITH_MCP)
    // `limits::Get().McpActivityLogMax` + `mcpActivityMutex_` + `mcpActivityLog_` moved into
    // AppController::Impl (pImpl #19b). The HTTP-traffic tracking atomics below stay (hot,
    // lock-free, read on the UI thread; not part of the activity-log storage).
    /** `steady_clock` epoch offset in nanoseconds; 0 means no client HTTP activity yet. */
    std::atomic<std::uint64_t> mcpLastClientHttpActivityNs_{0};
    std::atomic<std::uint64_t> mcpHttpTrafficEpoch_{0};
#endif

#if defined(SMATCHET_WITH_AI)
    // Smatchet Assistant — Phase B. `aiAssistant_` (unique_ptr<AiAssistantController>) moved into
    // AppController::Impl (pImpl #19b). Lifetime contract unchanged: constructed at the end of
    // `Initialize`; destroyed at the *top* of `~AppController` (impl_->aiAssistant_.reset())
    // BEFORE mainThreadDispatcher.BeginShutdown() fires.
#endif

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    struct AutomationJob {
        enum class Type { RunAutoScript, TicketAction, GlobalAction, RunFlatScript };
        Type type;
        std::string scriptPathOrActionName;
        std::vector<std::string> selectedIds;
        std::string targetIssueId;
        // Explicit opt-in to run across ALL loaded tickets when selectedIds is empty.
        // Default false: empty selection + !processAll is a refusal (no silent mass-modify,
        // no silent no-op). See RunAutomationAutoScript and Issue #824.
        bool processAll = false;
        // RunAutoScript: the pane the selection was made in, latched when the run is requested. The
        // worker reads that pane's tickets and the script's edits go to its tracker, wherever focus is
        // by the time the job runs (#2260).
        PendingActionTarget target{};
    };
    // The automation queue + worker member STORAGE (automationJobMutex_ / automationJobCv_ /
    // automationJobs_ / automationWorker_ / automationWorkerShuttingDown_ / activeSetupScripts_)
    // moved into AppController::Impl (pImpl #19b), AND the sol-typed worker methods themselves
    // (AutomationWorkerLoop / RunAutomationJob / RunAutomation{AutoScript,FlatScript,ActionCall})
    // moved onto Impl in #19c — they take sol::state& / sol::environment& and cannot be declared
    // here without sol2. `AutomationJob` (sol-free POD) stays on AppController so the queue
    // storage in Impl + the RunAutoScript / RunFlatScriptAsync enqueuers reference one type.
#endif

  private:
    // StreamingSyncState struct, currentFetchRequestId_, activeStreamingSync_,
    // hasPendingSyncRequest_, pendingConfig_, pendingViews_ — all moved to
    // TicketSyncService in Phase 1C of the item 11 extraction. CancelAndJoinActiveStreamingSync
    // and StartStreamingSync (private) moved to TicketSyncService too — the public
    // SyncWithBackend remains on AppController as a thin delegator.

    /// Cancel and join the streaming-sync worker of EVERY live pane (plus the focused context,
    /// which may be a retired husk outside `gridContexts_`) via `TicketSyncService::CancelAndJoinAll`:
    /// all are flagged before any is joined, so N busy panes cost about one in-flight HTTP timeout,
    /// not N. UI thread only — iterates `gridContexts_` without `gridContextsMutex_` (the UI thread
    /// is the only structural mutator, and holding the map lock across a join would deadlock if
    /// a sync worker ever took it). Shutdown only: the cache recreate hands the joins to its worker.
    void CancelAndJoinAllPaneStreamingSyncs();
    /// Every live pane's sync service, plus the focused context's (it may be a retired husk outside
    /// `gridContexts_`); the focused one can repeat an entry of the map. UI thread only.
    std::vector<TicketSyncService*> CollectPaneSyncServices_();

    // --- Cache recreate (StartRecreateLocalCacheDatabase) -------------------------------------------------
    /// The worker body: join the handed-out sync threads, withdraw the cache on the UI thread, wait (with a
    /// limit) for its last holder, delete the files and open the new database, then post FinishCacheRecreate_.
    void RunCacheRecreateWorker_(std::shared_ptr<std::vector<std::thread>> syncThreads, std::string focusedCacheKey,
                                 bool repair, std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone);
    /// The shared start of a recreate and a repair (UI thread): the gate, the refusals, the pane quiesce, the worker.
    VoidResult StartCacheRebuild_(bool repair, std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone);
    /// Worker, repair only: the old cache is released; moves the damaged file aside, opens a fresh one with the queues
    /// carried over and publishes it. Fills `outcome` (`Repaired`, `Wiped` once the file moved).
    void RepairCacheFileOnWorker_(const std::string& focusedCacheKey, smatchet::sync::CacheRecreateOutcome& outcome);
    /// Worker steps 2..: everything after the sync threads were joined. Returns what the recreate did.
    smatchet::sync::CacheRecreateOutcome RecreateCacheFilesOnWorker_(const std::string& focusedCacheKey, bool repair);
    /// Worker: asks the UI thread to detach the cache from `Cache` (so no UI code can reach it any more) and waits.
    /// False when the application shut down first.
    bool WithdrawCacheOnUiThread_(std::shared_ptr<LocalCacheManager>& outOldCache);
    /// Worker: drops the withdrawn cache so its files can be deleted. True once it is destroyed and its connection
    /// closed. False (`outError` set, nothing deleted) when another owner still holds it after the bounded wait (it is
    /// put back in `Cache`) or its close, running on that owner's thread, does not finish in time (the file is
    /// reopened into `Cache`).
    bool ReleaseWithdrawnCache_(std::shared_ptr<LocalCacheManager> oldCache, std::string& outError);
    /// Worker: the files are as they were, so open them again into `Cache`. `damaged`: they reported corruption.
    void ReopenUnchangedCache_(bool damaged, std::string& outError);
    /// UI thread: re-read `ctx`'s rows from the local cache on a background task (generation-checked).
    void LaunchPaneReread_(GridLiveContext& ctx);
    /// UI thread: LaunchPaneReread_ for every live pane except the focused one (RefreshLocalDataAsync covers that).
    void RereadOtherPanesFromCache_();
    /// UI thread: lift the gate on every service, refresh what the new (or missing) database changed, call `onDone`.
    void FinishCacheRecreate_(const smatchet::sync::CacheRecreateOutcome& outcome,
                              const std::function<void(const smatchet::sync::CacheRecreateOutcome&)>& onDone);
    /// ~AppController, before `shuttingDown_` is set: every serial queue that writes (catalog snapshot, ticket
    /// saves, left-view history, user roster, edit-permission scopes) flushes under ONE shared budget
    /// (`kShutdownPreFlagBudget`), not one budget each.
    void FlushQueuesBeforeShutdownFlag_();
    /// ~AppController: a field-catalog snapshot save still queued must reach the file (once the pool is flagged its
    /// drain would be skipped; bounded, a save is one small file write), and the startup restore's std::async read
    /// is waited for (RAII join) rather than left to the member destructor.
    void DrainCatalogWorkBeforeShutdown_(std::chrono::steady_clock::time_point deadline);
    /// ~AppController: flush `ticketSaves_` (bounded) before shutdown makes LaunchBackgroundTask drop its drain.
    void FlushTicketSavesBeforeShutdown_(std::chrono::steady_clock::time_point deadline);
    void FlushLeftViewHistoryBeforeShutdown_(std::chrono::steady_clock::time_point deadline);
    /// ~AppController, after JoinBackgroundTasks: a Post that raced `shuttingDown_` had its drain dropped and its
    /// task left queued. Runs those on this thread (they run to completion: the budget bounds only the wait on a
    /// drain another thread is still running); logs ERROR for what is left.
    void FlushSerialQueuesOnShutdownThread_();
    /// See ShowLinearRowsOf. Null until it was called: then nothing is hidden. Replaced whole by the UI thread, read by
    /// any thread, both with std::atomic_load / std::atomic_store.
    std::shared_ptr<const smatchet::cache_keys::ShownLinearRows> shownLinearRows_;
    /// Whether the rows of a pane with this cache key may leave the controller. Any thread.
    bool ShowsRowsOf_(const std::string& cacheKey) const;
    std::unique_ptr<smatchet::LeftViewHistoryService> leftViewHistory_;
    bool leftViewNotifyEnabled_ = false; ///< The user's notify preference, from the last reload's config; UI thread.
    /// ~AppController: a cache recreate still running stops waiting on the UI thread (its posts are dropped once the
    /// dispatcher shut down) and is joined before any member goes: it touches `Cache`, the services and the pool.
    void JoinCacheRecreateWorker_();
    std::atomic<bool> noFrameLoop_{false}; ///< the one-shot in-process CLI: no frame loop drains the dispatcher
    std::atomic<unsigned> localCacheOpenGeneration_{0};
    std::weak_ptr<LocalCacheManager> repairNoticedFor_; ///< the cache whose damage was last announced (UI thread)
    bool repairFailAfterQuarantineForTest_ = false;
    std::atomic<bool> cacheRecreating_{false};    ///< the "recreating" gate: up from Start until FinishCacheRecreate_
    std::atomic<bool> cacheRecreateAbort_{false}; ///< raised by ~AppController so the worker stops waiting on the UI
    std::atomic<long long> cacheRecreateHolderWaitMs_{5000}; ///< ReleaseWithdrawnCache_'s bounded waits (test seam)
    std::thread cacheRecreateWorker_;                        ///< joined by the next Start and by ~AppController

    /// A cache gate whose worker could not start keeps the pane sync threads it took over here: the UI thread never
    /// joins them (a request on the wire runs to its own timeout), and the gate stays up until a joiner has (each
    /// service's EndCacheTeardown needs its old worker gone). `Finish` then runs on the UI thread. UI thread only.
    struct ParkedCacheGate {
        std::shared_ptr<std::vector<std::thread>> SyncThreads;
        std::function<void()> Finish;
    };
    std::unique_ptr<ParkedCacheGate> parkedCacheGate_;
    std::chrono::steady_clock::time_point parkedCacheGateRetryAt_; ///< the next joiner start attempt (UI thread)
    /// Joins a parked gate's sync threads, then posts its `Finish`; joined by the next park, by
    /// TickParkedCacheGate_ and by ~AppController.
    std::thread cacheGateJoiner_;
    int failCacheGateThreadStartsForTest_ = 0; ///< test seam: the next N gate thread starts throw (UI thread)
    /// Starts a cache-gate worker or joiner; throws std::system_error when no thread can be created (or the test seam
    /// says so).
    std::thread StartCacheGateThread_(std::function<void()> body);
    /// UI thread, from a gate whose worker could not start: runs `finish` now when no handed-out sync thread is still
    /// joinable, otherwise parks both and starts a joiner (TickParkedCacheGate_ retries a start that fails again).
    void ParkCacheGateSyncThreads_(std::shared_ptr<std::vector<std::thread>> syncThreads, std::function<void()> finish);
    /// UI thread, once per frame: one null check unless a gate is parked.
    void TickParkedCacheGate_();
    /// Starts the joiner for the parked gate; false (and the gate stays parked) when it cannot start yet.
    bool TryStartCacheGateJoiner_();

    std::string localCacheDbPath_;
    bool legacyCacheImportEnabled_ = true;           ///< set before Initialize; UI thread
    std::vector<std::string> legacyCacheCandidates_; ///< the planner's older locations; written once in InitConfig

    /// The cache's state, set at open and by the recreate. `localCacheState_` mirrors `localCacheStatus_.State` so the
    /// enqueue paths read it without the lock; the rest of the status and the one-shot notice flag are guarded by
    /// `localCacheStatusMutex_`.
    mutable std::mutex localCacheStatusMutex_;
    smatchet::persistence::LocalCacheStatus localCacheStatus_;
    bool localCacheNoticePending_ = false;
    std::atomic<std::uint8_t> localCacheState_{
        static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::Ready)};
    /// Publishes `status` as the cache's status and arms the one-shot notice when `notify`.
    void SetLocalCacheStatus_(const smatchet::persistence::LocalCacheStatus& status, bool notify);
    /// What the startup open needs, captured by value on the UI thread: the worker never reads `localCacheDbPath_`.
    struct StartupCacheOpenRequest {
        bool IsReopen = false;
        std::string TargetPath;
        /// Older locations to copy a cache from when `TargetPath` does not exist yet (empty = no import).
        std::vector<std::string> LegacyCandidates;
        std::string FocusedCacheKey;
        std::vector<std::pair<std::string, std::string>> Rekeys;
        std::string ActiveTrackerType;
        std::string HandedOverNote; ///< LocalCacheManager::OpenOptions::HandedOverNote, in the user's language
        /// The worker fills `Rekeys`, and an empty `ActiveTrackerType`, from the config.
        bool ReadConfigOnWorker = false;
    };
    /// What the open worker hands back to the UI thread.
    struct StartupCacheOpenOutcome {
        std::shared_ptr<LocalCacheManager> OpenedCache; ///< null when even the memory-only cache failed
        bool Opened = false;                            ///< the durable file is open
        bool SessionOnly = false;                       ///< the file failed and OpenedCache is memory-only
        std::string OpenedPath; ///< the file that is open: the target, or an older file used for this session
        std::string Error;
        /// The import of an older cache file: `UsingLegacyPath` when the copy could not be made and the older file
        /// itself is open; `ImportedFrom` when it was copied to the target; `OtherLegacyCaches` for readable ones left.
        bool UsingLegacyPath = false;
        std::string LegacyPath;
        std::string ImportedFrom;
        std::vector<std::string> OtherLegacyCaches;
        std::vector<smatchet::persistence::OlderQueue> OlderQueues;
        std::vector<std::string> OlderCachesNotTold;
        /// Keeps other processes from importing a borrowed older file; handed to the cache that opens it.
        std::shared_ptr<void> BorrowLease;
        smatchet::persistence::LocalCacheRecoveryReport
            Recovery;         ///< a rebuild of this launch, else the last one recorded
        bool Aborted = false; ///< shutdown began: nothing is published
        std::size_t LegacyDropped = 0;
        bool QueueChangedBySweep = false;
        /// (view name, query) of the saved Plane views the one-time sweep has to check for a project scope.
        std::vector<std::pair<std::string, std::string>> PlaneViewsToCheck;
    };
    /// UI thread: raises the gate, sets the state to Opening and starts the open on `cacheRecreateWorker_`; the
    /// completion is posted to the UI thread (FinishStartupCacheOpen_). A worker that cannot start degrades to a
    /// memory-only cache, published once the pane sync threads it took over are joined off the UI thread.
    void LaunchStartupCacheOpen_(StartupCacheOpenRequest request);
    /// Worker: copies the best older cache file to `target` when it does not exist yet, recording the result on
    /// `outcome`; returns the path to open (the older file itself when it could not be copied just now).
    static std::string ImportLegacyCacheForOpen_(const std::string& target, const std::vector<std::string>& candidates,
                                                 const std::atomic<bool>& abort, StartupCacheOpenOutcome& outcome);
    /// Worker: opens the file (interruptible), runs the one-time migrations and sweeps, falls back to a memory-only
    /// cache when the file will not open. Never throws.
    StartupCacheOpenOutcome OpenStartupCacheOnWorker_(StartupCacheOpenRequest request) noexcept;
    /// UI thread, no SQLite: publishes the cache and the status, lifts the gate, refreshes what read the missing
    /// cache, and (after a retry) starts the full sync.
    void FinishStartupCacheOpen_(StartupCacheOpenOutcome outcome, bool isReopen);
    /// UI thread: lets every pane sync again after an open or a rebuild. `restartCutOff`: a pane whose running sync the
    /// gate cut off starts it again on its next frame; without that it would keep only the rows that had arrived.
    void LiftPaneSyncGates_(bool foldFocused, bool restartCutOff);
    /// Namespace retention (RP-5). UI thread: starts the daily sweep on a worker when it is due and the cache is a
    /// file this process owns (state Ready, not a borrowed older file); a clock compare per frame otherwise.
    void MaybeStartCacheRetentionSweep_();
    /// UI thread: delays the first check after a cache publish.
    void SeedCacheRetentionSchedule_();
    /// Worker: stamps the namespaces still in use and purges those unused for the retention age (queue tables never
    /// touched). Once the sweep is due it reads the configuration and the saved panes itself, for the trackers they
    /// still reach: the UI thread never loads the configuration for it.
    void RunCacheRetentionSweepOnWorker_(const std::weak_ptr<LocalCacheManager>& weakCache);
    /// Worker, part of the sweep: marks the rows the panes hold as seen now, then removes the ones of `backendKey`
    /// nobody has seen for 30 days (#3169), at most `rowBudget` of them, which it lowers. A closed
    /// tab holds nothing (`existingPanes`, empty = unknown: every recorded set counts). A row with a queued offline
    /// write stays. Does nothing while it is not known what the panes hold: `siteHasPane` with no recorded set, or an
    /// unknown pane list. False when `shouldStop` ended it.
    bool ExpireOldCachedRows_(LocalCacheManager& cache, const std::string& backendKey, std::int64_t nowSec,
                              const std::set<std::string>& existingPanes, bool siteHasPane, std::size_t& rowBudget,
                              const std::function<bool()>& shouldStop);
    /// Worker, part of the sweep: ExpireOldCachedRows_ for each of `backendKeys`, all within one row budget. False when
    /// `shouldStop` ended it.
    bool ExpireOldCachedRowsOfSites_(LocalCacheManager& cache, const std::vector<std::string>& backendKeys,
                                     const TrackerConfig& cfg, const PersistentPanesFile& panes, std::int64_t nowSec,
                                     const std::function<bool()>& shouldStop);
    /// UI thread only. Never due until a cache publish seeds it (SeedCacheRetentionSchedule_).
    std::chrono::steady_clock::time_point nextRetentionCheckAt_ = std::chrono::steady_clock::time_point::max();
    std::atomic<bool> retentionSweepRunning_{false};
    /// UI thread only: a take-over of an older version's queued changes runs on a worker.
    bool takingOverOlderQueues_ = false;
    struct OlderQueueTakeOver {
        LocalCacheManager::TakeOverResult Result;
        std::vector<smatchet::persistence::OlderQueue> Left; ///< still not taken over
        std::string Error;
    };
    /// UI thread: the result of a take-over, in the status and as a toast.
    void FinishTakeOverOlderQueues_(const OlderQueueTakeOver& outcome);
    /// UI thread: flags every pane's sync cancelled and blocked behind the cache gate; returns the worker threads
    /// handed out to be joined OFF the UI thread, and the services in `outServices`.
    std::shared_ptr<std::vector<std::thread>>
    QuiescePaneSyncsForCacheGate_(std::vector<TicketSyncService*>& outServices);

    /// Set once in `Initialize` (which runs on the UI thread) and read by `IsOnUiThread`
    /// from any thread. `std::thread::id` is trivially copyable; atomic load via std::atomic
    /// of the same type is well-supported but std::thread::id isn't an atomic-friendly type
    /// on all toolchains — so we wrap it in a tiny mutex-free pattern: the value is written
    /// exactly once before any reader exists (Initialize is called before any worker is
    /// spawned), and never mutated afterwards. Reads are race-free under the "publish once,
    /// read many" pattern.
    std::thread::id uiThreadId_{};

    // pImpl (hardening #19) — the COLD, sol2-/subsystem-heavy state lives in
    // `struct Impl` (defined in the src-only header AppControllerImpl.h, included
    // by the AppController*.cpp TUs where its full member types, including sol2,
    // are visible). Lifting it out of this header is what lets AppController.h
    // stop including <sol/sol.hpp> (step 19c), so the ~100 header includers no
    // longer pull sol2 into their compile. Hot, per-frame members stay inline
    // above (zero perf delta). MUST be declared LAST: it is constructed last and
    // destroyed first, and its ctor/dtor are out-of-line in AppController.cpp
    // where Impl is a complete type (incomplete-type unique_ptr discipline).
    // (`struct Impl;` forward-declared publicly near the top — see GetLuaBindingHost.)
    std::unique_ptr<Impl> impl_;
};

#endif
