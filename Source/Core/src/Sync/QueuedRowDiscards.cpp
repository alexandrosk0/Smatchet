#include "Sync/QueuedRowDiscards.h"

#include "BackendAuditTrail.h"
#include "Logger.h"

#include <nlohmann/json.hpp>

#include <exception>

namespace smatchet {
namespace sync {

namespace {

// What the backend audit trail has always called these deletes, and the detail keys that name the row.
struct AuditNames {
    const char* Op;
    const char* DeadOp;
    const char* IdKey;
    const char* DeadIdKey;
};

AuditNames AuditNamesOf(SyncQueue queue) {
    switch (queue) {
    case SyncQueue::Creates:
        return {"offline_queue_delete", "offline_dead_letter_delete", "pending_create_id", "dead_id"};
    case SyncQueue::FieldEdits:
        return {"offline_queue_field_edit_delete", "offline_dead_field_edit_delete", "pending_field_edit_id",
                "dead_field_edit_id"};
    case SyncQueue::Actions:
        break;
    }
    return {"offline_queue_action_delete", "offline_dead_action_delete", "pending_action_id", "dead_id"};
}

void AuditDelete(const QueuedRowRef& row, const std::string& error) {
    const AuditNames names = AuditNamesOf(row.Queue);
    BackendAuditTrail::AppendResult(row.Dead ? names.DeadOp : names.Op, "ui", std::string(), std::to_string(row.Id),
                                    error.empty(), error,
                                    nlohmann::json{{row.Dead ? names.DeadIdKey : names.IdKey, row.Id}});
}

void DeleteDeadRow(ISyncCache& cache, const QueuedRowRef& row) {
    switch (row.Queue) {
    case SyncQueue::Creates:
        cache.DeleteDeadPendingCreates({row.Id});
        return;
    case SyncQueue::FieldEdits:
        cache.DeleteDeadPendingFieldEdits({row.Id});
        return;
    case SyncQueue::Actions:
        cache.DeleteDeadPendingAction(row.Id);
        return;
    }
}

} // namespace

QueuedRowDiscards::QueuedRowDiscards(Deps deps) : deps_(std::move(deps)), tasks_(deps_.Launch) {}

void QueuedRowDiscards::Post_(std::function<void()> task) {
    const std::string error = tasks_.Post(std::move(task));
    if (!error.empty()) {
        // The task stays queued: the next one, or the flush at shutdown, runs it. Until then the rows stay held.
        LOG_WARN("QueuedRowDiscards: could not start the worker: %s", error.c_str());
    }
}

std::shared_ptr<ISyncCache> QueuedRowDiscards::CacheOf_(const Batch& batch) const {
    const std::shared_ptr<ISyncCache> now = deps_.CacheNow();
    const std::shared_ptr<ISyncCache> then = batch.Cache.lock();
    return now && now.get() == then.get() ? now : nullptr;
}

bool QueuedRowDiscards::Find_(std::uint64_t id, Batch& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = batches_.find(id);
    if (it == batches_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

void QueuedRowDiscards::Sort_(std::uint64_t id, const std::vector<QueuedRowRef>& stayed,
                              const std::set<QueuedRowRef>& conflicts) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = batches_.find(id);
    if (it == batches_.end()) {
        return;
    }
    it->second.Conflicts = conflicts;
    std::vector<QueuedRowRef>& rows = it->second.Rows;
    for (const QueuedRowRef& row : stayed) {
        held_.erase(row);
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&row](const QueuedRowRef& other) { return !(other < row) && !(row < other); }),
                   rows.end());
    }
}

void QueuedRowDiscards::Release_(std::uint64_t id, const std::shared_ptr<ISyncCache>& cache) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = batches_.find(id);
        if (it != batches_.end()) {
            for (const QueuedRowRef& row : it->second.Rows) {
                held_.erase(row);
            }
            batches_.erase(it);
        }
    }
    RepublishFrom_(cache);
}

