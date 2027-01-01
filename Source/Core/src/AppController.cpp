// winsock2.h must be the FIRST Win32-related include in this TU. Several headers below
// (ghc::filesystem, ConfigManager.h on Windows, ImGui backends) transitively pull
// <windows.h>, which auto-includes the legacy <winsock.h> unless WIN32_LEAN_AND_MEAN is
// defined. cpr/curl (via TrackerHttpUtils.h) then includes <winsock2.h>, which fires
// `#warning Please include winsock2.h before windows.h` from MinGW's headers. Putting the
// winsock2 block at the very top avoids both the warning and the symbol-conflict it
// foreshadows.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#endif

#include "AppController.h"
#include "LeftViewHistoryService.h"
#include "AppControllerImpl.h"
#include "GridContextDepsAdapter.h"
#include "GridPaneEvictionPolicy.h"
#include "LocalCacheManager.h" // direct: AppController.h now fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls Cache-> methods.
#include <nlohmann/json.hpp> // direct: AppController.h dropped json.hpp for json_fwd (fan-in Phase 1); this TU constructs nlohmann::json.

#include <algorithm>
#include <array>

#include <chrono>

#include <cctype>

#include <cstddef>
#include <cstdint>

#include <cerrno>

#include <cstdio>

#include <cstdlib>

#include <ctime>

#include <exception>

#include <fstream>
#include <functional>
#include <future>

#include <mutex>
#include <sstream>

#include <string>
#include <system_error>

#include <thread>

#include <unordered_set>

#include <utility>

#include <vector>

#include "BackendAuditTrail.h"
#include "BackgroundTaskFirewall.h"
#include "BackgroundWorkerReap.h"
#include "ConfigManager.h"

#include "Commands/BuiltinCommands.h"

#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/SmatchetScenarioRegistry.h"

#include "FieldCatalogCache.h"

#include "Ui/SmatchetFieldRender.h"

#include <ghc/filesystem.hpp>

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
#include "Persistence/FieldEditAuditSource.h"
#include "FieldEditPipelineService.h"
#include "ConnectivityMonitorService.h"
#include "AttachmentAppUpdateService.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "ProjectComponentsCacheService.h"

#include "PaneSyncKickPolicy.h"

#include "SalientRosterResolve.h"
#include "Sync/MembershipDiffPure.h"
#include "Sync/TicketChangeDiffPure.h"
#include "SmatchetTicketChangeNotifications.h"

#include "TicketSyncService.h"
#include "Tracker/StreamedFetchCollect.h"

#include "TrackerHttpUtils.h"
#include "TunableLimits.h"

#include "JqlProjectScope.h"
#include "Logger.h"

#include "StringUtil.h"
#include "UiThreadAffinity.h"

#include "Views.h"

#include "SmatchetUI.h"
#include "UiPerfMonitor.h" // SMATCHET_UI_PERF_SCOPE for TickAllContexts (multi-grid concurrent-sync perf scope)

#include "SmatchetToast.h"
#include "SmatchetMergeWatchNotifyServer.h"

#include "AiTypes.h"
#include "DraftStore.h"
#include "ConfigSaveWorker.h" // not AI-gated — config saves happen regardless of feature flags
#if defined(SMATCHET_WITH_AI)
#include "AiAssistantController.h"
#include "AiAssistantUiStateAdapter.h"
#include "SmatchetChatPersistWorker.h"
#include "SmatchetUiSession.h"
#endif

#if defined(SMATCHET_BUILD_UI_TESTS)
extern "C" bool SmatchetUiTestQuitRequestsHeld(); // AppController_HostIntegration.cpp
#endif

namespace {

std::mutex g_TrackerIssueFetchMutex;

} // namespace

void AppController::SetBackendFactory(std::unique_ptr<ITrackerBackendFactory> factory) {
    backendFactory_ = std::move(factory);
}

TrackerReachabilityProbeResult AppController::ProbeTrackerCredentials(const TrackerConfig& probeCfg) {
    TrackerReachabilityProbeResult result;
    if (!backendFactory_) {
        result.Kind = TrackerReachabilityProbeKind::ServiceUnavailable;
        result.Diagnostic = "Backend factory not initialized.";
        return result;
    }
    // Throwaway instance built from the caller's cfg (the factory contract already
    // forbids disk re-reads), so unsaved buffer credentials can be probed safely.
    const std::unique_ptr<ITrackerBackend> probeBackend = backendFactory_->Create(probeCfg.TrackerType, probeCfg);
    if (!probeBackend) {
        result.Kind = TrackerReachabilityProbeKind::ServiceUnavailable;
        result.Diagnostic = "No backend available for tracker type '" + probeCfg.TrackerType + "'.";
        return result;
    }
    return probeBackend->Connectivity().ProbeReachability(probeCfg);
}

// Out-of-line definition (ODR-use in map lookups; C++14).
const std::string AppController::kDefaultPaneId = "main";

