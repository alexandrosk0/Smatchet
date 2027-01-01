#pragma once

// ReplayReachability: whether the replay may send to a tracker, kept per cache key (#3303). The connectivity monitor
// watches the focused pane's tracker only, so a tracker that is down is asked again by the replay pass itself.

#include "ConnectivityProbeSchedule.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace smatchet {
namespace sync {

enum class ReplayGate {
    Send,
    CheckFirst, ///< it was down, or its last send failed: ask it before sending
    Wait,       ///< it is down and its next check is not due, one is running, or the settings name another site
};

/// Any thread. A key that nothing is known of may be sent to.
class ReplayReachability {
  public:
    using TimePoint = std::chrono::steady_clock::time_point;

    ReplayGate Ask(const std::string& key, TimePoint now) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, Doubt>::const_iterator doubt = doubts_.find(key);
        return doubt != doubts_.end() ? GateOf(doubt->second, now) : ReplayGate::Send;
    }
    /// Ask, by the pass that is to act on it: on CheckFirst it has taken the check, and must report NoteAnswered or
    /// NoteCheckFailed.
    ReplayGate TakeCheck(const std::string& key, TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, Doubt>::iterator doubt = doubts_.find(key);
        if (doubt == doubts_.end()) {
            return ReplayGate::Send;
        }
        const ReplayGate gate = GateOf(doubt->second, now);
        doubt->second.Checking = doubt->second.Checking || gate == ReplayGate::CheckFirst;
        return gate;
    }

    /// It did not answer when it was last asked.
    bool IsDown(const std::string& key) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, Doubt>::const_iterator doubt = doubts_.find(key);
        return doubt != doubts_.end() && doubt->second.Failures > 0;
    }

    /// A request to the tracker failed at the transport level.
    void NoteDown(const std::string& key, TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        Doubt& doubt = doubts_[key];
        if (doubt.Failures == 0) { // else it is known already, and its next check is planned
            CountFailure(doubt, now);
        }
    }
    /// A reachability check found it down. `headStart` is how much longer than its own plan the next check waits for
    /// the connectivity monitor, which asks the focused pane's tracker on the same plan.
    void NoteCheckFailed(const std::string& key, TimePoint now,
                         std::chrono::seconds headStart = std::chrono::seconds(0)) {
        std::lock_guard<std::mutex> lock(mutex_);
        Doubt& doubt = doubts_[key];
        CountFailure(doubt, now + headStart);
        doubt.Checking = false;
    }
    /// A send failed for a reason that may be an outage: the next pass asks first.
    void NoteSuspect(const std::string& key, TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        doubts_.insert(std::make_pair(key, Doubt(now)));
    }
    /// The tracker answered. True when it was down: every other doubtful tracker is then due for a check at once, since
    /// one outage often covers them all.
    bool NoteAnswered(const std::string& key, TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, Doubt>::iterator doubt = doubts_.find(key);
        if (doubt == doubts_.end()) {
            return false;
        }
        const bool wasDown = doubt->second.Failures > 0;
        doubts_.erase(doubt);
        if (wasDown) {
            CheckAllLocked(now);
        }
        return wasDown;
    }
    /// The user wants the queues sent now.
    void CheckAll(TimePoint now) {
        std::lock_guard<std::mutex> lock(mutex_);
        CheckAllLocked(now);
    }

  private:
    struct Doubt {
        Doubt() = default;
        explicit Doubt(TimePoint nextCheck) : NextCheck(nextCheck) {}
        int Failures = 0; ///< failed answers in a row; 0 while it is only suspected
        TimePoint NextCheck;
        bool Checking = false;
    };
    static ReplayGate GateOf(const Doubt& doubt, TimePoint now) {
        return doubt.Checking || now < doubt.NextCheck ? ReplayGate::Wait : ReplayGate::CheckFirst;
    }
    static void CountFailure(Doubt& doubt, TimePoint from) {
        constexpr int kMaxCounted = 16; // the interval stops growing long before
        doubt.Failures = (std::min)(doubt.Failures + 1, kMaxCounted);
        doubt.NextCheck = from + DegradedProbeInterval(doubt.Failures);
    }
    void CheckAllLocked(TimePoint now) {
        for (std::map<std::string, Doubt>::iterator it = doubts_.begin(); it != doubts_.end(); ++it) {
            it->second.NextCheck = (std::min)(it->second.NextCheck, now);
        }
    }

    mutable std::mutex mutex_;
    std::map<std::string, Doubt> doubts_; ///< cache key -> why it is not simply sent to
};

} // namespace sync
} // namespace smatchet