void QueuedRowDiscards::RepublishFrom_(const std::shared_ptr<ISyncCache>& cache) {
    // A cache that replaced the batch's own was read while the batch still hid its ids, and those can be other rows.
    const std::shared_ptr<ISyncCache> from = cache ? cache : deps_.CacheNow();
    if (from) {
        deps_.Republish(*from);
    }
}

std::uint64_t QueuedRowDiscards::Discard(const std::vector<QueuedRowRef>& rows,
                                         std::function<void(std::size_t)> onNotDiscarded) {
    Batch batch;
    batch.Cache = deps_.CacheNow();
    std::uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const QueuedRowRef& row : rows) {
            if (held_.insert(row).second) { // a second click before the row left the list adds nothing
                batch.Rows.push_back(row);
            }
        }
        if (batch.Rows.empty()) {
            return 0;
        }
        id = ++lastBatch_;
        batches_[id] = std::move(batch);
    }
    Post_([this, id, onNotDiscarded]() { RunDiscard_(id, onNotDiscarded); });
    return id;
}

std::size_t QueuedRowDiscards::RowsIn(std::uint64_t batch) const {
    Batch found;
    return Find_(batch, found) ? found.Rows.size() : 0;
}

void QueuedRowDiscards::Undo(std::uint64_t batch, std::function<void(const QueuedRowUndoResult&)> onDone) {
    Post_([this, batch, onDone]() { RunUndo_(batch, onDone); });
}

void QueuedRowDiscards::Commit(std::uint64_t batch, std::function<void(std::size_t)> onStillQueued,
                               std::function<void()> onDeleted) {
    Post_([this, batch, onStillQueued, onDeleted]() { RunCommit_(batch, onStillQueued, onDeleted); });
}

bool QueuedRowDiscards::IsHeld(SyncQueue queue, std::int64_t id) const {
    QueuedRowRef row;
    row.Queue = queue;
    row.Id = id;
    std::lock_guard<std::mutex> lock(mutex_);
    return held_.count(row) != 0;
}

bool QueuedRowDiscards::HidesDeadRow(SyncQueue queue, std::int64_t deadId, std::int64_t originalId,
                                     const std::string& terminalReason) const {
    QueuedRowRef row;
    row.Queue = queue;
    row.Id = deadId;
    row.Dead = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (held_.count(row) != 0) {
            return true;
        }
    }
    return terminalReason == kDiscardedByUserReason && IsHeld(queue, originalId);
}

void QueuedRowDiscards::RunDiscard_(std::uint64_t id, const std::function<void(std::size_t)>& onNotDiscarded) {
    Batch batch;
    if (!Find_(id, batch)) {
        return;
    }
    const std::shared_ptr<ISyncCache> cache = CacheOf_(batch);
    std::vector<QueuedRowRef> stayed;
    std::set<QueuedRowRef> conflicts;
    for (const QueuedRowRef& row : batch.Rows) {
        if (row.Dead) {
            continue; // held is enough
        }
        try {
            if (!cache) {
                stayed.push_back(row);
            } else if (!cache->DiscardPendingRow(row.Queue, row.Id) && cache->HasPendingRow(row.Queue, row.Id)) {
                if (row.Queue == SyncQueue::FieldEdits) {
                    conflicts.insert(row); // the one kind of queued row the cache does not discard: held is enough
                } else {
                    stayed.push_back(row); // queued again by another running copy between the two calls
                }
            }
            // Neither discarded nor queued: a send that was already under way finished first.
        } catch (const std::exception& ex) {
            LOG_ERROR("QueuedRowDiscards: discarding id=%lld failed: %s", static_cast<long long>(row.Id), ex.what());
            stayed.push_back(row);
        }
    }
    Sort_(id, stayed, conflicts); // what stayed must be seen, and will be sent
    RepublishFrom_(cache);
    LOG_INFO("QueuedRowDiscards: batch %llu: %zu row(s), %zu conflicted, %zu stayed queued",
             static_cast<unsigned long long>(id), batch.Rows.size(), conflicts.size(), stayed.size());
    if (!stayed.empty() && onNotDiscarded) {
        const std::size_t count = stayed.size();
        deps_.PostToUi([onNotDiscarded, count]() { onNotDiscarded(count); });
    }
}