// pImpl (hardening #19): COLD, sol2-/subsystem-heavy state moved off AppController.h so the
// header no longer needs <sol/sol.hpp>. `struct AppController::Impl` is now defined in the
// src-only AppControllerImpl.h (included above) where its sol2 / subsystem member types are
// complete. The out-of-line ctor/dtor here keep the incomplete-type unique_ptr<Impl> in the
// header legal.
AppController::AppController()
    : automationShutdownCancel_(std::make_shared<std::atomic<bool>>(false)), impl_(std::make_unique<Impl>(*this)) {
    // Multi-grid (ADR-0018): the default context is created here — not lazily — and is
    // PERMANENT, so focusedContext()'s fallback stays valid for the controller's entire
    // lifetime (delegators, the deps adapter, and the destructor all assume it exists).
    gridContexts_[kDefaultPaneId] = std::make_unique<GridLiveContext>();
    focusedPaneId_ = kDefaultPaneId;
    focusedContextPtr_ = gridContexts_.find(kDefaultPaneId)->second.get();
}

// Never null: impl_ is built in the ctor init list, before any plugin OnEarlyInit or Initialize call (#2144).
LuaScriptLibraryService& AppController::luaScriptLibrary() const { return impl_->luaScriptLibrary_; }

// Sol-free accessor to the Lua binding host. AppController::Impl implements ILuaBindingHost in
// the Lua build; returns nullptr in the no-Lua build (Impl has no such base there). Keeps sol2
// out of AppController.h — hardening #19c. (ILuaBindingHost is complete here via AppControllerImpl.h.)
ILuaBindingHost* AppController::GetLuaBindingHost() {
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    return impl_.get();
#else
    return nullptr;
#endif
}

// The user's own work that is still pending when the app closes. Undoable actions still inside their undo
// window (a cleared chat) become final now, while the workers they write through are
// still running. A discarded edit's kept text goes with the edit; what does not finish in time is flushed again with
// the ticket saves. The typed-text drafts are written as always meanwhile, and a last time once the creates still
// running have settled theirs (#3581, ~AppController). All are no-ops when nothing is pending.
static void SettleUserWorkBeforeShutdown(smatchet::sync::QueuedRowDiscards* discards) {
    SmatchetToastManager::Instance().CommitPendingUndos();
    if (discards != nullptr && !discards->Flush(std::chrono::seconds(1))) {
        LOG_WARN("AppController shutdown: a discard is still running; the text kept for it can come back.");
    }
}

// Runs `queue`, the shutdown's queueing of the unsent field edits or other writes, on a worker (never the UI thread: it
// writes SQLite) and joins it here while the cache is still alive. Called once every background worker is joined (see
// QueueUnsentFieldEditsAfterJoin_). Nothing escapes: a throw out of ~AppController would terminate. A template, not a
// std::function, so handing `queue` over allocates nothing outside the guarded calls below.
template <typename Queue> static void QueueUnsentFieldEditsOnWorker(const Queue& queue) {
    const auto started = std::chrono::steady_clock::now();
    std::future<void> worker;
    try {
        worker = std::async(std::launch::async, [&queue]() { queue(); });
    } catch (const std::system_error& ex) {
        // No thread can be made. No frame runs any more, so this thread is the only one left to save the edits on.
        LOG_WARN("cache.shutdown: no worker for the unsent field edits (%s); queueing them on this thread", ex.what());
        try {
            queue();
        } catch (...) { // a throw out of ~AppController would terminate
            LOG_ERROR("cache.shutdown: queueing the unsent field edits on this thread failed; they are lost");
        }
        return;
    } catch (const std::exception& ex) { // a throw out of ~AppController would terminate
        LOG_ERROR("cache.shutdown: the unsent field edits could not be queued and are lost: %s", ex.what());
        return;
    }
    try {
        worker.get();
    } catch (const std::exception& ex) {
        LOG_ERROR("cache.shutdown: queueing the unsent field edits failed: %s", ex.what());
    } catch (...) {
        LOG_ERROR("cache.shutdown: queueing the unsent field edits failed with a non-std exception");
    }
    LOG_INFO(
        "cache.shutdown: unsent field edits handled in %lld ms",
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()));
}

// The comments, worklogs and creates whose task a quit destroyed unrun (#2826), each on its own: one that fails costs
// that one only.
static void QueueUnrunWrites(const std::vector<UnrunWrite>& writes) {
    for (const UnrunWrite& write : writes) {
        const FieldEditAuditSource::ScopedOverride attribution(
            write.AuditSource != nullptr ? write.AuditSource : FieldEditAuditSource::kUi);
        bool queued = false;
        try {
            queued = write.QueueOffline && write.QueueOffline();
        } catch (const std::exception& ex) {
            LOG_ERROR("cache.shutdown: queueing %s threw: %s", write.What.c_str(), ex.what());
        }
        if (queued) {
            LOG_INFO("cache.shutdown: %s was cut off by the quit; it is in the offline queue or already sent",
                     write.What.c_str());
        } else {
            LOG_ERROR("cache.shutdown: %s was cut off by the quit and could not be queued; it is lost",
                      write.What.c_str());
        }
    }
}

