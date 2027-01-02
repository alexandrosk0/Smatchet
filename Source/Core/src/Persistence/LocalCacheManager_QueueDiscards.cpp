#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "Logger.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdint>
#include <ctime>
#include <exception>
#include <string>

// LocalCacheManager's discard-with-Undo operations and the change of a row's account, the same for the three offline
// queues: each has a live table and a dead-letter twin that stores the live row's columns under `original_id`. A
// discarded row waits in the twin with the reason kDiscardedByUserReason until it is put back or deleted
// (Sync/QueuedRowDiscards.h). No schema of its own.

namespace {

struct QueueTables {
    const char* Live;
    const char* Dead;
    const char* Columns;   ///< the columns both tables have, besides the ids
    const char* DiscardIf; ///< extra condition on the live row, or ""
    /// Live columns the twin has no copy of, and what Undo gives them (", column" and ", value"), or "".
    const char* RestoreColumns;
    const char* RestoreValues;
};

QueueTables TablesOf(SyncQueue queue) {
    switch (queue) {
    case SyncQueue::Creates:
        return {"pending_creates",
                "pending_creates_dead",
                "payload, backend_key, attempts, last_error, created_at, claimed_by, claimed_at",
                "",
                "",
                ""};
    case SyncQueue::FieldEdits:
        return {"pending_field_edits",
                "pending_field_edits_dead",
                "issue_key, field_id, fields_payload_json, original_rich_value, original_value, has_original_value, "
                "backend_key, queued_account, sent_display_value, attempts, last_error, created_at",
                " AND COALESCE(has_merge_conflict, 0) = 0",
                "",
                ""};
    case SyncQueue::Actions:
        break;
    }
    return {"pending_actions", "pending_actions_dead",
            "backend_key, kind, issue_key, payload_json, state, attempts, last_error, created_at", "",
            // A `sending` row may still be on its way out, here or in another running copy. As the claim itself is
            // gone, it counts as claimed at the discard by someone else: every copy waits that lease out.
            ", claimed_at", ", CASE WHEN state = 'sending' THEN archived_at ELSE 0 END"};
}

// `sql` with its first parameter bound to `id`, and the second (when it has one) to the discarded reason.
int ExecForRow(SQLite::Database& db, const std::string& sql, std::int64_t id, bool withReason) {
    SQLite::Statement stmt(db, sql);
    stmt.bind(1, id);
    if (withReason) {
        stmt.bind(2, kDiscardedByUserReason);
    }
    return stmt.exec();
}

// The discarded copy of a row. The same id can have older dead letters of its own; only this reason is ours.
constexpr const char* kDiscardedCopy = " WHERE original_id = ?1 AND terminal_reason = ?2";

} // namespace

bool LocalCacheManager::DiscardPendingRow(SyncQueue queue, std::int64_t id) {
    const QueueTables t = TablesOf(queue);
    const std::string columns = t.Columns;
    return LoggedQueueOp_("DiscardPendingRow", id, [&]() {
        return RunDurableTxn_("DiscardPendingRow", [&](const ConnGuard&, SQLite::Database& db) -> bool {
            SQLite::Statement copy(db, std::string("INSERT INTO ") + t.Dead + " (original_id, " + columns +
                                           ", archived_at, terminal_reason) SELECT id, " + columns + ", ?2, ?3 FROM " +
                                           t.Live + " WHERE id = ?1" + t.DiscardIf);
            copy.bind(1, id);
            copy.bind(2, static_cast<std::int64_t>(std::time(nullptr)));
            copy.bind(3, kDiscardedByUserReason);
            if (copy.exec() == 0) {
                return false;
            }
            ExecForRow(db, std::string("DELETE FROM ") + t.Live + " WHERE id = ?1", id, false);
            return true;
        });
    });
}

bool LocalCacheManager::UndoDiscardedRow(SyncQueue queue, std::int64_t id) {
    const QueueTables t = TablesOf(queue);
    const std::string columns = t.Columns;
    return LoggedQueueOp_("UndoDiscardedRow", id, [&]() {
        return RunDurableTxn_("UndoDiscardedRow", [&](const ConnGuard&, SQLite::Database& db) -> bool {
            // The ids are AUTOINCREMENT, so no later row can have taken this one.
            if (ExecForRow(db,
                           std::string("INSERT INTO ") + t.Live + " (id, " + columns + t.RestoreColumns +
                               ") SELECT original_id, " + columns + t.RestoreValues + " FROM " + t.Dead +
                               kDiscardedCopy,
                           id, true) == 0) {
                return false;
            }
            ExecForRow(db, std::string("DELETE FROM ") + t.Dead + kDiscardedCopy, id, true);
            return true;
        });
    });
}

