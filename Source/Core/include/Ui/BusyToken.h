#pragma once

// BusyToken: "one at a time" for work a panel hands to a worker. The callback that reports the result holds the token,
// so work whose callback is never called (the app shut down, a post was dropped) cannot leave the panel busy.

#include <memory>

namespace smatchet {
namespace ui {

/// UI thread only; the token itself may be released on any thread.
class BusyToken {
  public:
    using Held = std::shared_ptr<const bool>;

    bool IsBusy() const { return !running_.expired(); }

    /// Busy until the last copy of the returned value is gone, or End().
    Held Begin() {
        Held held = std::make_shared<const bool>(true);
        running_ = held;
        return held;
    }

    /// Free now, even while a worker still holds a copy.
    void End() { running_.reset(); }

  private:
    std::weak_ptr<const bool> running_;
};

} // namespace ui
} // namespace smatchet