// The grid edits a quit left unsent (#2448) and the rows of every field-edit job a quit destroyed unrun (#2700) go to
// the offline queue, so they replay on the next start. Called once every background worker is joined: an in-flight
// commit has queued or sent itself by then, so these land after it, and no job can still stash rows behind them.
void AppController::QueueUnsentFieldEditsAfterJoin_() {
    std::vector<UnrunFieldEditJob> unrun;
    std::vector<UnrunWrite> writes;
    {
        std::lock_guard<std::mutex> lock(impl_->unrunFieldEditsMutex_);
        unrun.swap(impl_->unrunFieldEdits_);
        writes.swap(impl_->unrunWrites_);
        impl_->unrunFieldEditsTaken_ = true;
    }
    if (!writes.empty()) {
        // On their own worker, so the field edits below do not decide whether these are saved.
        QueueUnsentFieldEditsOnWorker([&writes]() { QueueUnrunWrites(writes); });
    }
    UnsentFieldEdits& edits = impl_->unsentFieldEdits_;
    if (!edits.InFlightStarted && edits.Waiting.empty() && unrun.empty()) {
        return;
    }
    FieldEditPipelineService* const service = fieldEdit_.get();
    if (service == nullptr) { // never initialized: nothing could have been edited, but say so rather than drop rows
        const bool inFlightUnrun = edits.InFlightStarted && !edits.InFlightStarted->load();
        LOG_WARN("cache.shutdown: no field-edit service; %zu unsent field edit(s) and %zu unrun job(s) are lost",
                 edits.Waiting.size() + (inFlightUnrun ? edits.InFlight.size() : 0u), unrun.size());
        return;
    }
    QueueUnsentFieldEditsOnWorker([this, service, &edits, &unrun]() {
        // The grid's edits first, on their own: a failure while building a job's rows below must not cost them.
        if (edits.InFlightStarted || !edits.Waiting.empty()) {
            try {
                (void)QueueUnsentFieldEdits(*service, edits);
            } catch (const std::exception& ex) {
                LOG_ERROR("cache.shutdown: queueing the grid's unsent field edits failed: %s", ex.what());
            }
        }
        // A job that never ran was dispatched in the last frames before the quit, so it is the newest work: its rows
        // go after the grid's (replay sends oldest first, so a later edit of the same cell lands last).
        if (!unrun.empty()) {
            (void)QueueUnrunFieldEditJobs_(unrun);
        }
    });
}

namespace {

std::vector<UnrunFieldEditRow> RowsToQueue(const UnrunFieldEditJob& job) {
    if (job.Replan) {
        try {
            return job.Replan();
        } catch (const std::exception& ex) {
            LOG_WARN("cache.shutdown: a field-edit job keeps the values planned when it started: %s", ex.what());
        }
    }
    return job.Rows;
}

} // namespace

std::size_t AppController::QueueUnrunFieldEditJobs_(const std::vector<UnrunFieldEditJob>& jobs) {
    std::size_t queued = 0;
    std::size_t lost = 0;
    for (const UnrunFieldEditJob& job : jobs) {
        if (!job.Field) {
            LOG_ERROR("cache.shutdown: a field-edit job that never ran has no field; its %zu row(s) are lost",
                      job.Rows.size());
            lost += job.Rows.size();
            continue;
        }
        const FieldEditAuditSource::ScopedOverride attribution(job.AuditSource != nullptr ? job.AuditSource
                                                                                          : FieldEditAuditSource::kUi);
        for (const UnrunFieldEditRow& row : RowsToQueue(job)) {
            // Each row is queued before the next is built, which may edit the same ticket again and needs its base.
            std::string error;
            try { // one row's failure costs that row only
                const PendingActionSubmitResult result =
                    QueueFieldEditWithoutSending(job.Target, row.IssueId, *job.Field, row.Values);
                if (result.K == PendingActionSubmitResult::Kind::Queued) {
                    ++queued;
                    continue;
                }
                error = result.Error;
            } catch (const std::exception& ex) {
                error = ex.what();
            }
            LOG_ERROR("cache.shutdown: the edit of %s by a job that never ran could not be queued and is lost: %s",
                      row.IssueId.c_str(), error.c_str());
            ++lost;
        }
    }
    LOG_INFO("cache.shutdown: %zu row(s) of %zu field-edit job(s) that never ran are in the offline queue; %zu lost",
             queued, jobs.size(), lost);
    return queued;
}

void AppController::StashUnrunFieldEdits(UnrunFieldEditJob job) {
    const std::size_t rows = job.Rows.size();
    job.AuditSource = FieldEditAuditSource::Current(); // the lane calls this under the submitter's
    bool lost = false;
    {
        std::lock_guard<std::mutex> lock(impl_->unrunFieldEditsMutex_);
        lost = impl_->unrunFieldEditsTaken_;
        if (!lost) {
            impl_->unrunFieldEdits_.push_back(std::move(job));
        }
    }
    if (lost) {
        LOG_ERROR("cache.shutdown: %zu row(s) of a field-edit job that never ran arrived after the shutdown queued the "
                  "unsent edits; they are lost",
                  rows);
        return;
    }
    LOG_INFO("cache.shutdown: a field-edit job that never ran left %zu row(s); they are queued once the workers are "
             "joined",
             rows);
}

void AppController::StashUnrunWrite(UnrunWrite write) {
    const std::string what = write.What;
    write.AuditSource = FieldEditAuditSource::Current();
    bool lost = false;
    {
        std::lock_guard<std::mutex> lock(impl_->unrunFieldEditsMutex_);
        lost = impl_->unrunFieldEditsTaken_;
        if (!lost) {
            impl_->unrunWrites_.push_back(std::move(write));
        }
    }
    if (lost) {
        LOG_ERROR("cache.shutdown: %s never ran and arrived after the shutdown queued the unsent writes; it is lost",
                  what.c_str());
    }
}

std::shared_ptr<smatchet::cmd::SerialWorkLane> AppController::TicketWriteLane() { return impl_->ticketWriteLane_; }

