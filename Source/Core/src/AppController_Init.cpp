// AppController_Init.cpp — bootstrap / initialization cluster extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-service-extraction.md). Holds the strict-order
// startup sequence: Initialize -> WireCoreServices -> InitConfig -> InitBackends
// -> InitFieldCatalog -> InitPlugins -> InitCommands, plus the GitHub-fixture /
// legacy-startup-sweep / field-catalog-snapshot helpers they call. Method
// DECLARATIONS stay in AppController.h; only the definitions moved here, so
// linkage and behavior are identical. Includes are curated to the headers the
// bootstrap bodies reference (matches the AppController_Connectivity.cpp /
// _CatalogAndFieldEdit.cpp companion-TU idiom; no winsock preamble needed — this
// TU pulls no cpr/curl header).
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining AppController bootstrap methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on
#include "AppControllerImpl.h"
#include "FileTimeSeconds.h"
#include "LeftViewHistoryService.h"
#include "GridContextDepsAdapter.h"
#include "Persistence/LocalCacheDbPathPure.h"
#include "LocalCacheManager.h" // direct: AppController.h fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls Cache-> methods.

#include <nlohmann/json.hpp> // direct: AppController.h dropped json.hpp for json_fwd (fan-in Phase 1); this TU constructs nlohmann::json.

#include <algorithm>
#include <array>
#include <chrono>
#include <set>
#include <cctype>
#include <cstdint>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ConfigManager.h"
#include "ConfigSaveWorker.h" // not AI-gated — config saves happen regardless of feature flags

#include "Commands/BuiltinCommands.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/SmatchetScenarioRegistry.h"

#include "FieldCatalogCache.h"
#include "RecentSelections.h"
#include "Sync/LookupFreshnessPure.h"
#include "TimeNowPure.h"
#include "JqlProjectScope.h"

#include "DefaultTrackerBackendFactory.h"
#include "GitHubFixtureBackend.h"
#include "ITrackerBackendFactory.h"
#include "ITrackerIssueMutations.h"
#include "LinearFixtureBackend.h"
#include "PlaneFixtureBackend.h"

#include "LuaAutomationHost.h"
#include "OfflineQueueService.h"
#include "Sync/PendingActionQueueService.h"
#include "EditMetaCacheService.h"
#include "FieldEditPipelineService.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "ProjectComponentsCacheService.h"
#include "ConnectivityMonitorService.h"
#include "AttachmentAppUpdateService.h"
#include "TicketSyncService.h"

#include "Logger.h"
#include "StringUtil.h"
#include "UiThreadAffinity.h"
#include "Views.h"

#include "SmatchetUI.h"
#include "SmatchetToast.h"
#include "EnvUtil.h"
#include "MergeWatchNotifyPure.h"
#include "Platform/Win32Text.h"
#include "SmatchetMergeWatchNotifyServer.h"
#include "Ui/SmatchetFieldRender.h" // the free fn SetCallstackFieldIdHint declared here

#include <ghc/filesystem.hpp>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <unistd.h>
#endif

#include "AiTypes.h"
#include "FileIo.h"
#include "CacheBackendKeyPure.h"
#if defined(SMATCHET_WITH_AI)
#include "AiAssistantController.h"
#include "AiAssistantUiStateAdapter.h"
#include "SmatchetChatPersistWorker.h"
#include "SmatchetUiSession.h"
#endif

namespace {

void LogProcessCwdForScriptsDiagnostics() {

#if defined(_WIN32)

    const std::wstring cwd = smatchet::win32::ReadString(
        [](wchar_t* buffer, unsigned long size) { return GetCurrentDirectoryW(size, buffer); });
    if (!cwd.empty()) {
        LOG_INFO("AppController: process cwd (Win32)=\"%s\"", smatchet::win32::WideToUtf8Lossy(cwd).c_str());
    } else {
        LOG_WARN("AppController: GetCurrentDirectoryW failed err=%lu", static_cast<unsigned long>(GetLastError()));
    }

#elif defined(__APPLE__) || defined(__linux__)

    char cwdBuf[4096];

    if (getcwd(cwdBuf, sizeof(cwdBuf))) {

        LOG_INFO("AppController: process cwd=\"%s\"", cwdBuf);

    } else {

        LOG_WARN("AppController: getcwd failed errno=%d", errno);
    }

#endif
}

// Only referenced from the SMATCHET_WITH_LUA_AUTOMATION init path — guard the
// definition too, or Lua-off configs (UBSan clang job) fail -Werror,-Wunused-function.
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
void LogLuaScriptFileProbe(const char* label, const std::string& path) {

    if (path.empty()) {

        LOG_WARN("AppController: Lua script probe %s: path empty (blocked or unresolved)", label);

        return;
    }

    namespace fs = ghc::filesystem;

    std::error_code ec;

    const bool reg = fs::is_regular_file(fs::path(path), ec);

    LOG_INFO("AppController: Lua script probe %s: path=\"%s\" regular_file=%s ec=%s", label, path.c_str(),

             reg ? "yes" : "no", ec ? ec.message().c_str() : "none");
}
#endif // SMATCHET_WITH_LUA_AUTOMATION

} // namespace

