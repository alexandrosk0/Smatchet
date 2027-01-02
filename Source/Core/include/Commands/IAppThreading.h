#ifndef SMATCHET_COMMANDS_IAPP_THREADING_H
#define SMATCHET_COMMANDS_IAPP_THREADING_H

// Narrow threading facet of AppController (fan-in Phase 6 T4). Covers the
// worker/post-back idiom — launch a joined background task, then marshal the
// result onto the UI thread — used by Ui TUs and plugin helpers that need
// nothing else from AppController. Extends IMainThreadPoster so a single
// reference serves both halves of the idiom and converts implicitly at any
// existing IMainThreadPoster& call site. Lives in the Commands/ layer next to
// its base: the Interfaces/ facets are rank-0 and must not include upward.

#include "Commands/IMainThreadPoster.h"
#include "CompilerAttributes.h"

#include <functional>
#include <utility>

/// What became of a background task handed to IAppThreading::TryLaunchBackgroundTask.
enum class LaunchResult {
    Started, ///< its thread runs
    Refused, ///< the app is shutting down, or the task is empty: not an error, and nothing to retry
    Failed   ///< no thread could be started; a later launch may work
};

class IAppThreading : public IMainThreadPoster {
  public:
    ~IAppThreading() override = default;

    /// Spawn `task` on a tracked background thread — joined at shutdown, never
    /// detached (the no-detach lint forbids raw std::thread::detach). Post
    /// results back to the UI thread via `PostToMainThread` inside `task`.
    /// The task may be destroyed unrun (shutdown) or the call may throw: own any in-flight latch through
    /// a `LaunchClaim` (LaunchClaim.h). New code calls `TryLaunchBackgroundTask`, which says which of them happened.
    virtual void LaunchBackgroundTask(std::function<void()> task) = 0;

    /// As `LaunchBackgroundTask`, but never throws and says whether the task runs. Anything but `Started` means that
    /// it never will, and that its captures are already destroyed: set an in-flight latch only after `Started`.
    /// This default, for the test fakes, cannot tell a refused launch from a started one; the app overrides it.
    SMATCHET_NODISCARD virtual LaunchResult TryLaunchBackgroundTask(std::function<void()> task) noexcept {
        if (!task) {
            return LaunchResult::Refused;
        }
        try {
            LaunchBackgroundTask(std::move(task));
        } catch (...) { // catch-all-ok: the result says it
            return LaunchResult::Failed;
        }
        return LaunchResult::Started;
    }
};

#endif // SMATCHET_COMMANDS_IAPP_THREADING_H