void AppController::BeginClosing() {
    closing_.store(true);
    mainThreadDispatcher.BeginShutdown();
}

UnsentFieldEdits AppController::StashUnsentFieldEdits(UnsentFieldEdits edits) {
    UnsentFieldEdits previous = std::move(impl_->unsentFieldEdits_);
    impl_->unsentFieldEdits_ = std::move(edits);
    return previous;
}

AppController::~AppController() {
    // Shutdown ordering matters here — every background thread that can post to mainThreadDispatcher
    // or read `this` via __smatchet_app must be joined BEFORE member destruction begins. This
    // matches the contract described in MainThreadDispatcher.h and AppController_LuaBindings.cpp.

    // Phase 4b of docs/plans/shipped/smatchet-merge-watcher.md — stop the merge-watch
    // HTTP server FIRST. Its listen thread queues toast-append lambdas via
    // mainThreadDispatcher; the join here guarantees no late post races
    // BeginShutdown() below.
    if (mergeWatchNotifyServer_) {
        mergeWatchNotifyServer_->Stop();
        mergeWatchNotifyServer_.reset();
    }
    SettleUserWorkBeforeShutdown(impl_->queuedDiscards_.get()); // undo windows close
#if defined(SMATCHET_WITH_AI)
    // Drop the AI assistant first — its worker may still be inside SendStreaming. The
    // dtor flips the cancel atom + joins; only after the join can the main-thread
    // dispatcher safely BeginShutdown(), because callbacks already in flight will
    // hand off through `mainThreadDispatcher.PostToMainThread` (still accepting posts
    // at this instant) and the controller's join blocks until those callbacks return.
    impl_->aiAssistant_.reset();
    // Phase 3 of ai-chat-claude-desktop-parity. Stop the chat-persist worker after
    // the AI assistant finishes (no more new Enqueue calls from a streaming callback)
    // but BEFORE `mainThreadDispatcher.BeginShutdown()` and before LCM destructs at
    // member-destruction time. Stop drains pending ops within 250 ms then joins the
    // worker thread. Pillar 3 — no detached thread may outlive `Cache`.
    smatchet::ai::chat_persist::Stop();
#endif

    // Stop the coalescing config-save worker: it writes every queued snapshot (nothing is dropped,
    // Issue #2529), then joins; a slow stop is logged. Not AI-gated. After this, a config save falls
    // back to a synchronous write on the caller.
    smatchet::config_save::Stop();

    mainThreadDispatcher.BeginShutdown();
    JoinCacheRecreateWorker_(); // a recreate still running stops waiting on the UI thread and is joined

    // Every pane, not just the focused one: each TicketSyncService destructor would otherwise
    // join its busy worker during gridContexts_ member destruction, one pane after another,
    // each wait up to a full in-flight HTTP timeout (and after impl_ is gone).
    CancelAndJoinAllPaneStreamingSyncs();

#if defined(SMATCHET_WITH_LUA_AUTOMATION)

    ClearLuaTicketContextGlue();

    {

        std::lock_guard<std::mutex> lock(impl_->automationJobMutex_);

        impl_->automationWorkerShuttingDown_.store(true);
    }

    // Abort any blocking tracker mutation the worker is parked inside. The retry loop polls this token before each
    // attempt and every 50 ms of backoff (#1529), so a job in synchronous tracker glue, where the Lua count-hook never
    // fires, unwinds. A request already sent still runs to its own TrackerOverallTimeoutMs(), so the unconditional
    // join() below takes one request timeout at most, not every retry of it, and needs no .detach.
    automationShutdownCancel_->store(true);

    impl_->automationJobCv_.notify_all();

    if (impl_->automationWorker_.joinable()) {
        // Bounded, observable shutdown wait. The count-hook releases a pure-Lua job
        // the instant automationWorkerShuttingDown_ is seen, but a job blocked inside
        // synchronous C++ glue (a tracker HTTP PUT — see LuaAutomationHookPolicyPure.h)
        // executes no Lua instructions, so the hook never fires and an unbounded join
        // would hang here until the HTTP timeout with no diagnostic. Wait on the
        // worker-exited flag up to a deadline; if it overruns, log a loud WARN naming
        // the hang, then still join — abandoning the thread (.detach) is banned and
        // unsafe (it could touch freed Impl state), so the warned bounded wait is the
        // safe terminal: the join still completes once the blocking call returns.
        constexpr std::chrono::seconds kAutomationJoinWarnDeadline(5);
        {
            std::unique_lock<std::mutex> lock(impl_->automationJobMutex_);
            const bool exited = impl_->automationJobCv_.wait_for(
                lock, kAutomationJoinWarnDeadline, [this]() { return impl_->automationWorkerExited_.load(); });
            if (!exited) {
                LOG_WARN("AppController shutdown: automation worker did not exit within %llds — likely blocked in "
                         "synchronous tracker glue (e.g. an in-flight HTTP request). Waiting for it to return; "
                         "shutdown is bounded by that call's own timeout, not hung.",
                         static_cast<long long>(kAutomationJoinWarnDeadline.count()));
            }
        }
        impl_->automationWorker_.join();
    }

#else
    // The joins below still wait for a field write or an upload blocked in the tracker client (#2895).
    automationShutdownCancel_->store(true);
#endif

    // Join UiDrawSession std::async futures that captured this controller (via static `g_ui`) before
    // tearing down members other threads may still touch.
    DrainUiDrawSessionFuturesBeforeAppTeardown(*this);
    smatchet::drafts::Stop(); // only now: a create that ended in the drain has settled its kept draft (#3581)

    FlushQueuesBeforeShutdownFlag_(); // queued snapshot / ticket / left-view writes reach their files
    shuttingDown_.store(true);

    // Drain the in-flight connectivity probe future before joining the background pool — the FSM's
    // std::async worker must not outlive the service (Phase 3 R7). Ordering preserved from the prior
    // DrainTrackerConnectivityProbeFuture() site.
    if (connectivity_) {
        connectivity_->DrainProbeFuture();
    }

    JoinBackgroundTasks();

    QueueUnsentFieldEditsAfterJoin_();    // #2448 / #2700: after the join, see the helper
    FlushSerialQueuesOnShutdownThread_(); // saves posted once the pool was flagged lost their drain: run them here

    // A4 (BACKLOG_CODE_REVIEW.md): every background thread that can emit a log line is joined
    // above, so flush the async file sink now — this guarantees the whole shutdown-sequence log
    // trail reaches disk before member destruction and the riskier late-teardown steps
    // (mainWindow/pluginHost reset, static-destructor time) run. The abrupt-CRASH path is
    // deliberately NOT flushed through the logger: SmatchetCrashHandler is async-signal-safe and
    // must not take the file-sink mutex / wait on its ack condvar mid-crash (deadlock risk) — a
    // crash captures its trail via that handler's separate async-safe crash sink instead.
    Logger::Instance().FlushFileSink();
}