void AppController::Initialize(const std::string& dbPath, const std::string& backendType) {
    // Thin bootstrap sequencer (decompose-top-20-monoliths). Each phase runs in
    // strict order; the ordering, error handling, and early-returns are identical
    // to the former 448-line monolith. `cfg` and `activeTrackerType` are the only
    // values that cross phase boundaries — InitBackends publishes both.
    InitConfig(dbPath, backendType);

    TrackerConfig cfg{};
    const std::string activeTrackerType = InitBackends(cfg);

    InitFieldCatalog(cfg, activeTrackerType);
    InitPlugins(activeTrackerType);
    InitCommands();
}

void AppController::InitializeAtConfiguredLogLevel(const TrackerConfig& cfg, const std::string& dbPath,
                                                   const std::string& backendType) {
    // The level first: InitConfig's path plan and the startup open log at Trace, and a level applied after Initialize
    // (the UI applies the same value again once it has loaded its config) would miss them.
    Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(cfg.LogMinLevel, LogLevel::Info));
    Initialize(dbPath, backendType);
}

void AppController::WireCoreServices() {
    // Construct the deps adapter eagerly so the owned services can capture an interface reference at
    // construction time. The adapter is owned by this AppController and outlives every service (per
    // the destructor ordering: ~AppController joins every pane's streaming-sync worker via
    // `CancelAndJoinAllPaneStreamingSyncs` before any member is destroyed, so the adapter is live for
    // every `deps_.X` call). All constructions are idempotent (`if (!x)` guards).
    // FOCUS-FOLLOWING (not frozen to the default context): the five services below are owned
    // one-per-process and act on whatever pane the user is looking at. Only the replay of the two offline queues
    // goes further: it serves the tracker of every open pane (IOfflineQueueDeps::LatchReplayTargets). Freezing this
    // adapter to `focusedContext()` at Initialize time latched the DEFAULT pane forever, so a cell edit in a Plane pane
    // submitted through the default pane's Jira backend and cache key. `ctx()` now re-resolves `focusedContext()` per
    // call.
    if (!depsAdapter_) {
        depsAdapter_ = std::make_unique<GridContextDepsAdapter>(*this);
    }
    // GLOBAL ConnectivityMonitorService — every connectivity delegator (TickTrackerConnectivityMonitor,
    // the per-frame banner, the recovery/refetch latches) and the adapter's three re-pointed
    // ITicketSyncDeps connectivity setters need a live target from the first frame tick (Phase 3).
    // One instance; every per-pane adapter forwards its connectivity writes here (N writers, one
    // service). Holds the deps-adapter ref.
    if (!connectivity_) {
        connectivity_ = std::make_unique<ConnectivityMonitorService>(*depsAdapter_);
    }
    // AttachmentAppUpdateService — the attachment-open + GitHub app-update delegators (OpenAttachment,
    // ShowAttachmentCollection, CheckForAppUpdate, DownloadAndLaunchInstallerUpdate, …) forward here.
    // Holds the deps-adapter ref; no mutex, no per-context state, so construction order vs the other
    // services is immaterial beyond depsAdapter_ existing (Phase 4).
    if (!attachmentAppUpdate_) {
        attachmentAppUpdate_ = std::make_unique<AttachmentAppUpdateService>(*depsAdapter_);
    }
    // The store for files waiting to be uploaded. Before every service that queues or replays an attachment.
    if (!impl_->attachmentStaging_) {
        impl_->attachmentStaging_ = std::make_unique<smatchet::staging::AttachmentStagingStore>(
            ConfigManager::GetUserDataDirectory(), smatchet::filetime::NowEpochSeconds<std::chrono::system_clock>());
        impl_->attachmentStaging_->SetOwner(smatchet::persistence::CacheFileOwnerId(
            localCacheDbPath_, smatchet::fileio::PathToUtf8(ConfigManager::GetUserDataDirectory())));
        impl_->attachmentStaging_->SetReferencedIdsProvider(
            [this](std::set<std::string>& out) { return impl_->CollectStagedReferencesForCleanup(out); },
            &impl_->stagedLeases_);
    }
    InitAttachmentStagingTickets_();
    // EditMetaCacheService — every editmeta delegator (CanEditFieldForIssue, EnsureIssueEditMetaLoaded,
    // the warm-start path, …) needs a live target from the first tick (Phase 1). Holds the adapter ref.
    if (!editMeta_) {
        editMeta_ = std::make_unique<EditMetaCacheService>(*depsAdapter_);
    }
    // OfflineQueueService — the legacy-pending startup migration below writes to
    // `offlineQueue_->legacyPendingStartupBanner_` (item 12 extraction).
    impl_->InitQueuedDiscards();
    if (!offlineQueue_) {
        offlineQueue_ = std::make_unique<OfflineQueueService>(*depsAdapter_);
    }
    // PendingActionQueueService — comments, worklogs and watches saved while offline; ticked
    // next to the offline queue and driven by the same replay-timer calls (GridContextDepsAdapter).
    if (!pendingActions_) {
        pendingActions_ = std::make_unique<PendingActionQueueService>(*depsAdapter_);
    }
    // IssueTransitionsCacheService — caches per-issue available transitions for the status field combo.
    // Constructed before FieldEditPipelineService (which holds a reference to it and calls
    // InvalidateIssueTransitions after a field edit). Holds the deps adapter by reference.
    if (!transitions_) {
        transitions_ = std::make_unique<IssueTransitionsCacheService>(*depsAdapter_);
    }
    // ProjectComponentsCacheService — per-project component options for the grid's components editor
    // (Pillar 6: saved for offline use). The editor and the post-sync warm reach it from the first tick.
    if (!components_) {
        components_ = std::make_unique<ProjectComponentsCacheService>(*depsAdapter_);
    }
    if (!labelLists_) {
        labelLists_ = std::make_unique<LabelListCacheService>(*depsAdapter_);
    }
    // FieldEditPipelineService — every field-edit delegator (SubmitFieldEdit, SubmitFieldEditNetworkOnly,
    // TryPrepareOfflineFieldEdit, ApplyFieldEditResult) needs a live target from the first tick (Phase 2).
    // Holds the deps adapter + EditMetaCacheService + IssueTransitionsCacheService by reference —
    // all constructed above, all outlive it.
    if (!fieldEdit_) {
        fieldEdit_ = std::make_unique<FieldEditPipelineService>(*depsAdapter_, *editMeta_, *transitions_);
    }
    // TicketSyncService — its `CancelAndJoinActiveStreamingSync` is called by StartRecreateLocalCacheDatabase
    // (which the legacy-pending cleanup may trigger), so it must exist before that path runs (item 11).
    // PANE-FROZEN adapter, unlike the five services above: a TicketSyncService must keep talking to
    // the context it was created for even while another pane holds focus (a focus-following adapter
    // would make the default pane's background sync write into whichever pane is focused). Mirrors
    // what EnsurePaneContextLive does for every non-default pane via paneAdapters_.
    if (!focusedContext().ticketSync_) {
        GridLiveContext& ctx = focusedContext(); // == the default context: focusedPaneId_ is still kDefaultPaneId
        ctx.PaneId = focusedPaneId_;
        std::unique_ptr<GridContextDepsAdapter>& adapter = paneAdapters_[focusedPaneId_];
        if (!adapter) {
            adapter = std::make_unique<GridContextDepsAdapter>(*this, ctx);
        }
        ctx.ticketSync_ = std::make_unique<TicketSyncService>(*adapter);
    }
}