bool LocalCacheManager::DeleteDiscardedRow(SyncQueue queue, std::int64_t id) {
    return LoggedQueueOp_("DeleteDiscardedRow", id, [&]() {
        return RunDurableTxn_("DeleteDiscardedRow", [&](const ConnGuard&, SQLite::Database& db) {
            return ExecForRow(db, std::string("DELETE FROM ") + TablesOf(queue).Dead + kDiscardedCopy, id, true) > 0;
        });
    });
}

bool LocalCacheManager::HasPendingRow(SyncQueue queue, std::int64_t id) {
    return LoggedQueueOp_("HasPendingRow", id, [&]() {
        const ConnGuard guard(*this, "HasPendingRow");
        SQLite::Statement query(conn(guard), std::string("SELECT 1 FROM ") + TablesOf(queue).Live + " WHERE id = ?1");
        query.bind(1, id);
        return query.executeStep();
    });
}

bool LocalCacheManager::ReassignPendingRow(SyncQueue queue, std::int64_t id, const PendingRowAccount& from,
                                           const PendingRowAccount& to) {
    const bool edit = queue == SyncQueue::FieldEdits;
    const std::string payload = queue == SyncQueue::Creates ? "payload" : edit ? "fields_payload_json" : "payload_json";
    std::string sql = std::string("UPDATE ") + TablesOf(queue).Live + " SET backend_key = ?2, " + payload +
                      " = ?3, attempts = 0, last_error = ''";
    std::string where = " WHERE id = ?1 AND backend_key = ?4 AND " + payload + " = ?5";
    if (edit) {
        sql += ", queued_account = ?6, sent_display_value = NULL"; // it was sent to the other account, if at all
        where += " AND queued_account = ?7";
    } else {
        where += queue == SyncQueue::Creates ? " AND claimed_at = 0" : " AND state <> 'sending'";
    }
    sql += where;
    return LoggedQueueOp_("ReassignPendingRow", id, [&]() {
        return RunDurableTxn_("ReassignPendingRow", [&](const ConnGuard&, SQLite::Database& db) -> bool {
            SQLite::Statement update(db, sql);
            update.bind(1, id);
            update.bind(2, to.BackendKey);
            update.bind(3, to.Payload);
            update.bind(4, from.BackendKey);
            update.bind(5, from.Payload);
            if (edit) {
                update.bind(6, to.Account);
                update.bind(7, from.Account);
            }
            return update.exec() > 0;
        });
    });
}

bool LocalCacheManager::DeleteQueueRow_(const char* op, SyncQueue queue, std::int64_t id) {
    const QueueTables t = TablesOf(queue);
    return LoggedQueueOp_(op, id, [&]() {
        return RunDurableTxn_(op, [&](const ConnGuard&, SQLite::Database& db) -> bool {
            const bool removed = ExecForRow(db, std::string("DELETE FROM ") + t.Live + " WHERE id = ?1", id, false) > 0;
            ExecForRow(db, std::string("DELETE FROM ") + t.Dead + kDiscardedCopy, id, true);
            return removed;
        });
    });
}

bool LocalCacheManager::ArchiveDiscardedCopy_(const ConnGuard& /*guard*/, SQLite::Database& db, SyncQueue queue,
                                              std::int64_t id, const std::string& terminalReason,
                                              const std::string& terminalError) {
    SQLite::Statement relabel(db, std::string("UPDATE ") + TablesOf(queue).Dead +
                                      " SET terminal_reason = ?3, last_error = CASE WHEN ?4 <> '' THEN ?4 ELSE "
                                      "last_error END" +
                                      kDiscardedCopy);
    relabel.bind(1, id);
    relabel.bind(2, kDiscardedByUserReason);
    relabel.bind(3, terminalReason);
    relabel.bind(4, terminalError);
    return relabel.exec() > 0;
}
