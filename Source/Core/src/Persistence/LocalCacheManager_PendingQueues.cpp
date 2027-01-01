// LocalCacheManager — the offline write queues: `pending_creates` and `pending_field_edits` with their
// dead-letter twins. Split from LocalCacheManager.cpp as a pure move (no logic change) to keep both
// translation units under the line ceiling; the schema, pragmas, ticket rows and the one-time migrations
// stay in LocalCacheManager.cpp.

#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "IssueDraft.h"
#include "Logger.h"
#include "OfflineQueueReplayPolicy.h"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <string>

std::int64_t LocalCacheManager::EnqueuePendingCreate(const std::string& backendKey, const std::string& payload) {
    try {
        const ConnGuard guard(*this, "EnqueuePendingCreate");
        SQLite::Database& db = conn(guard);
        const auto now = std::chrono::system_clock::now();
        const std::int64_t epoch = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        SQLite::Statement insert(db, "INSERT INTO pending_creates (payload, backend_key, attempts, last_error, "
                                     "created_at) VALUES (?, ?, 0, '', ?) RETURNING id");
        insert.bind(1, payload);
        insert.bind(2, backendKey);
        insert.bind(3, epoch);
        return lcm_detail::StepReturningId(insert);
    } catch (const std::exception& ex) {
        NoteIfCorruption_("EnqueuePendingCreate", ex);
        LOG_ERROR("LocalCacheManager::EnqueuePendingCreate failed err=%s", ex.what());
        throw;
    }
}

std::vector<PendingCreate> LocalCacheManager::LoadPendingCreates() {
    try {
        const ConnGuard guard(*this, "LoadPendingCreates");
        SQLite::Database& db = conn(guard);
        std::vector<PendingCreate> results;
        SQLite::Statement query(db, "SELECT id, payload, attempts, last_error, created_at, backend_key, "
                                    "claimed_by, claimed_at FROM pending_creates ORDER BY id ASC");
        while (query.executeStep()) {
            PendingCreate pc;
            pc.Id = query.getColumn(0).getInt64();
            pc.Payload = query.getColumn(1).getText();
            pc.Attempts = query.getColumn(2).getInt();
            pc.LastError = query.getColumn(3).isNull() ? std::string() : query.getColumn(3).getText();
            pc.CreatedAtEpochSec = query.getColumn(4).getInt64();
            pc.BackendKey = query.getColumn(5).isNull() ? std::string() : query.getColumn(5).getText();
            pc.ClaimIsOwn = claimToken_ == query.getColumn(6).getText();
            pc.ClaimedAtEpochSec = query.getColumn(7).getInt64();
            results.push_back(std::move(pc));
        }
        return results;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("LoadPendingCreates", ex);
        LOG_ERROR("LocalCacheManager::LoadPendingCreates failed err=%s", ex.what());
        throw;
    }
}