void AppController::PlanLocalCacheLocation_(const std::string& dbPath) {
    // Where the cache lives: a relative or empty path resolves against the user-data directory instead of whatever the
    // process working directory happens to be, and the older locations feed the one-time import. A path the planner
    // must not touch (the in-memory database, a URI) stays as given.
    if (dbPath == ":memory:" || dbPath.compare(0, 5, "file:") == 0) {
        LOG_TRACE("cache.open: path plan: '%s' is used as given (memory or URI), no import candidates", dbPath.c_str());
        localCacheDbPath_ = dbPath;
        return;
    }
    smatchet::persistence::LocalCacheDbPathInputs inputs;
    inputs.Configured = dbPath;
    // SQLite opens its files by UTF-8 name, and these folders can be in the active code page on Windows (#3020).
    inputs.UserDataDir = smatchet::fileio::PathToUtf8(ConfigManager::GetUserDataDirectory());
    std::error_code cwdError;
    const ghc::filesystem::path cwd = ghc::filesystem::current_path(cwdError);
    if (!cwdError) {
        inputs.Cwd = cwd.string();
    }
    inputs.RuntimeAssetDir = smatchet::fileio::PathToUtf8(ConfigManager::GetRuntimeAssetDirectory());
    inputs.SharedUserDataDir = smatchet::fileio::PathToUtf8(ConfigManager::GetPlatformSharedUserDataDirectory());
    inputs.AllowLegacyImport = legacyCacheImportEnabled_;
    const smatchet::persistence::LocalCacheDbPathPlan plan = smatchet::persistence::PlanLocalCacheDbPath(inputs);
    localCacheDbPath_ = plan.Target;
    legacyCacheCandidates_ = plan.LegacyCandidates;
    if (plan.BaseFellBackToCwd) {
        LOG_WARN("AppController: no user-data directory is set; the local cache '%s' resolves against the working "
                 "directory",
                 plan.Target.c_str());
    }
    if (Logger::Instance().ShouldLog(LogLevel::Trace)) {
        const bool absolute = !dbPath.empty() && ghc::filesystem::u8path(dbPath).is_absolute();
        LOG_TRACE("cache.open: path plan: configured='%s' (%s) target='%s' base=%s legacy_import=%s candidates=%zu",
                  dbPath.c_str(), dbPath.empty() ? "empty" : (absolute ? "absolute" : "relative"), plan.Target.c_str(),
                  plan.BaseFellBackToCwd ? "cwd-fallback" : "user-data", inputs.AllowLegacyImport ? "on" : "off",
                  plan.LegacyCandidates.size());
        for (std::size_t i = 0; i < plan.LegacyCandidates.size(); ++i) {
            LOG_TRACE("cache.open: path plan: legacy candidate %zu: '%s'", i, plan.LegacyCandidates[i].c_str());
        }
    }
}

