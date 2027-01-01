#pragma once

// BackgroundTaskPool — AppController's background tasks: one joined thread per task, never detached, without a bound.
// The owner calls BeginShutdown, then JoinAll, before anything its tasks use is destroyed. The destructor does neither:
// by then a late join could run a task's cleanup on things that are gone, so a worker still unjoined ends the process.

#include "Commands/IAppThreading.h"
#include "CompilerAttributes.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace smatchet {

/// Any thread may make any call; only the owner may call JoinAll and destroy the pool.
class BackgroundTaskPool {
  public:
    BackgroundTaskPool() = default;
    BackgroundTaskPool(const BackgroundTaskPool&) = delete;
    BackgroundTaskPool& operator=(const BackgroundTaskPool&) = delete;

    /// Runs `task` on a thread of its own, which also destroys it. The thread keeps the launcher's audit source, and a
    /// task that throws is logged. Refused: `task` is empty or shutdown has begun. Failed: no thread could start.
    /// A task that is not started is destroyed before this returns, outside the pool's lock.
    SMATCHET_NODISCARD LaunchResult TryLaunch(std::function<void()> task) noexcept;

    /// The host is about to quit: IsClosing turns true. Tasks are still accepted, so that work can be queued for later.
    void BeginClosing() noexcept { closing_.store(true); }
    /// From here every launch is refused and a task that has not begun is skipped. JoinAll comes next.
    void BeginShutdown() noexcept { shuttingDown_.store(true); }
    /// True after either of the two. Asked every frame.
    bool IsClosing() const noexcept { return closing_.load() || shuttingDown_.load(); }
    bool HasBegunShutdown() const noexcept { return shuttingDown_.load(); }
    /// BeginShutdown's flag, for a long call that polls one. Lives as long as the pool.
    const std::atomic<bool>* ShutdownFlag() const noexcept { return &shuttingDown_; }

    /// Waits for every task started so far and for its destruction. After BeginShutdown none follows. Called on a
    /// worker, it leaves that worker for the next call.
    void JoinAll();

  private:
    /// `Done` turns true once the task has returned and its captures are destroyed, so joining it does not wait.
    struct Worker {
        std::thread Thread;
        std::shared_ptr<std::atomic<bool>> Done;
    };

    /// The throwing half of TryLaunch: Started or Refused, or std::system_error / std::bad_alloc.
    LaunchResult Launch_(std::function<void()> task);
    /// Moves the workers that are done into `finished`, for the caller to join once it has released `mutex_`, which it
    /// must hold here. Called on each launch, so that finished threads do not pile up until shutdown.
    void TakeFinishedLocked_(std::vector<Worker>& finished);

    std::atomic<bool> shuttingDown_{false};
    std::atomic<bool> closing_{false};
    std::mutex mutex_; ///< guards workers_
    std::vector<Worker> workers_;
};

} // namespace smatchet
