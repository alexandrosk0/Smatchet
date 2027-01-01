#pragma once

// PendingCreateHolds: which queued creates the replay must leave alone because the user has one open as a new-issue
// draft. Without it the queued row and the draft would each file the issue. The draft carries the hold
// (IssueDraft::ReplacesPending), and once its last copy is gone the row is replayed as before.
// Holds live in memory only, so after a restart the row is simply queued again.

#include "CachedTicketTypes.h"
#include "Sync/ReplaySchedule.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace smatchet {
namespace sync {

class PendingCreateHold;

/// Any thread. A pass is named by its lane (ReplaySchedule::LaneOf), since passes of different trackers run at the same
/// time. Owned through a shared_ptr, so a hold that outlives the queue service stays valid.
class PendingCreateHolds : public std::enable_shared_from_this<PendingCreateHolds> {
  public:
    /// Null while the row is being sent, or when the latest pass has already settled it (a list on screen may still
    /// show it).
    std::shared_ptr<const PendingCreateHold> TryHold(const PendingCreate& row);

    bool IsHeld(std::int64_t id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return held_.find(id) != held_.end();
    }
    /// The replay pass of `lane` starts, before it loads the queue: the rows the lane's previous one settled have left
    /// the published view by now.
    void BeginPass(const std::string& lane) {
        std::lock_guard<std::mutex> lock(mutex_);
        passes_[lane] = Pass();
    }
    /// Claims row `id` for the running pass of `lane`. False when a draft holds it, or held it since the pass began:
    /// the draft may have filed the issue and deleted the row, which the pass's own copy of the queue still has.
    bool TryTake(const std::string& lane, std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        Pass& pass = passes_[lane];
        if (held_.count(id) != 0 || pass.Released.count(id) != 0) {
            return false;
        }
        pass.Taken.insert(id);
        return true;
    }
    /// Holds row `id` until the app closes: its issue was filed, but the row could not be removed.
    void HoldForGood(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++held_[id];
    }
    /// The pass of `lane` is done with row `id` and the row is still queued: a draft may hold it again.
    void GiveBack(const std::string& lane, std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        passes_[lane].Taken.erase(id);
    }

  private:
    friend class PendingCreateHold;
    struct Pass {
        std::set<std::int64_t> Taken;    ///< rows it has claimed
        std::set<std::int64_t> Released; ///< rows whose last hold went since it began
    };
    /// Only the lane of the row's own tracker counts: in a recreated cache another tracker's row may have had the id.
    bool IsTakenLocked(const PendingCreate& row) const {
        const std::map<std::string, Pass>::const_iterator pass = passes_.find(ReplaySchedule::LaneOf(row.BackendKey));
        return pass != passes_.end() && pass->second.Taken.count(row.Id) != 0;
    }
    void Release(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::int64_t, int>::iterator it = held_.find(id);
        if (it != held_.end() && --it->second <= 0) {
            held_.erase(it);
            for (std::pair<const std::string, Pass>& pass : passes_) {
                pass.second.Released.insert(id);
            }
        }
    }

    mutable std::mutex mutex_;
    std::map<std::int64_t, int> held_;   ///< row id -> live holds
    std::map<std::string, Pass> passes_; ///< lane -> its latest pass
};

/// One draft's hold on one queued create. Releases it when destroyed.
class PendingCreateHold {
  public:
    PendingCreateHold(std::shared_ptr<PendingCreateHolds> owner, const PendingCreate& row)
        : owner_(std::move(owner)), id_(row.Id), createdAtEpochSec_(row.CreatedAtEpochSec) {}
    ~PendingCreateHold() { owner_->Release(id_); }
    PendingCreateHold(const PendingCreateHold&) = delete;
    PendingCreateHold& operator=(const PendingCreateHold&) = delete;

    std::int64_t PendingId() const { return id_; }
    /// Whether `row` is the held one. A repaired cache keeps the rows with their ids; in a recreated one the ids start
    /// over, so a newer row can have the same id. The payload is no part of it: the project sweep rewrites it.
    bool IsRow(const PendingCreate& row) const { return row.Id == id_ && row.CreatedAtEpochSec == createdAtEpochSec_; }

  private:
    std::shared_ptr<PendingCreateHolds> owner_;
    const std::int64_t id_;
    const std::int64_t createdAtEpochSec_;
};

inline std::shared_ptr<const PendingCreateHold> PendingCreateHolds::TryHold(const PendingCreate& row) {
    if (row.Id <= 0) {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (IsTakenLocked(row)) {
            return nullptr;
        }
        ++held_[row.Id];
    }
    try {
        return std::make_shared<const PendingCreateHold>(shared_from_this(), row);
    } catch (...) {
        Release(row.Id); // no hold object to release it: the row would never be sent again
        throw;
    }
}

} // namespace sync
} // namespace smatchet