std::shared_ptr<const std::vector<CachedTicket>> AppController::GetActiveTicketsSnapshot() const {
    const GridLiveContext& ctx = focusedContext();
    if (!ShowsRowsOf_(ctx.CacheBackendKeyCopy())) {
        return std::make_shared<const std::vector<CachedTicket>>();
    }
    return ctx.ActiveTicketsSnapshot();
}

std::vector<CachedTicket> AppController::GetActiveTickets() const { return *GetActiveTicketsSnapshot(); }

void AppController::LaunchBackgroundTask(std::function<void()> task) {
    if (TryLaunchBackgroundTask(std::move(task)) == LaunchResult::Failed) {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                "no background worker could start");
    }
}

LaunchResult AppController::TryLaunchBackgroundTask(std::function<void()> task) noexcept {
    try {
        try {
            return launchBackgroundTask_(std::move(task));
        } catch (const std::exception& ex) {
            LOG_WARN("AppController: no background worker could start: %s", ex.what());
        }
    } catch (...) {
        // catch-all-ok: the result says it. Reached when the log line itself fails, with memory exhausted.
    }
    return LaunchResult::Failed;
}

LaunchResult AppController::launchBackgroundTask_(std::function<void()> task) {

    if (!task || shuttingDown_.load()) {

        return LaunchResult::Refused;
    }

    // Shared with the worker, so that a thread that cannot start leaves the task here: its captures are then destroyed
    // after the lock below is released, since a capture's destructor may launch another task.
    const std::shared_ptr<std::function<void()>> work = std::make_shared<std::function<void()>>(std::move(task));
    auto done = std::make_shared<std::atomic<bool>>(false);
    // Joined when this goes, after the lock below is released, so that no other launch waits for it.
    struct JoinWhenGone {
        std::vector<BackgroundWorker> Workers;
        ~JoinWhenGone() {
            for (BackgroundWorker& worker : Workers) {
                worker.thread.join();
            }
        }
    } finished;
    // The shutdown re-check, the thread's creation and its registration happen under one hold of
    // backgroundWorkersMutex_. ~AppController sets shuttingDown_ before JoinBackgroundTasks takes its
    // snapshot under this mutex, so a launch racing shutdown either registers its thread before that
    // snapshot (and is joined) or sees the flag here and creates no thread. Checking only above left a
    // window in which a worker launching a task got its thread registered after the snapshot: nothing
    // joined it, and destroying the joinable std::thread called std::terminate (#2308).
    std::lock_guard<std::mutex> lock(backgroundWorkersMutex_);
    if (shuttingDown_.load()) {
        return LaunchResult::Refused;
    }
    // Amortized mid-session reap: drop any previously-finished workers so the vector
    // tracks only in-flight (plus just-finished) work, not every task ever spawned.
    takeFinishedBackgroundWorkersLocked_(finished.Workers);
    // Grow before the thread exists: a push_back that failed to grow after construction would
    // destroy a joinable std::thread (std::terminate). With the room in place the push cannot throw.
    if (backgroundWorkers_.size() == backgroundWorkers_.capacity()) {
        backgroundWorkers_.reserve(backgroundWorkers_.empty() ? 8 : backgroundWorkers_.size() * 2);
    }
    // The task, one this worker skips (shutdown came first) included, is destroyed here, on the worker, before the
    // thread exits, so JoinBackgroundTasks returns only after its destructor ran: a LaunchClaim's unrun release (a bulk
    // job's StashUnrunFieldEdits, #2700) always lands before ~AppController queues the stash. Keep that order.
    // The worker keeps the audit source of the thread that launched it: an MCP client's write stays that client's.
    std::thread worker([this, work, done, source = FieldEditAuditSource::Current()]() {
        const FieldEditAuditSource::ScopedOverride attribution(source);
        if (!shuttingDown_.load()) {
            // An exception escaping a worker thread function calls std::terminate
            // (the UI-thread SEH guard does NOT cover worker threads) — a single
            // throw in any background task (e.g. a backend-switch race in the
            // sync worker, a JSON-parse failure on an unexpected API body) takes
            // the whole app down. Contain it: log + abandon the one task, app
            // stays up (Pillar-3 never-crash / graceful degradation). Firewall
            // algorithm is the pure BackgroundTaskFirewall.h (unit-tested).
            std::string what;
            const smatchet::BackgroundTaskOutcome outcome = smatchet::RunBackgroundTaskFirewalled(*work, what);
            if (outcome == smatchet::BackgroundTaskOutcome::StdException) {
                LOG_ERROR("AppController: background task threw std::exception: %s — task abandoned, app continues.",
                          what.c_str());
            } else if (outcome == smatchet::BackgroundTaskOutcome::UnknownException) {
                LOG_ERROR("AppController: background task threw a non-std exception — task abandoned, app continues.");
            }
        }
        *work = nullptr;
        // Mark complete LAST so the pool's reap (which joins only done workers) sees a thread that's past task() and
        // past its captures' destructors (one may close a cache file) — join() then returns essentially immediately.
        done->store(true, std::memory_order_release);
    });
    backgroundWorkers_.push_back(BackgroundWorker{std::move(worker), std::move(done)});
    return LaunchResult::Started;
}

