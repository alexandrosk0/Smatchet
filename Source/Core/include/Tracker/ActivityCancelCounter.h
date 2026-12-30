#pragma once

#include <atomic>
#include <functional>
#include <utility>

namespace smatchet {
namespace tracker {

/// The state behind ITrackerActivity::ClearUserActivity: counts the cancels, from any thread. A flag would need a
/// reset, and a read that starts would then undo the cancel of one that is running (#3418).
class ActivityCancelCounter {
  public:
    void CancelRunning() { cancels_.fetch_add(1); }

    /// True once CancelRunning was called after this call, or when `callerCancelled` (optional) says so. The callback
    /// uses this counter, so it must not outlive it.
    std::function<bool()> Probe(std::function<bool()> callerCancelled) const {
        const unsigned before = cancels_.load();
        return [this, before, callerCancelled = std::move(callerCancelled)]() {
            return cancels_.load() != before || (callerCancelled && callerCancelled());
        };
    }

  private:
    std::atomic<unsigned> cancels_{0};
};

} // namespace tracker
} // namespace smatchet