void QueuedRowDiscards::RunUndo_(std::uint64_t id, const std::function<void(const QueuedRowUndoResult&)>& onDone) {
    Batch batch;
    if (!Find_(id, batch)) {
        return;
    }
    const std::shared_ptr<ISyncCache> cache = CacheOf_(batch);
    QueuedRowUndoResult result;
    for (const QueuedRowRef& row : batch.Rows) {
        if (!cache) {
            ++result.Gone;
        } else if (row.Dead) {
            ++result.Restored;
        } else {
            try {
                if (cache->UndoDiscardedRow(row.Queue, row.Id) || cache->HasPendingRow(row.Queue, row.Id)) {
                    ++result.Restored;
                } else {
                    ++result.Gone;
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("QueuedRowDiscards: undoing the discard of id=%lld failed: %s",
                          static_cast<long long>(row.Id), ex.what());
                ++result.Failed;
            }
        }
    }
    Release_(id, cache);
    LOG_INFO("QueuedRowDiscards: batch %llu undone: restored=%zu gone=%zu failed=%zu",
             static_cast<unsigned long long>(id), result.Restored, result.Gone, result.Failed);
    if (onDone) {
        deps_.PostToUi([onDone, result]() { onDone(result); });
    }
}

void QueuedRowDiscards::RunCommit_(std::uint64_t id, const std::function<void(std::size_t)>& onStillQueued,
                                   const std::function<void()>& onDeleted) {
    Batch batch;
    if (!Find_(id, batch)) {
        return;
    }
    const std::shared_ptr<ISyncCache> cache = CacheOf_(batch);
    if (!cache) {
        LOG_INFO("QueuedRowDiscards: batch %llu dropped, the local cache was replaced",
                 static_cast<unsigned long long>(id));
        Release_(id, nullptr);
        return;
    }
    std::size_t stillQueued = 0;
    std::size_t deleted = 0;
    for (const QueuedRowRef& row : batch.Rows) {
        const bool conflicted = batch.Conflicts.count(row) != 0;
        try {
            if (row.Dead) {
                DeleteDeadRow(*cache, row);
            } else if (conflicted) {
                cache->DeletePendingFieldEdit(row.Id);
            } else if (!cache->DeleteDiscardedRow(row.Queue, row.Id)) {
                continue; // sent, or kept as a real failure: nothing was deleted
            }
            ++deleted;
            AuditDelete(row, std::string());
        } catch (const std::exception& ex) {
            // The row turns up in the failed list, or among the conflicts, where it can be deleted again.
            LOG_ERROR("QueuedRowDiscards: deleting discarded id=%lld failed: %s", static_cast<long long>(row.Id),
                      ex.what());
            AuditDelete(row, ex.what());
            stillQueued += conflicted ? 1 : 0;
        }
    }
    if (onDeleted && deleted != 0 && deleted == batch.Rows.size()) {
        try {
            onDeleted();
        } catch (const std::exception& ex) { // the batch must still be released
            LOG_ERROR("QueuedRowDiscards: the follow-up of batch %llu failed: %s", static_cast<unsigned long long>(id),
                      ex.what());
        }
    }
    Release_(id, cache);
    if (stillQueued != 0 && onStillQueued) {
        deps_.PostToUi([onStillQueued, stillQueued]() { onStillQueued(stillQueued); });
    }
}

bool IsStillQueued(ISyncCache& cache, const QueuedRowDiscards* discards, SyncQueue queue, std::int64_t id) {
    if (discards != nullptr && discards->IsHeld(queue, id)) {
        return false;
    }
    try {
        return cache.HasPendingRow(queue, id);
    } catch (const std::exception& ex) {
        LOG_ERROR("IsStillQueued: id=%lld could not be read; not sent in this pass: %s", static_cast<long long>(id),
                  ex.what());
        return false;
    }
}

} // namespace sync
} // namespace smatchet