void AppController::takeFinishedBackgroundWorkersLocked_(std::vector<BackgroundWorker>& finished) {
    const std::thread::id selfId = std::this_thread::get_id();
    finished.reserve(backgroundWorkers_.size()); // so that no move below can throw and lose a thread
    smatchet::ReapFinishedWorkers(
        backgroundWorkers_,
        [&](const BackgroundWorker& w) {
            // Reapable = task finished (done set) AND not the calling worker itself (never
            // self-join; leave that one for JoinBackgroundTasks at shutdown).
            return w.done->load(std::memory_order_acquire) && w.thread.get_id() != selfId;
        },
        [&](BackgroundWorker& w) { finished.push_back(std::move(w)); });
}

void AppController::RetireBackend(std::shared_ptr<ITrackerBackend> old) {
    // Defer-free (ADR 0012): keep a swapped-out backend alive until shutdown so raw subobject
    // pointers (Reader/Mutations/Connectivity) captured by in-flight workers before the live
    // tracker swap can't dangle. Drained by ~retiredBackends_ in ~AppController, after every
    // worker has been joined via JoinBackgroundTasks.
    if (!old) {
        return;
    }
    if (old->Activity() != nullptr) {
        old->Activity()->ClearUserActivity(); // a scan still running on it would hold up the exit (#3146)
    }
    std::lock_guard<std::mutex> lk(retiredBackendsMutex_);
    retiredBackends_.push_back(std::move(old));
}

void AppController::JoinBackgroundTasks() {

    std::vector<BackgroundWorker> workers;

    {

        std::lock_guard<std::mutex> lock(backgroundWorkersMutex_);

        workers = std::move(backgroundWorkers_);
    }

    const std::thread::id selfId = std::this_thread::get_id();

    for (auto& worker : workers) {

        if (!worker.thread.joinable()) {

            continue;
        }

        if (worker.thread.get_id() == selfId) {
            // A background worker called JoinBackgroundTasks — cannot self-join.
            // Re-queue so ~AppController can join it from the main thread.
            // Detaching was the previous behaviour but let detached threads outlive
            // the controller and race against g_TrackerIssueFetchMutex teardown.
            LOG_WARN("AppController::JoinBackgroundTasks: self-join detected; re-queuing thread for main-thread join.");
            std::lock_guard<std::mutex> requeue_lock(backgroundWorkersMutex_);
            backgroundWorkers_.push_back(std::move(worker));
            continue;
        }

        worker.thread.join();
    }
}

// App-update surface — thin delegators forwarding into AttachmentAppUpdateService (god-object
// decomposition Phase 4). The full implementations (semantic-version parse/compare, the GitHub
// releases query, the installer download + launch) moved verbatim into AttachmentAppUpdateService.cpp
// along with their file-local helpers; the public signatures are preserved so the UI / command /
// diagnostics call sites compile unchanged.
std::string AppController::GetAppVersion() const { return attachmentAppUpdate_->GetAppVersion(); }

std::string AppController::GetGitHubReleaseRepo() const { return attachmentAppUpdate_->GetGitHubReleaseRepo(); }

AppUpdateInfo AppController::CheckForAppUpdate(bool includePrerelease) const {
    return attachmentAppUpdate_->CheckForAppUpdate(includePrerelease);
}

VoidResult AppController::DownloadAndLaunchInstallerUpdate(const std::string& downloadUrl, const std::string& assetName,
                                                           std::shared_ptr<std::atomic<bool>> cancelFlag) const {
#if defined(SMATCHET_BUILD_UI_TESTS)
    // The installer starts before the app is asked to quit, and a held request would leave it running beside the app.
    if (SmatchetUiTestQuitRequestsHeld()) {
        RequestAppQuit(); // counted and dropped by the hold
        return VoidResult::Err("A UI test holds the app: the update was not started.");
    }
#endif
    return attachmentAppUpdate_->DownloadAndLaunchInstallerUpdate(downloadUrl, assetName, cancelFlag);
}

