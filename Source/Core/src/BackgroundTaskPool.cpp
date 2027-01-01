#include "BackgroundTaskPool.h"

#include "BackgroundTaskFirewall.h"
#include "BackgroundWorkerReap.h"
#include "FieldEditAuditSource.h"
#include "Logger.h"

#include <exception>
#include <string>
#include <utility>

namespace smatchet {

LaunchResult BackgroundTaskPool::TryLaunch(std::function<void()> task) noexcept {
    try {
        try {
            return Launch_(std::move(task));
        } catch (const std::exception& ex) {
            LOG_WARN("BackgroundTaskPool: no background worker could start: %s", ex.what());
        }
    } catch (...) {
        // catch-all-ok: the result says it. Reached when the log line itself fails, with memory exhausted.
    }
    return LaunchResult::Failed;
}

LaunchResult BackgroundTaskPool::Launch_(std::function<void()> task) {
    if (!task || shuttingDown_.load()) {
        return LaunchResult::Refused;
    }

    // Shared with the worker, so that a thread that cannot start leaves the task here: its captures are then destroyed
    // after the lock below is released, since a capture's destructor may launch another task.
    const std::shared_ptr<std::function<void()>> work = std::make_shared<std::function<void()>>(std::move(task));
    auto done = std::make_shared<std::atomic<bool>>(false);
    // Joined when this goes, after the lock below is released, so that no other launch waits for it.
    struct JoinWhenGone {
        std::vector<Worker> Workers;
        ~JoinWhenGone() {
            for (Worker& worker : Workers) {
                worker.Thread.join();
            }
        }
    } finished;
    // The shutdown re-check, the thread's creation and its registration happen under one hold of mutex_. The owner sets
    // shuttingDown_ before JoinAll takes its snapshot under this mutex, so a launch racing shutdown either registers
    // its thread before that snapshot (and is joined) or sees the flag here and creates no thread. Checking only above
    // left a window in which a worker launching a task got its thread registered after the snapshot: nothing joined it,
    // and destroying the joinable std::thread called std::terminate (#2308).
    std::lock_guard<std::mutex> lock(mutex_);
    if (shuttingDown_.load()) {
        return LaunchResult::Refused;
    }
    // Amortized mid-session reap: drop any previously-finished workers so the vector
    // tracks only in-flight (plus just-finished) work, not every task ever spawned.
    TakeFinishedLocked_(finished.Workers);
    // Grow before the thread exists: a push_back that failed to grow after construction would
    // destroy a joinable std::thread (std::terminate). With the room in place the push cannot throw.
    if (workers_.size() == workers_.capacity()) {
        workers_.reserve(workers_.empty() ? 8 : workers_.size() * 2);
    }
    // The task, one this worker skips (shutdown came first) included, is destroyed here, on the worker, before the
    // thread exits, so JoinAll returns only after its destructor ran: a LaunchClaim's unrun release (a bulk
    // job's StashUnrunFieldEdits, #2700) always lands before the owner queues the stash. Keep that order.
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
            const BackgroundTaskOutcome outcome = RunBackgroundTaskFirewalled(*work, what);
            if (outcome == BackgroundTaskOutcome::StdException) {
                LOG_ERROR(
                    "BackgroundTaskPool: background task threw std::exception: %s — task abandoned, app continues.",
                    what.c_str());
            } else if (outcome == BackgroundTaskOutcome::UnknownException) {
                LOG_ERROR(
                    "BackgroundTaskPool: background task threw a non-std exception — task abandoned, app continues.");
            }
        }
        *work = nullptr;
        // Mark complete LAST so the pool's reap (which joins only done workers) sees a thread that's past task() and
        // past its captures' destructors (one may close a cache file) — join() then returns essentially immediately.
        done->store(true, std::memory_order_release);
    });
    workers_.push_back(Worker{std::move(worker), std::move(done)});
    return LaunchResult::Started;
}

void BackgroundTaskPool::TakeFinishedLocked_(std::vector<Worker>& finished) {
    const std::thread::id selfId = std::this_thread::get_id();
    finished.reserve(workers_.size()); // so that no move below can throw and lose a thread
    ReapFinishedWorkers(
        workers_,
        [&](const Worker& w) {
            // Reapable = task finished (done set) AND not the calling worker itself (never
            // self-join; leave that one for JoinAll at shutdown).
            return w.Done->load(std::memory_order_acquire) && w.Thread.get_id() != selfId;
        },
        [&](Worker& w) { finished.push_back(std::move(w)); });
}

void BackgroundTaskPool::JoinAll() {
    std::vector<Worker> workers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        workers = std::move(workers_);
    }

    const std::thread::id selfId = std::this_thread::get_id();
    for (Worker& worker : workers) {
        if (!worker.Thread.joinable()) {
            continue;
        }
        if (worker.Thread.get_id() == selfId) {
            // A background worker called JoinAll — cannot self-join.
            // Re-queue so the owner can join it from the main thread.
            // Detaching was the previous behaviour but let detached threads outlive
            // the controller and race against g_TrackerIssueFetchMutex teardown.
            LOG_WARN("BackgroundTaskPool: self-join detected; re-queuing thread for main-thread join.");
            std::lock_guard<std::mutex> requeue_lock(mutex_);
            workers_.push_back(std::move(worker));
            continue;
        }
        worker.Thread.join();
    }
}

} // namespace smatchet
