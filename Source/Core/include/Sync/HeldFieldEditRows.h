#pragma once

// Queue rows of edits that this process still has in memory: one that is being sent, or one that waits behind it. They
// are written when the system may end the app (Android, on its way to the background), so that a kill loses nothing.
// While the process lives, its own copy of the edit decides: such a row is not sent, shown or counted. The hold is in
// memory only, so after a kill the row is an ordinary queued edit.
// Not QueuedRowDiscards: those rows were deleted by the user and wait for an Undo.

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

class ISyncCache;

namespace smatchet {
namespace sync {

/// Thread-safe. A hold is named by a ticket and not by the row's id: a recreated cache gives the same ids out again.
class HeldFieldEditRows {
  public:
    struct Row {
        std::int64_t Ticket = 0;
        std::int64_t Id = 0;
    };

    /// The hold's ticket, never 0.
    std::int64_t Hold(const std::shared_ptr<ISyncCache>& cache, std::int64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::int64_t ticket = ++lastTicket_;
        holds_[ticket] = Held{cache, id, false};
        return ticket;
    }

    /// The edit has its result, so its row has to go. The hold stays until it is gone.
    void Settle(std::int64_t ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = holds_.find(ticket);
        if (it != holds_.end()) {
            it->second.Settled = true;
        }
    }

    void Release(std::int64_t ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        holds_.erase(ticket);
    }

    bool IsHeld(const ISyncCache& cache, std::int64_t id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::any_of(holds_.begin(), holds_.end(), [&](const std::pair<const std::int64_t, Held>& hold) {
            return hold.second.Id == id && hold.second.Cache.lock().get() == &cache;
        });
    }

    /// The id of the ticket's row in `cache`, 0 when it is not in that cache or not held.
    std::int64_t RowIn(const ISyncCache& cache, std::int64_t ticket) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = holds_.find(ticket);
        return it != holds_.end() && it->second.Cache.lock().get() == &cache ? it->second.Id : 0;
    }

    /// The rows of `cache` that have to go. Settled holds on a cache that no longer exists are released.
    std::vector<Row> SettledIn(const ISyncCache& cache) {
        std::vector<Row> rows;
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = holds_.begin(); it != holds_.end();) {
            const bool here = it->second.Cache.lock().get() == &cache;
            if (it->second.Settled && here) {
                rows.push_back(Row{it->first, it->second.Id});
            }
            it = it->second.Settled && it->second.Cache.expired() ? holds_.erase(it) : std::next(it);
        }
        return rows;
    }

  private:
    struct Held {
        std::weak_ptr<ISyncCache> Cache;
        std::int64_t Id;
        bool Settled;
    };

    mutable std::mutex mutex_;
    std::map<std::int64_t, Held> holds_; ///< by ticket
    std::int64_t lastTicket_ = 0;
};

} // namespace sync
} // namespace smatchet