bool AppController::IsOnUiThread() const {
    // uiThreadId_ is written once in Initialize before any worker is spawned, then never
    // mutated. Reads from worker threads are race-free under publish-once semantics.
    return std::this_thread::get_id() == uiThreadId_;
}

void AppController::DrainMainThreadOnce() { mainThreadDispatcher.Drain(); }

void AppController::PostToMainThread(std::function<void()> fn) {
    // IMainThreadPoster — delegate to the concrete dispatcher. Lets the Commands/
    // helper templates marshal onto the UI thread through the interface without
    // including AppController.h (core-include-dag Phase 2).
    mainThreadDispatcher.PostToMainThread(std::move(fn));
}

void AppController::PostCompletionToMainThread(std::function<void()> fn) {
    mainThreadDispatcher.PostCompletionToMainThread(std::move(fn));
}

#if defined(SMATCHET_WITH_AI)
bool AppController::HasAiAssistantController() const { return impl_->aiAssistant_ != nullptr; }

AiAssistantController& AppController::GetAiAssistantController() {
    // No lazy construction. Callers MUST guard with HasAiAssistantController()
    // first — the controller is constructed exactly once at the end of
    // AppController::Initialize and destroyed at the top of ~AppController.
    // A lazy ctor here would race with shutdown: if a worker callback or Lua
    // glue called Get* during/after ~AppController, it would spawn a fresh
    // controller with no joiner, leaving a dangling thread at process exit.
    //
    // The previous lazy-fallback was originally added because Initialize could
    // throw on a bad provider, but the try/catch in Initialize already swallows
    // the exception and leaves aiAssistant_ null — at which point
    // HasAiAssistantController() correctly returns false and callers handle it.
    return *impl_->aiAssistant_; // pre-condition: HasAiAssistantController() == true
}
#endif

#if defined(SMATCHET_WITH_MCP)
void AppController::AppendMcpActivity(const std::string& line) {
    impl_->mcpActivity_.Append(line, static_cast<std::size_t>(smatchet::limits::Get().McpActivityLogMax));
}

std::vector<std::string> AppController::CopyMcpActivityLog() const { return impl_->mcpActivity_.Lines(); }

void AppController::NotifyMcpClientHttpActivity() { impl_->mcpActivity_.NoteClientRequest(); }

std::uint64_t AppController::GetMcpHttpTrafficEpoch() const { return impl_->mcpActivity_.ClientRequestCount(); }

bool AppController::TryGetMcpLastClientHttpActivity(std::chrono::steady_clock::time_point* out) const {
    return impl_->mcpActivity_.TryGetLastClientRequest(out);
}
#endif

smatchet::cmd::CommandRegistry& AppController::Commands() {
    if (!commandRegistry_) {
        // Lazy fallback — caller invoked us before Initialize (tests, embedded hosts).
        commandRegistry_ = std::make_unique<smatchet::cmd::CommandRegistry>();
    }
    return *commandRegistry_;
}

const smatchet::cmd::CommandRegistry& AppController::Commands() const {
    if (!commandRegistry_) {
        const_cast<AppController*>(this)->commandRegistry_ = std::make_unique<smatchet::cmd::CommandRegistry>();
    }
    return *commandRegistry_;
}

smatchet::cmd::ScenarioRunner& AppController::Scenarios() {
    if (!scenarioRunner_) {
        scenarioRunner_ = std::make_unique<smatchet::cmd::ScenarioRunner>();
    }
    return *scenarioRunner_;
}

const smatchet::cmd::ScenarioRunner& AppController::Scenarios() const {
    if (!scenarioRunner_) {
        const_cast<AppController*>(this)->scenarioRunner_ = std::make_unique<smatchet::cmd::ScenarioRunner>();
    }
    return *scenarioRunner_;
}

#if defined(SMATCHET_WITH_AI)
bool AppController::LoadAiChatMessages(std::size_t cap, std::vector<AiMessage>& outMessages,
                                       std::vector<std::int64_t>& outIds) const {
    outMessages.clear();
    outIds.clear();
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache); // a recreate may withdraw it
    return cache && cache->LoadChatMessages(cap, outMessages, outIds);
}
#endif

void AppController::ClearLastTrackerTicketSyncWarning() {
    if (connectivity_) {
        connectivity_->ClearLastTicketSyncWarning();
    }
}

