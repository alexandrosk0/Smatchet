#pragma once

// PendingCreateHolds: which queued creates the replay must leave alone because the user has one open as a new-issue
// draft. Without it the queued row and the draft would each file the issue. The draft carries the hold
// (IssueDraft::ReplacesPending), and once its last copy is gone the row is replayed as before.
// Holds live in memory only, so after a restart the row is simply queued again.

#include "CachedTicketTypes.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

namespace smatchet {
namespace sync {

class PendingCreateHold;

/// Any thread. Owned through a shared_ptr, so a hold that outlives the queue service stays valid.
class PendingCreateHolds : public std::enable_shared_from_this<PendingCreateHolds> {
  public:
    /// Null while the row is being sent, or when the running pass has already settled it (a list on screen may still
    /// show it).
    std::shared_ptr<const PendingCreateHold> TryHold(const PendingCreate& row);

    bool IsHeld(std::int64_t id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return held_.find(id) != held_.end();
    }
    /// A replay pass starts, before it loads the queue: the rows the previous one settled have left the published view
    /// by now.
    void BeginPass() {
        std::lock_guard<std::mutex> lock(mutex_);
        taken_.clear();
        released_.clear();
    }
    /// Claims row `id` for the running pass. False when a draft holds it, or held it since the pass began: the draft
    /// may have filed the issue and deleted the row, which the pass's own copy of the queue still has.
    bool TryTake(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (held_.find(id) != held_.end() || released_.find(id) != released_.end()) {
            return false;
        }
        taken_.insert(id);
        return true;
    }
    /// Holds row `id` until the app closes: its issue was filed, but the row could not be removed.
    void HoldForGood(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++held_[id];
    }
    /// The pass is done with row `id` and the row is still queued: a draft may hold it again.
    void GiveBack(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        taken_.erase(id);
    }

  private:
    friend class PendingCreateHold;
    void Release(std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::int64_t, int>::iterator it = held_.find(id);
        if (it != held_.end() && --it->second <= 0) {
            held_.erase(it);
            released_.insert(id);
        }
    }

    mutable std::mutex mutex_;
    std::map<std::int64_t, int> held_; ///< row id -> live holds
    std::set<std::int64_t> taken_;     ///< rows the running pass has claimed
    std::set<std::int64_t> released_;  ///< rows whose last hold went since that pass began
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
        if (taken_.find(row.Id) != taken_.end()) {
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