void LocalCacheManager::UpdatePendingCreate(std::int64_t id, int attempts, const std::string& lastError) {
    try {
        const ConnGuard guard(*this, "UpdatePendingCreate");
        SQLite::Database& db = conn(guard);
        SQLite::Statement update(db, "UPDATE pending_creates SET attempts = ?, last_error = ? WHERE id = ?");
        update.bind(1, attempts);
        update.bind(2, lastError);
        update.bind(3, id);
        update.exec();
    } catch (const std::exception& ex) {
        NoteIfCorruption_("UpdatePendingCreate", ex);
        LOG_ERROR("LocalCacheManager::UpdatePendingCreate failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

bool LocalCacheManager::ClaimPendingCreate(std::int64_t id) {
    try {
        const std::int64_t now =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        const bool claimed = RunTxn_("ClaimPendingCreate", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement claim(
                db, "UPDATE pending_creates SET claimed_by = ?, claimed_at = ? WHERE id = ? AND claimed_at = 0");
            claim.bind(1, claimToken_);
            claim.bind(2, now);
            claim.bind(3, id);
            return claim.exec() == 1;
        });
        LOG_TRACE("cache.queue: create id=%lld claim: %s", static_cast<long long>(id),
                  claimed ? "taken" : "refused (gone or already claimed)");
        return claimed;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::ClaimPendingCreate failed id=%lld err=%s", static_cast<long long>(id), ex.what());
        throw;
    }
}

void LocalCacheManager::ReleasePendingCreate(std::int64_t id, int attempts, const std::string& lastError) {
    try {
        RunTxn_("ReleasePendingCreate", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement release(db, "UPDATE pending_creates SET attempts = ?, last_error = ?, claimed_by = '', "
                                          "claimed_at = 0 WHERE id = ?");
            release.bind(1, attempts);
            release.bind(2, lastError);
            release.bind(3, id);
            release.exec();
            // The row the user discarded during this send: an Undo must not bring the ended claim back.
            SQLite::Statement discarded(db, "UPDATE pending_creates_dead SET attempts = ?, last_error = ?, claimed_by "
                                            "= '', claimed_at = 0 WHERE original_id = ? AND terminal_reason = ?");
            discarded.bind(1, attempts);
            discarded.bind(2, lastError);
            discarded.bind(3, id);
            discarded.bind(4, kDiscardedByUserReason);
            discarded.exec();
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::ReleasePendingCreate failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

void LocalCacheManager::UpdatePendingCreatePayload(std::int64_t id, const std::string& payload) {
    try {
        const ConnGuard guard(*this, "UpdatePendingCreatePayload");
        SQLite::Database& db = conn(guard);
        SQLite::Statement update(db, "UPDATE pending_creates SET payload = ? WHERE id = ?");
        update.bind(1, payload);
        update.bind(2, id);
        update.exec();
    } catch (const std::exception& ex) {
        NoteIfCorruption_("UpdatePendingCreatePayload", ex);
        LOG_ERROR("LocalCacheManager::UpdatePendingCreatePayload failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

bool LocalCacheManager::DeletePendingCreate(std::int64_t id) {
    return DeleteQueueRow_("DeletePendingCreate", SyncQueue::Creates, id);
}

bool LocalCacheManager::DiscardPendingCreate(std::int64_t id) {
    try {
        const std::int64_t now =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        return RunTxn_("DiscardPendingCreate", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement find(db, "SELECT claimed_at, payload FROM pending_creates WHERE id = ?");
            find.bind(1, id);
            if (!find.executeStep()) {
                return false;
            }
            const std::int64_t claimedAt = find.getColumn(0).getInt64();
            if (claimedAt != 0) {
                IssueDraft draft;
                std::string parseErr;
                const bool readable = IssueDraftHelpers::FromJson(find.getColumn(1).getString(), draft, parseErr);
                const std::size_t files = readable ? draft.StagedAttachments.size() : 0u;
                if (OfflineQueueReplayPolicy::CreateClaimMayStillRun(now, claimedAt, files)) {
                    return false;
                }
            }
            find.reset();
            SQLite::Statement del(db, "DELETE FROM pending_creates WHERE id = ?");
            del.bind(1, id);
            return del.exec() > 0;
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::DiscardPendingCreate failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

void LocalCacheManager::ArchivePendingCreate(std::int64_t id, const std::string& terminalReason,
                                             const std::string& terminalError) {
    try {
        // A missing row throws runtime_error, which is not a transient code: the attempt rolls back and propagates.
        RunTxn_("ArchivePendingCreate", [&](const ConnGuard& guard, SQLite::Database& db) {
            SQLite::Statement select(
                db, "SELECT payload, attempts, last_error, created_at, backend_key FROM pending_creates WHERE id = ?");
            select.bind(1, id);
            if (!select.executeStep()) {
                if (ArchiveDiscardedCopy_(guard, db, SyncQueue::Creates, id, terminalReason, terminalError)) {
                    return;
                }
                throw std::runtime_error("pending_create row not found");
            }
            const std::string payload =
                select.getColumn(0).isNull() ? std::string() : std::string(select.getColumn(0).getText());
            const int attempts = select.getColumn(1).getInt();
            const std::string lastError =
                !terminalError.empty()
                    ? terminalError
                    : (select.getColumn(2).isNull() ? std::string() : std::string(select.getColumn(2).getText()));
            const std::int64_t createdAtEpochSec = select.getColumn(3).getInt64();
            const std::string backendKey =
                select.getColumn(4).isNull() ? std::string() : std::string(select.getColumn(4).getText());
            const std::int64_t archivedAtEpochSec =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();

            SQLite::Statement insert(
                db,
                "INSERT INTO pending_creates_dead "
                "(original_id, payload, backend_key, attempts, last_error, created_at, archived_at, terminal_reason) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
            insert.bind(1, id);
            insert.bind(2, payload);
            insert.bind(3, backendKey);
            insert.bind(4, attempts);
            insert.bind(5, lastError);
            insert.bind(6, createdAtEpochSec);
            insert.bind(7, archivedAtEpochSec);
            insert.bind(8, terminalReason);
            insert.exec();

            SQLite::Statement del(db, "DELETE FROM pending_creates WHERE id = ?");
            del.bind(1, id);
            del.exec();
        });
    } catch (const std::exception& ex) {
        NoteIfCorruption_("ArchivePendingCreate", ex);
        LOG_ERROR("LocalCacheManager::ArchivePendingCreate failed id=%lld reason=%s err=%s", static_cast<long long>(id),
                  terminalReason.c_str(), ex.what());
        throw;
    }
}

std::vector<DeadPendingCreate> LocalCacheManager::LoadDeadPendingCreates() {
    try {
        const ConnGuard guard(*this, "LoadDeadPendingCreates");
        SQLite::Database& db = conn(guard);
        std::vector<DeadPendingCreate> results;
        SQLite::Statement query(db,
                                "SELECT dead_id, original_id, payload, attempts, last_error, created_at, archived_at, "
                                "terminal_reason, backend_key "
                                "FROM pending_creates_dead ORDER BY archived_at DESC, dead_id DESC");
        while (query.executeStep()) {
            DeadPendingCreate row;
            row.DeadId = query.getColumn(0).getInt64();
            row.OriginalId = query.getColumn(1).getInt64();
            row.Payload = query.getColumn(2).isNull() ? std::string() : std::string(query.getColumn(2).getText());
            row.Attempts = query.getColumn(3).getInt();
            row.LastError = query.getColumn(4).isNull() ? std::string() : std::string(query.getColumn(4).getText());
            row.CreatedAtEpochSec = query.getColumn(5).getInt64();
            row.ArchivedAtEpochSec = query.getColumn(6).getInt64();
            row.TerminalReason =
                query.getColumn(7).isNull() ? std::string() : std::string(query.getColumn(7).getText());
            row.BackendKey = query.getColumn(8).isNull() ? std::string() : std::string(query.getColumn(8).getText());
            results.push_back(std::move(row));
        }
        return results;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("LoadDeadPendingCreates", ex);
        LOG_ERROR("LocalCacheManager::LoadDeadPendingCreates failed err=%s", ex.what());
        throw;
    }
}

size_t LocalCacheManager::GetDeadPendingCreateCount() {
    try {
        const ConnGuard guard(*this, "GetDeadPendingCreateCount");
        SQLite::Database& db = conn(guard);
        SQLite::Statement countQuery(db, "SELECT COUNT(*) FROM pending_creates_dead");
        if (!countQuery.executeStep()) {
            return 0;
        }
        const int count = countQuery.getColumn(0).getInt();
        return count > 0 ? static_cast<size_t>(count) : 0u;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("GetDeadPendingCreateCount", ex);
        LOG_ERROR("LocalCacheManager::GetDeadPendingCreateCount failed err=%s", ex.what());
        throw;
    }
}

bool LocalCacheManager::RestoreDeadPendingCreate(const std::int64_t originalPendingId) {
    try {
        // The body returns the dead-letter id it restored (0 when none), so the log waits for the commit.
        const std::int64_t restoredDeadId =
            RunTxn_("RestoreDeadPendingCreate", [&](const ConnGuard&, SQLite::Database& db) -> std::int64_t {
                // Of a row discarded while it was being sent, the claim comes back too: that send may still land.
                SQLite::Statement sel(db, "SELECT dead_id, payload, backend_key, "
                                          "CASE WHEN terminal_reason = ?2 THEN claimed_by ELSE '' END, "
                                          "CASE WHEN terminal_reason = ?2 THEN claimed_at ELSE 0 END "
                                          "FROM pending_creates_dead "
                                          "WHERE original_id = ?1 ORDER BY dead_id DESC LIMIT 1");
                sel.bind(1, originalPendingId);
                sel.bind(2, kDiscardedByUserReason);
                if (!sel.executeStep()) {
                    return 0;
                }
                const std::int64_t deadId = sel.getColumn(0).getInt64();
                const std::string archivedPayload =
                    sel.getColumn(1).isNull() ? std::string() : std::string(sel.getColumn(1).getText());
                // Fresh-create scrub applied to the archived payload INSIDE this transaction, so nothing
                // can skip it; an update keeps its issue key (#2938). Unparseable payloads restore
                // verbatim; the replay tick's parse path terminally dead-letters real garbage.
                std::string parseErr;
                const std::string payload = IssueDraftHelpers::ScrubFreshCreatePayload(archivedPayload, parseErr);
                if (!parseErr.empty()) {
                    LOG_WARN("LocalCacheManager::RestoreDeadPendingCreate original_id=%lld payload parse failed (%s) — "
                             "restoring verbatim",
                             static_cast<long long>(originalPendingId), parseErr.c_str());
                }
                // Restore re-queues under the SAME backend the row was originally queued against
                // (multi-grid Slice 1c) — never the currently-focused context's key.
                const std::string backendKey =
                    sel.getColumn(2).isNull() ? std::string() : std::string(sel.getColumn(2).getText());
                const auto now = std::chrono::system_clock::now();
                const std::int64_t epoch =
                    std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
                SQLite::Statement ins(db, "INSERT INTO pending_creates (payload, backend_key, attempts, last_error, "
                                          "created_at, claimed_by, claimed_at) VALUES (?, ?, 0, '', ?, ?, ?)");
                ins.bind(1, payload);
                ins.bind(2, backendKey);
                ins.bind(3, epoch);
                ins.bind(4, sel.getColumn(3).getString());
                ins.bind(5, sel.getColumn(4).getInt64());
                ins.exec();
                SQLite::Statement delDead(db, "DELETE FROM pending_creates_dead WHERE dead_id = ?");
                delDead.bind(1, deadId);
                delDead.exec();
                return deadId;
            });
        if (restoredDeadId == 0) {
            return false;
        }
        LOG_INFO("LocalCacheManager::RestoreDeadPendingCreate original_id=%lld dead_id=%lld",
                 static_cast<long long>(originalPendingId), static_cast<long long>(restoredDeadId));
        return true;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("RestoreDeadPendingCreate", ex);
        LOG_ERROR("LocalCacheManager::RestoreDeadPendingCreate failed original_id=%lld err=%s",
                  static_cast<long long>(originalPendingId), ex.what());
        throw;
    }
}

namespace {

// The caller's one transaction covers all rows: a commit per row is a disk write per row (#2985).
std::vector<std::int64_t> DeleteDeadRows(SQLite::Database& db, const char* sql,
                                         const std::vector<std::int64_t>& deadIds) {
    std::vector<std::int64_t> removed;
    removed.reserve(deadIds.size());
    SQLite::Statement del(db, sql);
    for (const std::int64_t deadId : deadIds) {
        del.bind(1, deadId);
        if (del.exec() > 0) {
            removed.push_back(deadId);
        } else {
            LOG_WARN("LocalCacheManager: no failed row with dead_id=%lld to delete", static_cast<long long>(deadId));
        }
        del.reset();
    }
    return removed;
}

} // namespace

std::vector<std::int64_t> LocalCacheManager::DeleteDeadRows_(const char* op, const char* sql,
                                                             const std::vector<std::int64_t>& deadIds) {
    try {
        return RunTxn_(
            op, [sql, &deadIds](const ConnGuard&, SQLite::Database& db) { return DeleteDeadRows(db, sql, deadIds); });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::%s failed rows=%zu err=%s", op, deadIds.size(), ex.what());
        throw;
    }
}

std::vector<std::int64_t> LocalCacheManager::DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) {
    return DeleteDeadRows_("DeleteDeadPendingCreates", "DELETE FROM pending_creates_dead WHERE dead_id = ?", deadIds);
}

std::int64_t LocalCacheManager::AddPendingFieldEdit(const PendingFieldEditRecord& edit) {
    try {
        const ConnGuard guard(*this, "AddPendingFieldEdit");
        SQLite::Database& db = conn(guard);
        const auto now = std::chrono::system_clock::now();
        const std::int64_t epoch = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        SQLite::Statement insert(db, "INSERT INTO pending_field_edits (issue_key, field_id, fields_payload_json, "
                                     "original_rich_value, original_value, has_original_value, backend_key, attempts, "
                                     "last_error, created_at, queued_account, sent_display_value) "
                                     "VALUES (?, ?, ?, ?, ?, ?, ?, 0, '', ?, ?, ?) RETURNING id");
        insert.bind(1, edit.IssueKey);
        insert.bind(2, edit.FieldId);
        insert.bind(3, edit.FieldsPayloadJson);
        if (edit.OriginalRichValue.empty())
            insert.bind(4); // NULL
        else
            insert.bind(4, edit.OriginalRichValue);
        // original_value is stored NULL when blank to save space, but has_original_value records
        // whether a base was CAPTURED (presence) independent of its emptiness (ADR-0016).
        if (edit.OriginalValue.empty())
            insert.bind(5); // NULL
        else
            insert.bind(5, edit.OriginalValue);
        insert.bind(6, edit.HasOriginalValue ? 1 : 0);
        insert.bind(7, edit.BackendKey);
        insert.bind(8, epoch);
        insert.bind(9, edit.QueuedAccount);
        if (edit.HasSentDisplayValue)
            insert.bind(10, edit.SentDisplayValue);
        else
            insert.bind(10); // NULL
        return lcm_detail::StepReturningId(insert);
    } catch (const std::exception& ex) {
        NoteIfCorruption_("AddPendingFieldEdit", ex);
        LOG_ERROR("LocalCacheManager::AddPendingFieldEdit failed err=%s", ex.what());
        throw;
    }
}

std::vector<PendingFieldEditRecord> LocalCacheManager::LoadPendingFieldEdits() {
    try {
        const ConnGuard guard(*this, "LoadPendingFieldEdits");
        SQLite::Database& db = conn(guard);
        std::vector<PendingFieldEditRecord> results;
        SQLite::Statement query(db, "SELECT id, issue_key, field_id, fields_payload_json, "
                                    "COALESCE(original_rich_value, ''), "
                                    "COALESCE(has_merge_conflict, 0), COALESCE(conflict_context_json, ''), "
                                    "attempts, last_error, created_at, COALESCE(original_value, ''), "
                                    "COALESCE(has_original_value, 0), COALESCE(backend_key, ''), queued_account, "
                                    "sent_display_value FROM pending_field_edits ORDER BY id ASC");
        while (query.executeStep()) {
            PendingFieldEditRecord row;
            row.Id = query.getColumn(0).getInt64();
            row.IssueKey = query.getColumn(1).isNull() ? std::string() : std::string(query.getColumn(1).getText());
            row.FieldId = query.getColumn(2).isNull() ? std::string() : std::string(query.getColumn(2).getText());
            row.FieldsPayloadJson =
                query.getColumn(3).isNull() ? std::string() : std::string(query.getColumn(3).getText());
            row.OriginalRichValue =
                query.getColumn(4).isNull() ? std::string() : std::string(query.getColumn(4).getText());
            row.HasMergeConflict = query.getColumn(5).getInt() != 0;
            row.ConflictContextJson =
                query.getColumn(6).isNull() ? std::string() : std::string(query.getColumn(6).getText());
            row.Attempts = query.getColumn(7).getInt();
            row.LastError = query.getColumn(8).isNull() ? std::string() : std::string(query.getColumn(8).getText());
            row.CreatedAtEpochSec = query.getColumn(9).getInt64();
            row.OriginalValue =
                query.getColumn(10).isNull() ? std::string() : std::string(query.getColumn(10).getText());
            row.HasOriginalValue = query.getColumn(11).getInt() != 0;
            row.BackendKey = query.getColumn(12).isNull() ? std::string() : std::string(query.getColumn(12).getText());
            row.QueuedAccount = query.getColumn(13).getText();
            row.HasSentDisplayValue = !query.getColumn(14).isNull();
            row.SentDisplayValue = query.getColumn(14).getText(); // "" for NULL
            results.push_back(std::move(row));
        }
        return results;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("LoadPendingFieldEdits", ex);
        LOG_ERROR("LocalCacheManager::LoadPendingFieldEdits failed err=%s", ex.what());
        throw;
    }
}

void LocalCacheManager::UpdatePendingFieldEdit(std::int64_t id, int attempts, const std::string& lastError) {
    try {
        const ConnGuard guard(*this, "UpdatePendingFieldEdit");
        SQLite::Database& db = conn(guard);
        SQLite::Statement update(db, "UPDATE pending_field_edits SET attempts = ?, last_error = ? WHERE id = ?");
        update.bind(1, attempts);
        update.bind(2, lastError);
        update.bind(3, id);
        update.exec();
    } catch (const std::exception& ex) {
        NoteIfCorruption_("UpdatePendingFieldEdit", ex);
        LOG_ERROR("LocalCacheManager::UpdatePendingFieldEdit failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

void LocalCacheManager::MarkFieldEditConflict(std::int64_t id, const std::string& contextJson) {
    try {
        const ConnGuard guard(*this, "MarkFieldEditConflict");
        SQLite::Database& db = conn(guard);
        SQLite::Statement upd(
            db, "UPDATE pending_field_edits SET has_merge_conflict = 1, conflict_context_json = ? WHERE id = ?");
        upd.bind(1, contextJson);
        upd.bind(2, id);
        upd.exec();
    } catch (const std::exception& ex) {
        NoteIfCorruption_("MarkFieldEditConflict", ex);
        LOG_ERROR("LocalCacheManager::MarkFieldEditConflict failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

void LocalCacheManager::ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedPayloadJson) {
    try {
        const ConnGuard guard(*this, "ResolveFieldEditConflict");
        SQLite::Database& db = conn(guard);
        SQLite::Statement upd(db,
                              "UPDATE pending_field_edits SET has_merge_conflict = 0, conflict_context_json = NULL, "
                              "original_rich_value = NULL, original_value = NULL, has_original_value = 0, "
                              "sent_display_value = NULL, "
                              "fields_payload_json = ? WHERE id = ?");
        upd.bind(1, resolvedPayloadJson);
        upd.bind(2, id);
        upd.exec();
    } catch (const std::exception& ex) {
        NoteIfCorruption_("ResolveFieldEditConflict", ex);
        LOG_ERROR("LocalCacheManager::ResolveFieldEditConflict failed id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
        throw;
    }
}

bool LocalCacheManager::DeletePendingFieldEdit(std::int64_t id) {
    return DeleteQueueRow_("DeletePendingFieldEdit", SyncQueue::FieldEdits, id);
}

void LocalCacheManager::ArchivePendingFieldEdit(std::int64_t id, const std::string& terminalReason,
                                                const std::string& terminalError) {
    try {
        // A missing row throws runtime_error, which is not a transient code: the attempt rolls back and propagates.
        RunTxn_("ArchivePendingFieldEdit", [&](const ConnGuard& guard, SQLite::Database& db) {
            SQLite::Statement select(db, "SELECT issue_key, field_id, fields_payload_json, "
                                         "COALESCE(original_rich_value,''), attempts, last_error, created_at, "
                                         "COALESCE(original_value,''), COALESCE(has_original_value, 0), "
                                         "COALESCE(backend_key, ''), queued_account, sent_display_value FROM "
                                         "pending_field_edits WHERE id = ?");
            select.bind(1, id);
            if (!select.executeStep()) {
                if (ArchiveDiscardedCopy_(guard, db, SyncQueue::FieldEdits, id, terminalReason, terminalError)) {
                    return;
                }
                throw std::runtime_error("pending_field_edits row not found");
            }
            const std::string issueKey =
                select.getColumn(0).isNull() ? std::string() : std::string(select.getColumn(0).getText());
            const std::string fieldId =
                select.getColumn(1).isNull() ? std::string() : std::string(select.getColumn(1).getText());
            const std::string payload =
                select.getColumn(2).isNull() ? std::string() : std::string(select.getColumn(2).getText());
            const std::string originalRichValue =
                select.getColumn(3).isNull() ? std::string() : std::string(select.getColumn(3).getText());
            const int attempts = select.getColumn(4).getInt();
            const std::string lastError =
                !terminalError.empty()
                    ? terminalError
                    : (select.getColumn(5).isNull() ? std::string() : std::string(select.getColumn(5).getText()));
            const std::int64_t createdAtEpochSec = select.getColumn(6).getInt64();
            const std::string originalValue =
                select.getColumn(7).isNull() ? std::string() : std::string(select.getColumn(7).getText());
            const bool hasOriginalValue = select.getColumn(8).getInt() != 0;
            const std::string backendKey =
                select.getColumn(9).isNull() ? std::string() : std::string(select.getColumn(9).getText());
            const std::string queuedAccount = select.getColumn(10).getText();
            const bool hasSentDisplayValue = !select.getColumn(11).isNull();
            const std::string sentDisplayValue = select.getColumn(11).getText();
            const std::int64_t archivedAtEpochSec =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();

            SQLite::Statement insert(
                db, "INSERT INTO pending_field_edits_dead "
                    "(original_id, issue_key, field_id, fields_payload_json, original_rich_value, "
                    "original_value, has_original_value, backend_key, attempts, last_error, created_at, "
                    "archived_at, terminal_reason, queued_account, sent_display_value) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
            insert.bind(1, id);
            insert.bind(2, issueKey);
            insert.bind(3, fieldId);
            insert.bind(4, payload);
            if (originalRichValue.empty())
                insert.bind(5);
            else
                insert.bind(5, originalRichValue);
            if (originalValue.empty())
                insert.bind(6);
            else
                insert.bind(6, originalValue);
            insert.bind(7, hasOriginalValue ? 1 : 0);
            insert.bind(8, backendKey);
            insert.bind(9, attempts);
            insert.bind(10, lastError);
            insert.bind(11, createdAtEpochSec);
            insert.bind(12, archivedAtEpochSec);
            insert.bind(13, terminalReason);
            insert.bind(14, queuedAccount);
            if (hasSentDisplayValue)
                insert.bind(15, sentDisplayValue);
            else
                insert.bind(15); // NULL
            insert.exec();

            SQLite::Statement del(db, "DELETE FROM pending_field_edits WHERE id = ?");
            del.bind(1, id);
            del.exec();
        });
    } catch (const std::exception& ex) {
        NoteIfCorruption_("ArchivePendingFieldEdit", ex);
        LOG_ERROR("LocalCacheManager::ArchivePendingFieldEdit failed id=%lld reason=%s err=%s",
                  static_cast<long long>(id), terminalReason.c_str(), ex.what());
        throw;
    }
}

std::vector<DeadPendingFieldEdit> LocalCacheManager::LoadDeadPendingFieldEdits() {
    try {
        const ConnGuard guard(*this, "LoadDeadPendingFieldEdits");
        SQLite::Database& db = conn(guard);
        std::vector<DeadPendingFieldEdit> results;
        SQLite::Statement query(
            db, "SELECT dead_id, original_id, issue_key, field_id, fields_payload_json, attempts, last_error, "
                "created_at, archived_at, terminal_reason, COALESCE(backend_key, '') "
                "FROM pending_field_edits_dead ORDER BY archived_at DESC, dead_id DESC");
        while (query.executeStep()) {
            DeadPendingFieldEdit row;
            row.DeadId = query.getColumn(0).getInt64();
            row.OriginalId = query.getColumn(1).getInt64();
            row.IssueKey = query.getColumn(2).isNull() ? std::string() : std::string(query.getColumn(2).getText());
            row.FieldId = query.getColumn(3).isNull() ? std::string() : std::string(query.getColumn(3).getText());
            row.FieldsPayloadJson =
                query.getColumn(4).isNull() ? std::string() : std::string(query.getColumn(4).getText());
            row.Attempts = query.getColumn(5).getInt();
            row.LastError = query.getColumn(6).isNull() ? std::string() : std::string(query.getColumn(6).getText());
            row.CreatedAtEpochSec = query.getColumn(7).getInt64();
            row.ArchivedAtEpochSec = query.getColumn(8).getInt64();
            row.TerminalReason =
                query.getColumn(9).isNull() ? std::string() : std::string(query.getColumn(9).getText());
            row.BackendKey = query.getColumn(10).isNull() ? std::string() : std::string(query.getColumn(10).getText());
            results.push_back(std::move(row));
        }
        return results;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("LoadDeadPendingFieldEdits", ex);
        LOG_ERROR("LocalCacheManager::LoadDeadPendingFieldEdits failed err=%s", ex.what());
        throw;
    }
}

bool LocalCacheManager::RestoreDeadPendingFieldEdit(const std::int64_t originalPendingId) {
    try {
        // The body returns the dead-letter id it restored (0 when none), so the log waits for the commit.
        const std::int64_t restoredDeadId =
            RunTxn_("RestoreDeadPendingFieldEdit", [&](const ConnGuard&, SQLite::Database& db) -> std::int64_t {
                SQLite::Statement sel(db,
                                      "SELECT dead_id, issue_key, field_id, fields_payload_json, original_rich_value, "
                                      "original_value, COALESCE(has_original_value, 0), COALESCE(backend_key, ''), "
                                      "queued_account, sent_display_value "
                                      "FROM pending_field_edits_dead WHERE original_id = ? "
                                      "ORDER BY dead_id DESC LIMIT 1");
                sel.bind(1, originalPendingId);
                if (!sel.executeStep()) {
                    return 0;
                }
                const std::int64_t deadId = sel.getColumn(0).getInt64();
                const std::string issueKey =
                    sel.getColumn(1).isNull() ? std::string() : std::string(sel.getColumn(1).getText());
                const std::string fieldId =
                    sel.getColumn(2).isNull() ? std::string() : std::string(sel.getColumn(2).getText());
                const std::string payload =
                    sel.getColumn(3).isNull() ? std::string() : std::string(sel.getColumn(3).getText());
                const bool richIsNull = sel.getColumn(4).isNull();
                const std::string originalRichValue =
                    richIsNull ? std::string() : std::string(sel.getColumn(4).getText());
                const bool valueIsNull = sel.getColumn(5).isNull();
                const std::string originalValue = valueIsNull ? std::string() : std::string(sel.getColumn(5).getText());
                const bool hasOriginalValue = sel.getColumn(6).getInt() != 0;
                // Restore re-queues under the SAME backend the row was originally queued against
                // (multi-grid Slice 1c) — never the currently-focused context's key.
                const std::string backendKey =
                    sel.getColumn(7).isNull() ? std::string() : std::string(sel.getColumn(7).getText());
                const std::string queuedAccount = sel.getColumn(8).getText();
                const bool sentIsNull = sel.getColumn(9).isNull();
                const std::string sentDisplayValue = sel.getColumn(9).getText();
                const auto now = std::chrono::system_clock::now();
                const std::int64_t epoch =
                    std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
                SQLite::Statement ins(db,
                                      "INSERT INTO pending_field_edits (issue_key, field_id, fields_payload_json, "
                                      "original_rich_value, original_value, has_original_value, backend_key, attempts, "
                                      "last_error, created_at, queued_account, sent_display_value) "
                                      "VALUES (?, ?, ?, ?, ?, ?, ?, 0, '', ?, ?, ?)");
                ins.bind(1, issueKey);
                ins.bind(2, fieldId);
                ins.bind(3, payload);
                if (richIsNull)
                    ins.bind(4); // NULL
                else
                    ins.bind(4, originalRichValue);
                if (valueIsNull)
                    ins.bind(5); // NULL
                else
                    ins.bind(5, originalValue);
                ins.bind(6, hasOriginalValue ? 1 : 0);
                ins.bind(7, backendKey);
                ins.bind(8, epoch);
                ins.bind(9, queuedAccount);
                if (sentIsNull)
                    ins.bind(10); // NULL
                else
                    ins.bind(10, sentDisplayValue);
                ins.exec();
                SQLite::Statement delDead(db, "DELETE FROM pending_field_edits_dead WHERE dead_id = ?");
                delDead.bind(1, deadId);
                delDead.exec();
                return deadId;
            });
        if (restoredDeadId == 0) {
            return false;
        }
        LOG_INFO("LocalCacheManager::RestoreDeadPendingFieldEdit original_id=%lld dead_id=%lld",
                 static_cast<long long>(originalPendingId), static_cast<long long>(restoredDeadId));
        return true;
    } catch (const std::exception& ex) {
        NoteIfCorruption_("RestoreDeadPendingFieldEdit", ex);
        LOG_ERROR("LocalCacheManager::RestoreDeadPendingFieldEdit failed original_id=%lld err=%s",
                  static_cast<long long>(originalPendingId), ex.what());
        throw;
    }
}

std::vector<std::int64_t> LocalCacheManager::DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) {
    return DeleteDeadRows_("DeleteDeadPendingFieldEdits", "DELETE FROM pending_field_edits_dead WHERE dead_id = ?",
                           deadIds);
}