TrackerIssueFetchPack AppController::FetchIssuesForActiveView(const TrackerConfig* configOverride,

                                                              const ViewsStore* viewsOverride) {

    TrackerIssueFetchPack pack;

    // Latch via atomic_load: command handlers (MCP / Lua) can call this off the UI thread, so a
    // plain Backend read would race a live SetBackend swap. The shared_ptr also keeps the backend
    // alive across the blocking FetchIssues call (ADR 0012).
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&focusedContext().Backend);
    if (!backend || !std::atomic_load(&Cache)) {
        // Said, not returned as an empty view (#3102).
        pack.FetchError = !backend ? "No tracker is connected, so nothing was fetched."
                                   : "The local ticket database is not open, so nothing was fetched.";
        pack.FetchErrorTransient = backend != nullptr; // the database opens again in moments, after a rebuild too
        return pack;
    }

    std::lock_guard<std::mutex> lock(g_TrackerIssueFetchMutex);

    TrackerError fetchErrorStructured;
    // Quitting joins the thread that runs this, so the walk stops at its next page once the app is closing.
    pack.Tickets = smatchet::tracker::FetchThroughStream(backend->Reader(), &pack.FullSyncCompleted, configOverride,
                                                         viewsOverride, &pack.FetchError, &pack.Warning,
                                                         &fetchErrorStructured, [this]() { return IsShuttingDown(); });
    // Classify at the composition seam (N12): the kind the backend classified at its own error
    // site (item 12). Every backend fills it whenever FetchError is set (Plane's
    // resolve/exception paths closed in slice 3); an unclassified error is a bug shape and lands
    // on the safe non-transient branch.
    pack.FetchErrorTransient = !pack.FetchError.empty() && fetchErrorStructured.IsRetryable();
    if (pack.FetchError.empty() && !pack.FullSyncCompleted && IsShuttingDown()) {
        pack.FetchError = "Smatchet is closing, so the fetch was stopped.";
        pack.FetchErrorTransient = true;
    }

    return pack;
}

// ApplyIssueFetchPack / CancelAndJoinActiveStreamingSync live in TicketSyncService (the former is a
// test-only seam there; AppController has no passthrough for it).

void AppController::CancelAndJoinAllPaneStreamingSyncs() {
    // The focused context may be a retired husk (ADR-0012 graveyard) outside the live map. When it
    // is a live entry instead, CancelAndJoinAll drops the duplicate.
    std::vector<TicketSyncService*> services = CollectPaneSyncServices_();
    TicketSyncService::CancelAndJoinAll(services);
}

void AppController::TickStreamingApply() {
    if (focusedContext().ticketSync_) {
        focusedContext().ticketSync_->TickStreamingApply();
    }
}

namespace {

// A sync-live pane that syncs a changed query (Apply & Sync, the search box, a facet chip) records it, so the next
// focus switch does not take its fresh rows for those of the old query and fetch them again. A pane that is not
// sync-live gets the stamp from its own first kick.
void NoteRequestedSyncQuery(GridLiveContext& ctx, const TrackerConfig* cfg) {
    if (cfg != nullptr && ctx.initialSyncKicked) {
        ctx.lastSyncedJql = cfg->JqlQuery;
    }
}

} // namespace

void AppController::SyncWithBackend(const TrackerConfig* configOverride, const ViewsStore* viewsOverride) {
    syncFocusedPane_(configOverride, viewsOverride, smatchet::sync::SyncMode::Delta);
}

void AppController::syncFocusedPane_(const TrackerConfig* cfg, const ViewsStore* views, smatchet::sync::SyncMode mode) {
    GridLiveContext& ctx = focusedContext();
    if (!ctx.ticketSync_) {
        return;
    }
    const bool retriesFailedSync = ctx.lastSyncFailure != smatchet::PaneSyncFailure::None;
    noteRequestedSyncSite_(ctx, cfg);
    NoteRequestedSyncQuery(ctx, cfg);
    if (cfg != nullptr) {
        noteSyncRequest_(ctx, *cfg, views != nullptr ? views->ActiveViewId : ctx.lastSyncRequest.ViewId);
    } else {
        ctx.lastSyncFailure = smatchet::PaneSyncFailure::None; // the saved configuration, read on a worker
    }
    ctx.ticketSync_->SyncWithBackend(cfg, views, mode);
    if (retriesFailedSync && ctx.ticketSync_->HasPendingWork()) {
        // This request is the retry the failure re-armed the latch for. Without this the per-frame kick starts a second
        // sync in the same frame, with the saved view's query instead of the one just asked for.
        ctx.initialSyncKicked = true;
        ctx.lastSyncedJql = cfg != nullptr ? cfg->JqlQuery : std::string();
    }
}

smatchet::sync::SyncSessionStats AppController::GetLastSyncSessionStats() const {
    if (focusedContext().ticketSync_) {
        return focusedContext().ticketSync_->LastSessionStats();
    }
    return smatchet::sync::SyncSessionStats();
}

smatchet::sync::SyncSessionStats AppController::GetPaneLastSyncSessionStats(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    if (it != gridContexts_.end() && it->second->ticketSync_) {
        return it->second->ticketSync_->LastSessionStats();
    }
    return smatchet::sync::SyncSessionStats();
}

const std::vector<TrackerUser>& AppController::GetPaneAvailableUsers(const std::string& paneId) const {
    static const std::vector<TrackerUser> kNoUsers;
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return it != gridContexts_.end() ? it->second->fieldCatalog.AvailableUsers : kNoUsers;
}

void AppController::SyncWithBackendMode(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                                        smatchet::sync::SyncMode mode) {
    syncFocusedPane_(configOverride, viewsOverride, mode);
}

bool AppController::IsStreamingSyncActive() const {
    return focusedContext().ticketSync_ && focusedContext().ticketSync_->IsActive();
}

bool AppController::IsSyncPendingOrActive() const {
    return focusedContext().ticketSync_ && focusedContext().ticketSync_->HasPendingWork();
}

std::shared_ptr<const smatchet::sync::PendingCreateHold> AppController::HoldPendingCreate(const PendingCreate& row) {
    return offlineQueue_ ? offlineQueue_->HoldPendingCreate(row) : nullptr;
}
