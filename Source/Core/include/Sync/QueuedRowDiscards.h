#pragma once

// QueuedRowDiscards — "Discard" on offline-queue rows with an Undo window (audit finding #90). A discarded row is
// moved out of the live queue table at once, so replay cannot send it while the Undo is on offer, and Undo puts the
// same row back: same id, so the same place in the queue, and the same attempts, state, bases and attachments.
//
// - Discard / Undo / Commit return at once. Their SQLite work runs in the order they were called, on one background
//   queue, and then republishes the queue views.
// - From the call to Discard until its Undo or Commit has run, the rows are "held": replay skips them (a send that
//   had already started still finishes, and then there is nothing left to undo) and the queue views leave them out.
// - A row that had already failed is only hidden while held; Commit deletes it. The same goes for an edit with a merge
//   conflict: the dead-letter twin cannot keep the conflict, and replay never sends such a row anyway.
// - A batch belongs to the cache object it was discarded from: after a recreate the ids mean other rows, so nothing
//   is written.
// - If the app dies inside the window the rows are found in the failed list with the reason `discarded`: not sent,
//   not lost. An edit with a merge conflict is still among the conflicts instead.
//
// Any thread. The callbacks are delivered through `PostToUi`, except Commit's `onDeleted`. Lifetime: the owner outlives
// every task it launched, and calls Flush before the cache closes.

#include "ISyncCache.h"
#include "SerialTaskQueue.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace sync {

struct QueuedRowRef {
    SyncQueue Queue = SyncQueue::Creates;
    std::int64_t Id = 0; ///< the queue id, or the dead-letter id when `Dead`
    bool Dead = false;   ///< a row that had already failed
};

inline bool operator<(const QueuedRowRef& a, const QueuedRowRef& b) {
    if (a.Queue != b.Queue) {
        return a.Queue < b.Queue;
    }
    return a.Dead != b.Dead ? b.Dead : a.Id < b.Id;
}

struct QueuedRowUndoResult {
    std::size_t Restored = 0;
    std::size_t Gone = 0;   ///< sent, or moved to the failed list, before the discard took effect
    std::size_t Failed = 0; ///< the local database refused; the row is in the failed list
};

class QueuedRowDiscards {
  public:
    struct Deps {
        std::function<std::shared_ptr<ISyncCache>()> CacheNow;
        SerialTaskQueue::Launcher Launch;
        std::function<void(ISyncCache&)> Republish; ///< worker: reread the queue views from this cache
        std::function<void(std::function<void()>)> PostToUi;
    };

    explicit QueuedRowDiscards(Deps deps);
    QueuedRowDiscards(const QueuedRowDiscards&) = delete;
    QueuedRowDiscards& operator=(const QueuedRowDiscards&) = delete;

    /// Hold `rows` and take them out of the queue. Returns the batch to pass to Undo or Commit, 0 when every row is
    /// already held. `onNotDiscarded` is posted with the number of rows that had to stay queued, if any.
    std::uint64_t Discard(const std::vector<QueuedRowRef>& rows, std::function<void(std::size_t)> onNotDiscarded);
    /// How many rows the batch holds: those that Discard took and that did not have to stay queued.
    std::size_t RowsIn(std::uint64_t batch) const;
    /// Put the batch back. `onDone` is posted with what became of its rows.
    void Undo(std::uint64_t batch, std::function<void(const QueuedRowUndoResult&)> onDone);
    /// The Undo is over: delete the batch for good. `onStillQueued` is posted with the number of conflicted edits the
    /// database would not delete, if any: they are shown again. (Any other row that fails turns up in the failed list.)
    /// `onDeleted` runs when every row of the batch was deleted: none was sent, failed or stayed queued. It runs on the
    /// background queue, before the batch stops being held, so what it writes is also done when the app is closing and
    /// nothing posted to the UI runs any more.
    void Commit(std::uint64_t batch, std::function<void(std::size_t)> onStillQueued,
                std::function<void()> onDeleted = nullptr);

    /// True while queue row `id` is held.
    bool IsHeld(SyncQueue queue, std::int64_t id) const;
    /// True when a dead-letter row belongs to a held batch, so no list shows it as a failure.
    bool HidesDeadRow(SyncQueue queue, std::int64_t deadId, std::int64_t originalId,
                      const std::string& terminalReason) const;

    /// Takes the held rows out of one queue's freshly read live and dead rows.
    template <typename LiveRow, typename DeadRow>
    void DropHeldRows(SyncQueue queue, std::vector<LiveRow>& live, std::vector<DeadRow>& dead) const {
        live.erase(std::remove_if(live.begin(), live.end(), [&](const LiveRow& row) { return IsHeld(queue, row.Id); }),
                   live.end());
        dead.erase(std::remove_if(dead.begin(), dead.end(),
                                  [&](const DeadRow& row) {
                                      return HidesDeadRow(queue, row.DeadId, OriginalIdOf(row), row.TerminalReason);
                                  }),
                   dead.end());
    }

    /// Run everything called so far (tests, shutdown); see SerialTaskQueue::Flush.
    bool Flush(std::chrono::milliseconds timeout) { return tasks_.Flush(timeout); }

  private:
    template <typename DeadRow> static std::int64_t OriginalIdOf(const DeadRow& row) { return row.OriginalId; }
    static std::int64_t OriginalIdOf(const DeadPendingAction& row) { return row.Row.Id; }

    struct Batch {
        std::vector<QueuedRowRef> Rows;
        std::set<QueuedRowRef> Conflicts; ///< the rows that wait in the live queue table, not in its twin
        std::weak_ptr<ISyncCache> Cache;
    };

    void Post_(std::function<void()> task);
    /// The batch's cache, or null when it is closed or was replaced since.
    std::shared_ptr<ISyncCache> CacheOf_(const Batch& batch) const;
    bool Find_(std::uint64_t id, Batch& out) const;
    /// Stop holding the batch and refresh the views, see RepublishFrom_.
    void Release_(std::uint64_t id, const std::shared_ptr<ISyncCache>& cache);
    /// Refresh the views from `cache`, or from the cache that is open now when the batch's own is gone (null).
    void RepublishFrom_(const std::shared_ptr<ISyncCache>& cache);
    /// Take `stayed` out of the batch, so nothing later touches a row that a new batch may hold, and note `conflicts`.
    void Sort_(std::uint64_t id, const std::vector<QueuedRowRef>& stayed, const std::set<QueuedRowRef>& conflicts);

    void RunDiscard_(std::uint64_t id, const std::function<void(std::size_t)>& onNotDiscarded);
    void RunUndo_(std::uint64_t id, const std::function<void(const QueuedRowUndoResult&)>& onDone);
    void RunCommit_(std::uint64_t id, const std::function<void(std::size_t)>& onStillQueued,
                    const std::function<void()>& onDeleted);

    Deps deps_;
    mutable std::mutex mutex_;
    std::map<std::uint64_t, Batch> batches_;
    std::set<QueuedRowRef> held_;
    std::uint64_t lastBatch_ = 0;
    SerialTaskQueue tasks_;
};

/// Replay's last look before it sends queue row `id`: false when the row was discarded (or left the queue some other
/// way) after the pass read it, or when the queue cannot be read.
bool IsStillQueued(ISyncCache& cache, const QueuedRowDiscards* discards, SyncQueue queue, std::int64_t id);

} // namespace sync
} // namespace smatchet