void AppController::InitConfig(const std::string& dbPath, const std::string& backendType) {
    // Record the UI thread identity first. Initialize() is invoked from main() before any
    // background thread is spawned, so this happens-before any worker that could call
    // IsOnUiThread() later. See AppController.h for the full reasoning.
    uiThreadId_ = std::this_thread::get_id();
    // Same publish-once capture into the low-layer registry the sub-AppController blocking
    // wrappers (ConfigManager / P4) query — they can't reach this private uiThreadId_.
    UiThreadAffinity::SetUiThread();

    LOG_INFO("AppController::Initialize backendType=%s dbPath=%s", backendType.c_str(), dbPath.c_str());

    // Start the coalescing config-save worker before anything can enqueue a save. No deps (no
    // dispatcher/LCM); Stop()+join runs early in ~AppController. Not AI-gated.
    smatchet::config_save::Start();

    PlanLocalCacheLocation_(dbPath);

    // The cache opens on a worker (LaunchStartupCacheOpen_, from InitBackends, once the resolved cache key is known).
    // Until it is published `Cache` is null, the gate is up and the state is Opening: nothing syncs, enqueues are
    // refused with "still opening", and every reader null-guards.
    {
        smatchet::persistence::LocalCacheStatus opening;
        opening.State = smatchet::persistence::LocalCacheState::Opening;
        opening.Path = localCacheDbPath_;
        SetLocalCacheStatus_(opening, false);
        cacheRecreating_.store(true);
    }
    initLeftViewHistory_();

    // Multi-grid Slice 1b (ADR-0018 decision 4): seed the default context's cache namespace
    // from the Initialize parameter so nothing observes an empty key during this phase.
    // The one-time legacy→v2 ticket copy + pending-queue key stamp run on the cache-open worker (started from
    // InitBackends) AFTER the authoritative key is resolved from cfg.TrackerType + env hooks (CR-948-1: the
    // Initialize parameter can diverge from the live key — embedded host / standalone CLI —
    // and stamping legacy rows with the parameter's key would orphan them from every read
    // the live path performs). Nothing reads the ticket tables before InitBackends (first
    // ticket read is RefreshLocalData in InitFieldCatalog) and no replay tick runs yet, so
    // deferring the migrations to the resolved key is safe.
    focusedContext().SetCacheBackendKey(ConfigManager::NormalizeViewsBackendKey(backendType));

#if defined(SMATCHET_WITH_AI)
    // Phase 3 of ai-chat-claude-desktop-parity. Start the single coalescing
    // chat-persist worker. It reads the cache through the controller and retries while the open is still running.
    // Stop() runs in ~AppController BEFORE any member destructs so the worker thread is joined while LCM, the
    // dispatcher, and `g_ui` are still valid. The on-append callback runs on the
    // UI thread via `mainThreadDispatcher.PostToMainThread`; it backfills the
    // parallel `assistantHistoryRowIds` so subsequent pin-toggle ops have a row
    // id to flip. Guard against shrink/clear races by re-checking the index
    // against the current vector size — clear-chat may have run between the
    // worker's INSERT and the dispatcher drain. The worker resolves the cache per op
    // through atomic_load (never a reference captured here): a cache recreate swaps
    // `Cache` at runtime and frees the old manager, which a held `*Cache` would dangle on.
    smatchet::ai::chat_persist::Start([this]() { return std::atomic_load(&Cache); }, mainThreadDispatcher,
                                      [](std::size_t idx, std::int64_t rowId) {
                                          // Only an unfilled slot (a real row id is always positive): a late reply
                                          // for a message of a history that has since been replaced (a reopened
                                          // cache) must not land on a loaded row.
                                          if (idx < g_ui.assistantHistoryRowIds.size() &&
                                              g_ui.assistantHistoryRowIds[idx] <= 0) {
                                              g_ui.assistantHistoryRowIds[idx] = rowId;
                                          }
                                      });
#endif

    // Construct the deps adapter + owned single-responsibility services (extracted to keep
    // InitConfig under the function-size cap — god-object decomposition).
    WireCoreServices();
    // Construct LuaAutomationHost so `AddAutomationLogSink` calls from plugins'
    // OnEarlyInit have a target (item 14 extraction, Phase 1A).
    if (!impl_->luaHost_) {
        impl_->luaHost_ = std::make_unique<LuaAutomationHost>();
    }
    // Drain sinks buffered by AddAutomationLogSink calls during OnEarlyInit (which runs
    // before Initialize). From this point forward AddAutomationLogSink forwards directly.
    for (auto& s : pendingLogSinks_) {
        impl_->luaHost_->AddAutomationLogSink(std::move(s));
    }
    pendingLogSinks_.clear();
}

