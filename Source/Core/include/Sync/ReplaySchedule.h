#pragma once

// ReplaySchedule: when one offline queue may start its next replay pass for each tracker, and which passes run now
// (#3303). One instance per queue. Times are kept per cache key, so a tracker that is down never delays another one's
// rows. The running pass is kept per lane, so no two passes can ever own the same row.

#include "Config/CacheBackendKeyPure.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace smatchet {
namespace sync {

/// Any thread. Owned through a shared_ptr, so a pass that outlives the queue service can still end.
class ReplaySchedule : public std::enable_shared_from_this<ReplaySchedule> {
  public:
    using TimePoint = std::chrono::steady_clock::time_point;
    /// The wait after a pass that ended without saying when to look again: it threw, or its worker never started.
    static constexpr std::chrono::seconds DefaultDelay() { return std::chrono::seconds(30); }

    /// One running pass. Its lane is free again once this object is gone, whatever ended the pass.
    class Pass {
      public:
        Pass(std::shared_ptr<ReplaySchedule> owner, std::string key, std::string lane)
            : owner_(std::move(owner)), key_(std::move(key)), lane_(std::move(lane)) {}
        ~Pass() { End(); }
        Pass(const Pass&) = delete;
        Pass& operator=(const Pass&) = delete;

        void NextIn(std::chrono::seconds delay) { delay_ = delay; }
        /// The pass only held rows for another setting: a change of the settings since `changeCount` makes the next one
        /// due at once.
        void HeldAtSettings(std::uint64_t changeCount) { heldAt_ = changeCount; }
        /// Frees the lane now. Later calls do nothing.
        void End() {
            if (owner_) {
                owner_->Finish(key_, lane_, std::chrono::steady_clock::now() + delay_, heldAt_);
                owner_.reset();
            }
        }

      private:
        std::shared_ptr<ReplaySchedule> owner_;
        std::string key_;
        std::string lane_;
        std::chrono::seconds delay_ = DefaultDelay();
        std::uint64_t heldAt_ = NothingHeld();
    };

    /// Starts a pass for `key` when one is due and none runs in its lane; otherwise null. `settingsNow` is
    /// ConfigManager::ChangeCount().
    std::shared_ptr<Pass> TryBegin(const std::string& key, std::uint64_t settingsNow) {
        const std::string lane = LaneOf(key);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // Made here, so that ending the pass allocates nothing and cannot fail.
            if (running_.count(lane) != 0 || !IsDue(due_[key], settingsNow)) {
                return nullptr;
            }
            running_.insert(lane);
        }
        try {
            return std::make_shared<Pass>(shared_from_this(), key, lane);
        } catch (...) {
            Finish(key, lane, std::chrono::steady_clock::now() + DefaultDelay(), NothingHeld());
            throw;
        }
    }

    /// The tracker of `key` is down: no pass before `pushTo`, a change of the settings included. The long wait of a
    /// pass that only held rows ends there too; the next pass notes again what it holds.
    void PushForward(const std::string& key, TimePoint pushTo) {
        std::lock_guard<std::mutex> lock(mutex_);
        Push(due_[key], pushTo);
    }
    /// Every tracker's next pass is due at `now`.
    void RestartAll(TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::map<std::string, Due>::iterator it = due_.begin(); it != due_.end(); ++it) {
            it->second.NextAt = now;
        }
    }
    TimePoint NextAt(const std::string& key) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, Due>::const_iterator due = due_.find(key);
        return due != due_.end() ? due->second.NextAt : TimePoint();
    }

    /// Keys whose passes never overlap share a lane. While the app runs, only Linear rows move to another key (their
    /// account becomes known), so all Linear keys share one.
    static std::string LaneOf(const std::string& key) {
        const std::string kind = cache_keys::CacheBackendKeyKind(key);
        return kind == "Linear" ? kind : key;
    }

  private:
    struct Due {
        TimePoint NextAt;
        std::uint64_t HeldAt = NothingHeld();
    };
    static constexpr std::uint64_t NothingHeld() { return (std::numeric_limits<std::uint64_t>::max)(); }

    static bool IsDue(const Due& due, std::uint64_t settingsNow) {
        const bool settingsChanged = due.HeldAt != NothingHeld() && due.HeldAt != settingsNow;
        return settingsChanged || std::chrono::steady_clock::now() >= due.NextAt;
    }
    static void Push(Due& due, TimePoint pushTo) {
        due.NextAt = due.HeldAt == NothingHeld() ? (std::max)(due.NextAt, pushTo) : pushTo;
        due.HeldAt = NothingHeld();
    }
    void Finish(const std::string& key, const std::string& lane, TimePoint nextAt, std::uint64_t heldAt) {
        std::lock_guard<std::mutex> lock(mutex_);
        running_.erase(lane);
        const std::map<std::string, Due>::iterator due = due_.find(key);
        if (due != due_.end()) {
            due->second.NextAt = nextAt;
            due->second.HeldAt = heldAt;
        }
    }

    mutable std::mutex mutex_;
    std::map<std::string, Due> due_; ///< cache key -> its next pass; a key without an entry is due
    std::set<std::string> running_;  ///< lanes with a running pass
};

} // namespace sync
} // namespace smatchet