std::string AppController::InitBackends(TrackerConfig& cfgOut) {
    TrackerConfig cfg = ConfigManager::Load();

    // Hidden-pane LRU cap (multi-grid Slice 5a, plan item 21): cache the config knob once so
    // TickAllContexts never reads config on the per-frame path. 0/negative → default 4.
    hiddenPaneResidentCap_ = cfg.HiddenPaneResidentCap > 0 ? static_cast<std::size_t>(cfg.HiddenPaneResidentCap) : 4;

    std::string activeTracker = cfg.TrackerType;

    if (activeTracker.empty()) {

        activeTracker = "Jira";
    }

    // Slice 2 of docs/plans/shipped/autonomous-debugging-no-creds.md — env-hook
    // override for the Plane backend. When SMATCHET_TEST_PLANE_BACKEND_FIXTURE
    // is set, swap in a fixture-driven backend factory before the default is
    // constructed. Sibling Jira/GitHub hooks land adjacent.
    if (!backendFactory_) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform read-only; _dupenv_s is MSVC-only
#endif
        const char* planeFixtureEnv = std::getenv("SMATCHET_TEST_PLANE_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
        if (planeFixtureEnv && planeFixtureEnv[0] != '\0') {
            LOG_INFO("AppController: SMATCHET_TEST_PLANE_BACKEND_FIXTURE=%s — installing PlaneFixtureBackend factory.",
                     planeFixtureEnv);
            backendFactory_ = smatchet::plane::MakePlaneFixtureBackendFactory(std::string(planeFixtureEnv));
            activeTracker = "Plane";
            cfg.TrackerType = activeTracker;
        }
    }

    // Slice 4 of docs/plans/linear-tracker-backend.md — the Linear sibling
    // of the Plane fixture hook above. SMATCHET_TEST_LINEAR_BACKEND_FIXTURE=<path>
    // swaps in a fixture-driven Linear backend (no GraphQL, no API key) so the
    // zero-credentials scenario replay covers the Linear read path too.
    if (!backendFactory_) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform read-only; _dupenv_s is MSVC-only
#endif
        const char* linearFixtureEnv = std::getenv("SMATCHET_TEST_LINEAR_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
        if (linearFixtureEnv && linearFixtureEnv[0] != '\0') {
            LOG_INFO(
                "AppController: SMATCHET_TEST_LINEAR_BACKEND_FIXTURE=%s — installing LinearFixtureBackend factory.",
                linearFixtureEnv);
            backendFactory_ = smatchet::linear::MakeLinearFixtureBackendFactory(std::string(linearFixtureEnv));
            activeTracker = "Linear";
            cfg.TrackerType = activeTracker;
        }
    }

    MaybeInstallGitHubFixtureFactory(activeTracker);

    if (!backendFactory_) {
        backendFactory_ = std::make_unique<DefaultTrackerBackendFactory>();
    }
    // atomic_store: off-thread workers read Backend via std::atomic_load (ADR 0012); a plain
    // assignment would data-race those reads on the shared_ptr instance (C++14).
    GridLiveContext& ctx = focusedContext();
    // Re-stamp the cache namespace with the RESOLVED tracker — an env fixture hook above may
    // have overridden the configured type (multi-grid Slice 1b).
    ctx.SetCacheBackendKey(smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    std::atomic_store(&ctx.Backend, std::shared_ptr<ITrackerBackend>(backendFactory_->Create(activeTracker, cfg)));
    if (!ctx.Backend) {
        LOG_ERROR("AppController: tracker backend factory returned null for type '%s'.", activeTracker.c_str());
    } else {
        // Thread the app-lifetime shutdown cancel token into the new backend's mutation path, so a
        // blocking UpdateIssueFields running inside an automation worker aborts when shutdown raises
        // the token (see ~AppController). No-op on backends without a cancellable mutation path.
        if (ITrackerIssueMutations* mutations = ctx.Backend->Mutations()) {
            mutations->SetMutationCancelToken(automationShutdownCancel_);
        }
        // The site this client is bound to: the user can switch sites before the first sync runs.
        if (ctx.ticketSync_) {
            ctx.ticketSync_->NoteInstalledBackendKey(ctx.CacheBackendKeyCopy());
        }
        LOG_INFO("AppController: %s backend initialized.", ctx.Backend->Connectivity().GetTrackerType().c_str());
    }

    const std::string activeTrackerType = ctx.Backend ? ctx.Backend->Connectivity().GetTrackerType() : "Unknown";

    // The cache opens now, on a worker, against the authoritative resolved key (CR-948-1): the same key every live
    // read/write path queries. The one-time migrations run there before the cache is published, so before the first
    // ticket read or replay tick, and before the legacy sweeps (which archive pending rows: archived rows must carry
    // stamped keys).
    StartupCacheOpenRequest openRequest;
    openRequest.TargetPath = localCacheDbPath_;
    openRequest.LegacyCandidates = legacyCacheCandidates_;
    openRequest.FocusedCacheKey = smatchet::cache_keys::CacheKeyForUnstampedRows(cfg, ctx.CacheBackendKeyCopy());
    openRequest.Rekeys = smatchet::cache_keys::LegacyCacheKeyRekeys(cfg);
    openRequest.ActiveTrackerType = activeTrackerType;
    LaunchStartupCacheOpen_(std::move(openRequest));

    // Publish the resolved config, which an env hook may have mutated, so the next phase
    // builds its field-catalog cache key from the exact TrackerConfig the backend used.
    cfgOut = cfg;
    return activeTrackerType;
}

void AppController::MaybeInstallGitHubFixtureFactory(const std::string& activeTracker) {
    // Slice 1 of docs/plans/shipped/autonomous-debugging-no-creds.md — env-hook to
    // swap the default tracker factory for a fixture-backed GitHub backend
    // when SMATCHET_TEST_GITHUB_BACKEND_FIXTURE=<path> is set AND the active
    // tracker is GitHub. Keeps the no-credentials debug loop able to drive
    // scenarios against a deterministic ticket set without consulting the PAT.
    if (backendFactory_) {
        return;
    }
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform read-only; _dupenv_s is MSVC-only
#endif
    const char* githubFixture = std::getenv("SMATCHET_TEST_GITHUB_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (!githubFixture) {
        return;
    }
    const std::string fixturePath(githubFixture);
    if (fixturePath.empty()) {
        return;
    }
    const std::string lowerActive = ToLowerAsciiCopy(activeTracker);
    if (lowerActive != "github") {
        LOG_WARN("AppController: SMATCHET_TEST_GITHUB_BACKEND_FIXTURE set but active "
                 "tracker is '%s', not 'GitHub' — ignoring fixture override.",
                 activeTracker.c_str());
        return;
    }
    LOG_INFO("AppController: SMATCHET_TEST_GITHUB_BACKEND_FIXTURE=%s — installing "
             "fixture-backed GitHub factory (no HTTP, no PAT lookup).",
             fixturePath.c_str());
    class FixtureGitHubFactory : public ITrackerBackendFactory {
      public:
        explicit FixtureGitHubFactory(const std::string& path) : path_(path) {}
        std::unique_ptr<ITrackerBackend> Create(const std::string& trackerType, const TrackerConfig& cfg) override {
            const std::string lower = ToLowerAsciiCopy(trackerType);
            if (lower == "github") {
                return std::make_unique<smatchet::github::GitHubFixtureBackend>(path_, std::string(), std::string(),
                                                                                /*includePullRequests=*/true);
            }
            // Non-GitHub backends fall through to the default factory shape.
            DefaultTrackerBackendFactory fallback;
            return fallback.Create(trackerType, cfg);
        }

      private:
        std::string path_;
    };
    backendFactory_ = std::make_unique<FixtureGitHubFactory>(fixturePath);
}

void AppController::InitFieldCatalog(const TrackerConfig& cfg, const std::string& activeTrackerType) {
    const std::string fileBase = ConfigManager::GetRuntimeAssetDirectory();

    // Latch the scripts root through the same helper the pre-Initialize path resolves against, so
    // the member and the OnEarlyInit fallback can never disagree (#2144). Cleared first because
    // the helper returns the member when it is already set: a re-Initialize must re-derive from
    // the current asset directory rather than keep the previous run's root.
    luaScriptsDirectory_.clear();
    luaScriptsDirectory_ = LuaScriptsRootDirectory();

    LOG_INFO("AppController: ConfigManager files base %s (len=%zu); luaScriptsDirectory=\"%s\"",

             fileBase.empty() ? "empty" : "set", fileBase.size(), luaScriptsDirectory_.c_str());

    LogProcessCwdForScriptsDiagnostics();

#if defined(SMATCHET_WITH_LUA_AUTOMATION)

    LogLuaScriptFileProbe("SmatchetHooks.lua", ResolveLuaScriptPath("SmatchetHooks.lua"));

    LogLuaScriptFileProbe("Automation.lua", ResolveLuaScriptPath("Automation.lua"));

#else

    LOG_INFO("AppController: SMATCHET_WITH_LUA_AUTOMATION off — no Lua init in this build.");

#endif

    // Defer SyncWithBackend to first SmatchetUI::Draw so active view JQL/fields are

    // applied first — avoids fetching issues twice at startup.

    // The full-table cache read runs on a worker (Pillar 2); the grid reads as loading until it lands.
    RefreshLocalDataAsync();

    // The saved field catalog is read on a worker (Pillar 2); PollStartupCatalogRestore installs it, and the grid's
    // fetch-or-skip decision for the startup catalog waits for that.
    LaunchStartupCatalogRestore_(cfg, activeTrackerType);
}

void AppController::InitPlugins(const std::string& activeTrackerType) {
    TrackerConfig jiraCfgForEditMetaWarmup{};

    if (activeTrackerType == "Jira") {

        // Load before InitLua(): avoids parsing smatchet_config.json immediately after Lua init on MinGW release.

        jiraCfgForEditMetaWarmup = ConfigManager::Load();
    }

    InitLua();

    // Phase 4b of docs/plans/shipped/smatchet-merge-watcher.md — start the localhost
    // notify endpoint AFTER the main-thread dispatcher is initialised (it's a
    // member initialiser, ready since the AppController ctor) and BEFORE Lua
    // setup since the endpoint is independent of plugin state. Best-effort —
    // a bind failure (port-in-use, or no socket lib) logs a WARN and Smatchet
    // keeps running, so the daemon's shell bridge falls through to Windows native BurntToast.
    // Off unless the user opts in (SMATCHET_MERGE_WATCH_NOTIFY=1): the endpoint serves one developer
    // tool, and an install that does not use it should not hold a listening port.
    if (MergeWatchNotifyPure::IsMergeWatchNotifyOptedIn(smatchet::env::ReadVar("SMATCHET_MERGE_WATCH_NOTIFY"))) {
        mergeWatchNotifyServer_ = std::make_unique<SmatchetMergeWatchNotifyServer>();
        mergeWatchNotifyServer_->Start(*this);
    }

#if defined(SMATCHET_WITH_LUA_AUTOMATION)

    // One-time trust-on-adoption seed BEFORE the first hook run: on the first launch after the
    // consent gate ships, the scripts already in the user's Scripts/ dir are fingerprinted as
    // approved so an existing SmatchetHooks.lua keeps loading. Everything dropped in afterwards
    // must be explicitly approved. No-op on every subsequent launch.
    SeedLuaScriptConsentIfNeeded();

    RunLuaSetupScript("SmatchetHooks.lua");

    impl_->automationWorker_ = std::thread(&AppController::Impl::AutomationWorkerLoop, impl_.get());

#endif

    if (activeTrackerType == "Jira") {

        WarmIssueTypeEditMetaAtStartAsync(std::move(jiraCfgForEditMetaWarmup));
    }
}

namespace {

// One-time audit per design doc §2.8 (see InitCommands): logs saved Jira views whose JQL has no project scope.
// Runs on a worker and only reads; a backend with no saved views bucket yet has nothing to audit.
void LogViewsWithoutProjectScope() {
    try {
        const TrackerConfig auditCfg = ConfigManager::Load();
        if (auditCfg.TrackerType == "Jira" || auditCfg.TrackerType.empty()) {
            const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
            const auto bucket = disk.Backends.find(ConfigManager::NormalizeViewsBackendKey(auditCfg.TrackerType));
            if (bucket == disk.Backends.end()) {
                return;
            }
            std::string namesList;
            size_t count = 0;
            for (const auto& v : bucket->second.Views) {
                if (!JqlProjectScope::HasProjectScope(v.Jql)) {
                    if (!namesList.empty()) {
                        namesList += ", ";
                    }
                    namesList += v.Name;
                    ++count;
                }
            }
            if (count > 0) {
                LOG_INFO("Views without project scope: [%s]", namesList.c_str());
            }
        }
    } catch (const std::exception& ex) {
        LOG_WARN("AppController::Initialize: project-scope audit failed: %s", ex.what());
    } catch (...) {
        LOG_WARN("AppController::Initialize: project-scope audit failed: unknown exception");
    }
}

} // namespace

void AppController::InitCommands() {
    // Scenario runner — constructed before the registry so scenario.* commands
    // can capture a reference to it in their handlers.
    scenarioRunner_ = std::make_unique<smatchet::cmd::ScenarioRunner>();
    // Slice 5 of docs/plans/shipped/autonomous-debugging-no-creds.md — pure refactor.
    // The 14-entry RegisterFactory block lives in SmatchetScenarioRegistry.cpp
    // so adding/removing a scenario is one edit in a self-contained TU. The
    // snapshot test tests/Core/SmatchetScenarioRegistry.test.cpp pins
    // the registered name set.
    smatchet::cmd::RegisterAllScenarios(*scenarioRunner_);

    // Unified Command System — register the catalog last so handlers can capture
    // references to AppController state that's now fully wired (tracker backend,
    // Lua host, offline queue, etc.). See docs/plans/shipped/command-system-plan.md.
    try {
        commandRegistry_ = std::make_unique<smatchet::cmd::CommandRegistry>();
        commandRegistry_->LoadRecents();
        smatchet::cmd::RegisterBuiltinCommands(*commandRegistry_, *this);
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController::Initialize: CommandRegistry init failed: %s", ex.what());
        // Surface as a degraded registry rather than aborting startup — CLI / MCP
        // / Lua callers will see `not-connected` or empty `commands.list`.
        commandRegistry_.reset();
    } catch (...) {
        LOG_ERROR("AppController::Initialize: CommandRegistry init failed: unknown exception");
        commandRegistry_.reset();
    }

    // Recent dropdown picks (RecentSelections.h): read once here; from now on a pick is saved through
    // the config-save worker, never on the frame thread. A failure leaves the list empty.
    try {
        bool configUnreadable = false;
        const nlohmann::json mergedConfig = ConfigManager::LoadMergedConfigJson(&configUnreadable);
        smatchet::recents::LoadSharedFromConfigJson(mergedConfig, configUnreadable);
    } catch (const std::exception& ex) {
        LOG_WARN("AppController::Initialize: recent dropdown picks not loaded: %s", ex.what());
    }

    // One-time audit per design doc §2.8: list saved views whose JQL has no
    // project scope. With no global project key, those views
    // broaden to "all projects you can read".
    // Pillar 2: it only logs, so it reads the config and views files on a worker. It is read-only: a backend with no
    // saved views bucket yet has nothing to audit, and bootstrapping that bucket is the UI's job (Views::EnsureLoaded),
    // so a worker never writes the views file here.
    static bool s_loggedViewsWithoutProjectScope = false;
    if (!s_loggedViewsWithoutProjectScope) {
        s_loggedViewsWithoutProjectScope = true;
        try {
            LaunchBackgroundTask(&LogViewsWithoutProjectScope);
        } catch (const std::exception& ex) {
            // Only a log line: a launch that cannot start a thread skips the audit instead of failing startup.
            LOG_WARN("AppController::Initialize: project-scope audit not started: %s", ex.what());
        }
    }

    // Seed the callstack-field syntax-highlight hint from persisted config at startup.
    // Without this, g_callstackFieldId stays empty until the Annotate window first
    // hydrates (AnnotateAnalysisUi_Config.cpp::HydrateAnnotateCfgDiskOnce) — so opening
    // a configured callstack field's grid cell / long-text editor before ever visiting
    // the Annotate window rendered it as plain markdown instead of C++-coloured. Seeding
    // here makes the hint live for the whole session regardless of UI navigation order.
    try {
        SetCallstackFieldIdHint(ConfigManager::LoadAnnotateAnalysis().CallstackTrackerFieldId);
    } catch (const std::exception& ex) {
        LOG_WARN("AppController::Initialize: callstack-field hint seed failed: %s", ex.what());
    } catch (...) {
        LOG_WARN("AppController::Initialize: callstack-field hint seed failed: unknown exception");
    }

#if defined(SMATCHET_WITH_AI)
    // Construct the Smatchet Assistant controller last so it captures a settled config
    // snapshot (ConfigManager::Load() above already populated all Ai* fields). The
    // controller spawns its worker thread in its own constructor — no further wiring
    // needed. Lifetime contract: destroyed at the top of ~AppController.
    try {
        impl_->aiAssistant_ =
            std::make_unique<AiAssistantController>(mainThreadDispatcher, GetGlobalAiAssistantUiState());
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController::Initialize: AiAssistantController init failed: %s", ex.what());
        impl_->aiAssistant_.reset();
    } catch (...) {
        LOG_ERROR("AppController::Initialize: AiAssistantController init failed: unknown exception");
        impl_->aiAssistant_.reset();
    }
#endif
}
