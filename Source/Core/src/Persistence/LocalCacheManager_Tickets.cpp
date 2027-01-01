// LocalCacheManager — the ticket rows: `tickets_v2` writes, reads (single, by id in chunks, the whole namespace)
// and deletes, plus the `ticket_sync_meta` rows saved beside them. Split from LocalCacheManager.cpp as a pure move
// (no logic change) to keep both translation units under the line ceiling; the connection guard, the open, the
// schema, the pragmas, the one-time migrations and the AI chat rows stay in LocalCacheManager.cpp.

#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "Logger.h"
#include "Sync/LazyEnrichmentCarryForwardPure.h"
#include "Sync/RemoteVersionPure.h" // IsIncomingRowStale: SaveTicketsWithSyncMeta never rolls a row back
#include "TimeNowPure.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// `ticket_sync_meta.fields` stores the sorted field ids newline-joined (ids never contain a newline).
std::string JoinFieldList(const std::vector<std::string>& fields) {
    std::string joined;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i != 0) {
            joined += '\n';
        }
        joined += fields[i];
    }
    return joined;
}

std::vector<std::string> SplitFieldList(const std::string& text) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        const std::size_t stop = end == std::string::npos ? text.size() : end;
        if (stop > start) {
            fields.push_back(text.substr(start, stop - start));
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return fields;
}

} // namespace

// Write one ticket's rows using the cached prepared statements. Runs under the connection guard
// AND an enclosing SQLite::Transaction is active (SaveTicket / SaveTickets own the txn). Each
// single-bind statement is reset()+clearBindings() after exec so it can be rebound for the next
// ticket when called in a batch loop (SaveTickets).
void LocalCacheManager::writeTicketRows_(const ConnGuard& guard, const std::string& backendKey,
                                         const CachedTicket& ticket) {
    auto& ticketUpsert =
        stmt(guard, stmt_save_upsert_ticket_, "INSERT OR REPLACE INTO tickets_v2 (backend_key, id) VALUES (?, ?)");
    ticketUpsert.bind(1, backendKey);
    ticketUpsert.bind(2, ticket.id);
    ticketUpsert.exec();
    ticketUpsert.reset();
    ticketUpsert.clearBindings();

    // Keep selected field cache rows in sync with latest snapshot for this ticket.
    auto& deleteFields = stmt(guard, stmt_save_delete_fields_,
                              "DELETE FROM ticket_field_values_v2 WHERE backend_key = ? AND ticket_id = ?");
    deleteFields.bind(1, backendKey);
    deleteFields.bind(2, ticket.id);
    deleteFields.exec();
    deleteFields.reset();
    deleteFields.clearBindings();

    auto& fieldUpsert = stmt(guard, stmt_save_insert_field_,
                             "INSERT OR REPLACE INTO ticket_field_values_v2 (backend_key, ticket_id, field_key, "
                             "field_value) VALUES (?, ?, ?, ?)");
    for (const auto& kv : ticket.fieldValues) {
        fieldUpsert.bind(1, backendKey);
        fieldUpsert.bind(2, ticket.id);
        fieldUpsert.bind(3, kv.first);
        fieldUpsert.bind(4, kv.second);
        fieldUpsert.exec();
        fieldUpsert.reset();
        fieldUpsert.clearBindings();
    }

    // Mirror the rich-value table.
    auto& deleteRich = stmt(guard, stmt_save_delete_rich_,
                            "DELETE FROM ticket_field_rich_values_v2 WHERE backend_key = ? AND ticket_id = ?");
    deleteRich.bind(1, backendKey);
    deleteRich.bind(2, ticket.id);
    deleteRich.exec();
    deleteRich.reset();
    deleteRich.clearBindings();

    auto& richUpsert = stmt(guard, stmt_save_insert_rich_,
                            "INSERT OR REPLACE INTO ticket_field_rich_values_v2 (backend_key, ticket_id, field_key, "
                            "field_value) VALUES (?, ?, ?, ?)");
    for (const auto& kv : ticket.fieldRichValues) {
        if (kv.second.empty())
            continue;
        richUpsert.bind(1, backendKey);
        richUpsert.bind(2, ticket.id);
        richUpsert.bind(3, kv.first);
        richUpsert.bind(4, kv.second);
        richUpsert.exec();
        richUpsert.reset();
        richUpsert.clearBindings();
    }
    markTicketSeen_(guard, backendKey, ticket.id, TimeNowPure::NowUnixSeconds());
}

void LocalCacheManager::SaveTicket(const std::string& backendKey, const CachedTicket& ticket) {
    // The connection guard is taken per attempt inside RunTxn_, so it is not held across a backoff sleep.
    // A plain save rewrites the row without knowing which tracker version it holds, so the stored version no
    // longer vouches for it: drop the meta (the next delta sync refetches the ticket). SaveTicketsWithSyncMeta
    // is the writer that keeps it.
    RunTxn_("SaveTicket", [&](const ConnGuard& guard, SQLite::Database&) {
        writeTicketRows_(guard, backendKey, ticket);
        deleteSyncMeta_(guard, backendKey, ticket.id);
    });
}

// Phase 3(a) of docs/plans/shipped/memory-budget-and-lifetime-hardening.md: persist a whole slice
// of tickets in ONE transaction (the streaming-sync apply loop used to open a separate
// SQLite::Transaction per ticket — up to 20 commits/frame on the UI thread). Reuses the cached
// prepared statements across the batch.
void LocalCacheManager::SaveTickets(const std::string& backendKey, const std::vector<CachedTicket>& tickets) {
    if (tickets.empty()) {
        return;
    }
    RunTxn_("SaveTickets", [&](const ConnGuard& guard, SQLite::Database&) {
        for (const auto& ticket : tickets) {
            writeTicketRows_(guard, backendKey, ticket);
            deleteSyncMeta_(guard, backendKey, ticket.id); // see SaveTicket
        }
    });
}

std::vector<std::pair<std::string, std::string>> LocalCacheManager::readBoardFields_(const ConnGuard& guard,
                                                                                     const std::string& backendKey,
                                                                                     const std::string& ticketId) {
    // Every key that starts with kBoardFieldPrefix ("pv2."): '/' follows '.', so this is a seek on the primary key.
    auto& query = stmt(guard, stmt_get_board_fields_,
                       "SELECT field_key, field_value FROM ticket_field_values_v2 "
                       "WHERE backend_key = ? AND ticket_id = ? AND field_key >= 'pv2.' AND field_key < 'pv2/'");
    query.bind(1, backendKey);
    query.bind(2, ticketId);
    std::vector<std::pair<std::string, std::string>> out;
    while (query.executeStep()) {
        out.emplace_back(query.getColumn(0).getText(), query.getColumn(1).getText()); // NULL reads as ""
    }
    query.reset(); // never leave a read cursor open across the caller's writes
    return out;
}

bool LocalCacheManager::withStoredValues_(const ConnGuard& guard, const std::string& backendKey,
                                          const CachedTicket& incoming, CachedTicket& out) {
    std::vector<std::pair<std::string, std::string>> board;
    if (!smatchet::sync::HasBoardFields(incoming)) { // the board was not read
        board = readBoardFields_(guard, backendKey, incoming.id);
    }
    std::string parent;
    CachedTicket stored;
    if (incoming.ParentNotRead && incoming.fieldValues.count("parent") == 0 &&
        readTicketRows_(guard, backendKey, incoming.id, stored)) {
        parent = stored.GetFieldValue("parent");
    }
    if (board.empty() && parent.empty()) {
        return false;
    }
    out = incoming;
    smatchet::sync::CarryForwardBoardFields(board, out);
    smatchet::sync::CarryForwardParent(parent, out);
    return true;
}

bool LocalCacheManager::readTicketRows_(const ConnGuard& guard, const std::string& backendKey,
                                        const std::string& ticketId, CachedTicket& out) {
    out = CachedTicket{};
    out.id = ticketId;
    auto& exists = stmt(guard, stmt_get_exists_, "SELECT 1 FROM tickets_v2 WHERE backend_key = ? AND id = ? LIMIT 1");
    exists.bind(1, backendKey);
    exists.bind(2, ticketId);
    const bool present = exists.executeStep();
    exists.reset(); // never leave a read cursor open across the caller's writes
    if (!present) {
        return false;
    }
    auto& fieldQuery = stmt(guard, stmt_get_fields_,
                            "SELECT field_key, field_value FROM ticket_field_values_v2 "
                            "WHERE backend_key = ? AND ticket_id = ?");
    fieldQuery.bind(1, backendKey);
    fieldQuery.bind(2, ticketId);
    while (fieldQuery.executeStep()) {
        const std::string fieldKey = fieldQuery.getColumn(0).getText();
        out.fieldValues[fieldKey] =
            fieldQuery.getColumn(1).isNull() ? std::string() : std::string(fieldQuery.getColumn(1).getText());
    }
    auto& richQuery = stmt(guard, stmt_get_rich_,
                           "SELECT field_key, field_value FROM ticket_field_rich_values_v2 "
                           "WHERE backend_key = ? AND ticket_id = ?");
    richQuery.bind(1, backendKey);
    richQuery.bind(2, ticketId);
    while (richQuery.executeStep()) {
        const std::string fieldKey = richQuery.getColumn(0).getText();
        out.fieldRichValues[fieldKey] =
            richQuery.getColumn(1).isNull() ? std::string() : std::string(richQuery.getColumn(1).getText());
    }
    return true;
}

bool LocalCacheManager::TryGetTicket(const std::string& backendKey, const std::string& ticketId, CachedTicket& out) {
    try {
        const ConnGuard guard(*this, "TryGetTicket");
        const lcm_detail::ReadSnapshot snapshot(guard, conn(guard)); // the ticket row and its field rows agree
        return readTicketRows_(guard, backendKey, ticketId, out);
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::TryGetTicket failed ticket=%s err=%s", ticketId.c_str(), ex.what());
        throw;
    }
}

void LocalCacheManager::deleteTicketRows_(const ConnGuard& guard, const std::string& backendKey,
                                          const std::string& ticketId) {
    // The deletes of one ticket, on the cached statements (writeTicketRows_ and deleteSyncMeta_ prepare the
    // same SQL into the same slots); the caller owns the enclosing transaction and holds the connection guard.
    const std::pair<std::unique_ptr<SQLite::Statement>*, const char*> kDeletes[] = {
        {&stmt_save_delete_fields_, "DELETE FROM ticket_field_values_v2 WHERE backend_key = ? AND ticket_id = ?"},
        {&stmt_save_delete_rich_, "DELETE FROM ticket_field_rich_values_v2 WHERE backend_key = ? AND ticket_id = ?"},
        {&stmt_meta_delete_, "DELETE FROM ticket_sync_meta WHERE backend_key = ? AND ticket_id = ?"},
        {&stmt_seen_delete_, "DELETE FROM ticket_last_seen WHERE backend_key = ? AND ticket_id = ?"},
        {&stmt_delete_ticket_, "DELETE FROM tickets_v2 WHERE backend_key = ? AND id = ?"}};
    for (const auto& d : kDeletes) {
        SQLite::Statement& del = stmt(guard, *d.first, d.second);
        del.bind(1, backendKey);
        del.bind(2, ticketId);
        del.exec();
        del.reset();
        del.clearBindings();
    }
}

void LocalCacheManager::DeleteTicket(const std::string& backendKey, const std::string& ticketId) {
    try {
        RunTxn_("DeleteTicket",
                [&](const ConnGuard& guard, SQLite::Database&) { deleteTicketRows_(guard, backendKey, ticketId); });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::DeleteTicket failed ticket=%s err=%s", ticketId.c_str(), ex.what());
        throw;
    }
}

void LocalCacheManager::DeleteTickets(const std::string& backendKey, const std::vector<std::string>& ids) {
    if (ids.empty()) {
        return;
    }
    // One transaction per chunk of kDeleteChunkTickets, so the connection guard (shared with every UI-thread cache
    // call) is released between chunks however large the stale set is. A chunk deletes whole tickets, so an error
    // part-way leaves the earlier chunks deleted and the rest in place, as the per-row delete it replaces did.
    constexpr std::size_t kDeleteChunkTickets = 500;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    try {
        for (std::size_t offset = 0; offset < ids.size(); offset += kDeleteChunkTickets) {
            const std::size_t end = (std::min)(ids.size(), offset + kDeleteChunkTickets);
            RunTxn_("DeleteTickets", [&](const ConnGuard& guard, SQLite::Database&) {
                for (std::size_t i = offset; i < end; ++i) {
                    deleteTicketRows_(guard, backendKey, ids[i]);
                }
            });
        }
        LOG_TRACE("cache.db: DeleteTickets key='%s' ids=%zu chunks=%zu in %lld ms", backendKey.c_str(), ids.size(),
                  (ids.size() + kDeleteChunkTickets - 1) / kDeleteChunkTickets, lcm_detail::MsSince(start));
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::DeleteTickets failed rows=%zu err=%s", ids.size(), ex.what());
        throw;
    }
}

namespace {

/// Ids read per statement: one IN-list of this many placeholders, bound once per chunk. Also the chunk the connection
/// guard is released between (GetTicketsByIds), so a long read never blocks the UI thread's cache calls for long.
constexpr std::size_t kIdsPerChunk = 150;

/// "SELECT <head> ... IN (?,?,...,?)" with exactly kIdsPerChunk placeholders after the backend-key parameter; built
/// once per statement text so the cached prepared statement keeps one SQL string for its whole life.
std::string BuildChunkInListSql(const char* head, const char* tail) {
    std::string sql(head);
    sql += " IN (";
    for (std::size_t i = 0; i < kIdsPerChunk; ++i) {
        sql += (i == 0) ? "?" : ",?";
    }
    sql += ")";
    sql += tail;
    return sql;
}

/// Binds `ids[0..count)` to parameters 2.. and pads the rest by re-binding the last id, so one fixed-size statement
/// serves a short final chunk (a repeated id in an IN-list matches the same rows once).
void BindChunkIds(SQLite::Statement& q, const std::string& backendKey, const std::string* ids, std::size_t count) {
    q.bind(1, backendKey);
    for (std::size_t i = 0; i < kIdsPerChunk; ++i) {
        q.bind(static_cast<int>(i) + 2, ids[i < count ? i : count - 1]);
    }
}

} // namespace

void LocalCacheManager::readTicketRowsChunk_(const ConnGuard& guard, const std::string& backendKey,
                                             const std::string* ids, std::size_t count,
                                             std::vector<CachedTicket>& out) {
    if (count == 0 || count > kIdsPerChunk) {
        throw std::logic_error("LocalCacheManager::readTicketRowsChunk_: chunk size out of range");
    }
    static const std::string kExistsSql =
        BuildChunkInListSql("SELECT id FROM tickets_v2 WHERE backend_key = ? AND id", "");
    static const std::string kFieldsSql = BuildChunkInListSql(
        "SELECT ticket_id, field_key, field_value FROM ticket_field_values_v2 WHERE backend_key = ? AND ticket_id", "");
    static const std::string kRichSql = BuildChunkInListSql(
        "SELECT ticket_id, field_key, field_value FROM ticket_field_rich_values_v2 WHERE backend_key = ? AND "
        "ticket_id",
        "");

    // The rows that exist, found by id; they are emitted below in the caller's order.
    std::unordered_map<std::string, std::size_t> slotOfId;
    slotOfId.reserve(count);
    std::vector<CachedTicket> found;
    found.reserve(count);

    SQLite::Statement& exists = stmt(guard, stmt_get_exists_in_, kExistsSql.c_str());
    BindChunkIds(exists, backendKey, ids, count);
    while (exists.executeStep()) {
        const std::string id = exists.getColumn(0).getText();
        if (slotOfId.emplace(id, found.size()).second) {
            found.emplace_back();
            found.back().id = id;
        }
    }
    exists.reset(); // never leave a read cursor open across the caller's writes
    if (found.empty()) {
        return;
    }

    // NULL values read as "", as in readTicketRows_.
    const auto readValues = [&](std::unique_ptr<SQLite::Statement>& slot, const std::string& sql, bool rich) {
        SQLite::Statement& q = stmt(guard, slot, sql.c_str());
        BindChunkIds(q, backendKey, ids, count);
        while (q.executeStep()) {
            const auto it = slotOfId.find(q.getColumn(0).getText());
            if (it == slotOfId.end()) {
                continue; // a field row whose ticket row is gone (never written by this class)
            }
            const std::string fieldKey = q.getColumn(1).getText();
            std::string value = q.getColumn(2).isNull() ? std::string() : std::string(q.getColumn(2).getText());
            CachedTicket& row = found[it->second];
            (rich ? row.fieldRichValues : row.fieldValues)[fieldKey] = std::move(value);
        }
        q.reset();
    };
    readValues(stmt_get_fields_in_, kFieldsSql, false);
    readValues(stmt_get_rich_in_, kRichSql, true);

    // Emit in the caller's id order (the ids are distinct, so each row moves out once).
    for (std::size_t i = 0; i < count; ++i) {
        const auto it = slotOfId.find(ids[i]);
        if (it != slotOfId.end()) {
            out.push_back(std::move(found[it->second]));
        }
    }
}

std::vector<CachedTicket> LocalCacheManager::GetTicketsByIds(const std::string& backendKey,
                                                             const std::vector<std::string>& ids) {
    std::vector<CachedTicket> rows;
    if (ids.empty()) {
        return rows;
    }
    // Repeated ids are read once, in the order of their first occurrence.
    std::vector<std::string> unique;
    unique.reserve(ids.size());
    {
        std::unordered_set<std::string> seen;
        seen.reserve(ids.size());
        for (const std::string& id : ids) {
            if (seen.insert(id).second) {
                unique.push_back(id);
            }
        }
    }
    rows.reserve(unique.size());
    // Read in chunks and release the connection guard between them: the guard is shared with every UI-thread cache
    // call (the drain's saves, field edits), and a worker reading thousands of rows must not hold it throughout.
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    try {
        for (std::size_t offset = 0; offset < unique.size(); offset += kIdsPerChunk) {
            const std::size_t count = (std::min)(unique.size() - offset, kIdsPerChunk);
            const ConnGuard guard(*this, "GetTicketsByIds");
            const lcm_detail::ReadSnapshot snapshot(guard, conn(guard)); // one snapshot per chunk
            readTicketRowsChunk_(guard, backendKey, unique.data() + offset, count, rows);
        }
        LOG_TRACE("cache.db: GetTicketsByIds key='%s' ids=%zu unique=%zu chunks=%zu found=%zu in %lld ms",
                  backendKey.c_str(), ids.size(), unique.size(), (unique.size() + kIdsPerChunk - 1) / kIdsPerChunk,
                  rows.size(), lcm_detail::MsSince(start));
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::GetTicketsByIds failed rows=%zu err=%s", ids.size(), ex.what());
        throw;
    }
    return rows;
}

bool LocalCacheManager::readSyncMeta_(const ConnGuard& guard, const std::string& backendKey,
                                      const std::string& ticketId, TicketSyncMeta& out) {
    auto& q = stmt(guard, stmt_meta_read_,
                   "SELECT remote_updated, fields, synced_at FROM ticket_sync_meta "
                   "WHERE backend_key = ? AND ticket_id = ?");
    q.bind(1, backendKey);
    q.bind(2, ticketId);
    const bool found = q.executeStep();
    if (found) {
        out.RemoteUpdated = q.getColumn(0).getText();
        out.Fields = SplitFieldList(q.getColumn(1).getText());
        out.SyncedAtEpochSec = q.getColumn(2).getInt64();
    }
    q.reset();
    return found;
}

void LocalCacheManager::writeSyncMeta_(const ConnGuard& guard, const std::string& backendKey,
                                       const std::string& ticketId, const TicketSyncMeta& meta) {
    auto& up = stmt(guard, stmt_meta_write_,
                    "INSERT OR REPLACE INTO ticket_sync_meta (backend_key, ticket_id, "
                    "remote_updated, fields, synced_at) VALUES (?, ?, ?, ?, ?)");
    up.bind(1, backendKey);
    up.bind(2, ticketId);
    up.bind(3, meta.RemoteUpdated);
    up.bind(4, JoinFieldList(meta.Fields));
    up.bind(5, static_cast<std::int64_t>(meta.SyncedAtEpochSec));
    up.exec();
    up.reset();
    up.clearBindings();
}

void LocalCacheManager::deleteSyncMeta_(const ConnGuard& guard, const std::string& backendKey,
                                        const std::string& ticketId) {
    auto& del = stmt(guard, stmt_meta_delete_, "DELETE FROM ticket_sync_meta WHERE backend_key = ? AND ticket_id = ?");
    del.bind(1, backendKey);
    del.bind(2, ticketId);
    del.exec();
    del.reset();
    del.clearBindings();
}

void LocalCacheManager::ForgetTicketVersion(const std::string& backendKey, const std::string& ticketId) {
    RunTxn_("ForgetTicketVersion",
            [&](const ConnGuard& guard, SQLite::Database&) { deleteSyncMeta_(guard, backendKey, ticketId); });
}

std::unordered_map<std::string, TicketSyncMeta> LocalCacheManager::GetTicketSyncMeta(const std::string& backendKey) {
    try {
        const ConnGuard guard(*this, "GetTicketSyncMeta");
        SQLite::Database& db = conn(guard);
        std::unordered_map<std::string, TicketSyncMeta> out;
        SQLite::Statement q(db, "SELECT ticket_id, remote_updated, fields, synced_at FROM ticket_sync_meta "
                                "WHERE backend_key = ?");
        q.bind(1, backendKey);
        while (q.executeStep()) {
            TicketSyncMeta meta;
            meta.RemoteUpdated = q.getColumn(1).getText();
            meta.Fields = SplitFieldList(q.getColumn(2).getText());
            meta.SyncedAtEpochSec = q.getColumn(3).getInt64();
            out[q.getColumn(0).getText()] = std::move(meta);
        }
        return out;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::GetTicketSyncMeta failed err=%s", ex.what());
        throw;
    }
}

void LocalCacheManager::SaveTicketsWithSyncMeta(const std::string& backendKey, const std::vector<CachedTicket>& tickets,
                                                const std::vector<TicketSyncMeta>& metas, bool overwriteOlder) {
    if (tickets.empty()) {
        return;
    }
    const std::int64_t nowMs = TimeNowPure::NowUnixMs();
    RunTxn_("SaveTicketsWithSyncMeta", [&](const ConnGuard& guard, SQLite::Database&) {
        for (std::size_t i = 0; i < tickets.size(); ++i) {
            // Here and not only in the callers, because a row may be in the cache alone.
            CachedTicket carried;
            const CachedTicket& ticket =
                withStoredValues_(guard, backendKey, tickets[i], carried) ? carried : tickets[i];
            TicketSyncMeta meta = i < metas.size() ? metas[i] : TicketSyncMeta();
            if (meta.RemoteUpdated.empty()) {
                writeTicketRows_(guard, backendKey, ticket); // unknown version: no meta, and drop a stale one
                deleteSyncMeta_(guard, backendKey, ticket.id);
                continue;
            }
            TicketSyncMeta existingMeta;
            CachedTicket existingRow;
            const bool hadMeta = readSyncMeta_(guard, backendKey, ticket.id, existingMeta);
            if (hadMeta && !overwriteOlder &&
                smatchet::sync::IsIncomingRowStale(meta.RemoteUpdated, existingMeta.RemoteUpdated, nowMs)) {
                // Provably older than the stored row (a late or reordered save): never roll it back.
                LOG_DEBUG("LocalCacheManager::SaveTicketsWithSyncMeta skipped stale row id=%s incoming=%s stored=%s",
                          ticket.id.c_str(), meta.RemoteUpdated.c_str(), existingMeta.RemoteUpdated.c_str());
                continue;
            }
            if (hadMeta && smatchet::sync::IsSameVersion(existingMeta, meta) &&
                readTicketRows_(guard, backendKey, ticket.id, existingRow)) {
                // Same tracker version fetched with other columns: keep both sets of values.
                writeTicketRows_(guard, backendKey, smatchet::sync::MergeSameVersionRow(existingRow, ticket));
                meta.Fields = smatchet::sync::UnionFields(existingMeta.Fields, meta.Fields);
            } else {
                writeTicketRows_(guard, backendKey, ticket);
            }
            writeSyncMeta_(guard, backendKey, ticket.id, meta);
        }
    });
}

void LocalCacheManager::SaveTicketKeepingSyncMeta(const std::string& backendKey, const CachedTicket& ticket,
                                                  bool keepOtherVersion) {
    RunTxn_("SaveTicketKeepingSyncMeta", [&](const ConnGuard& guard, SQLite::Database&) {
        TicketSyncMeta storedMeta;
        if (!readSyncMeta_(guard, backendKey, ticket.id, storedMeta)) {
            writeTicketRows_(guard, backendKey, ticket);
            return;
        }
        TicketSyncMeta savedMeta;
        savedMeta.RemoteUpdated = ticket.GetFieldValueRef("updated");
        const bool sameVersion = smatchet::sync::IsSameVersion(storedMeta, savedMeta);
        if (!sameVersion && keepOtherVersion) {
            return;
        }
        CachedTicket storedRow;
        if (sameVersion && readTicketRows_(guard, backendKey, ticket.id, storedRow)) {
            // The caller's copy holds one pane's columns; the meta vouches for every pane's.
            writeTicketRows_(guard, backendKey, smatchet::sync::MergeEditedRow(storedRow, ticket));
            return;
        }
        // Another tracker version: the meta would vouch for a row it does not describe, so the next sync refetches.
        writeTicketRows_(guard, backendKey, ticket);
        deleteSyncMeta_(guard, backendKey, ticket.id);
    });
}

std::vector<CachedTicket> LocalCacheManager::GetAllTickets(const std::string& backendKey) {
    try {
        const ConnGuard guard(*this, "GetAllTickets");
        SQLite::Database& db = conn(guard);
        const lcm_detail::ReadSnapshot snapshot(guard, db); // the id list and both field queries agree
        std::vector<CachedTicket> results;
        SQLite::Statement query(db, "SELECT id FROM tickets_v2 WHERE backend_key = ?");
        query.bind(1, backendKey);
        while (query.executeStep()) {
            CachedTicket ticket;
            ticket.id = query.getColumn(0).getText();
            results.push_back(ticket);
        }

        std::unordered_map<std::string, size_t> indexById;
        for (size_t i = 0; i < results.size(); ++i) {
            indexById[results[i].id] = i;
        }

        size_t orphanRows = 0;
        SQLite::Statement fieldQuery(
            db, "SELECT ticket_id, field_key, field_value FROM ticket_field_values_v2 WHERE backend_key = ?");
        fieldQuery.bind(1, backendKey);
        while (fieldQuery.executeStep()) {
            const std::string ticketId = fieldQuery.getColumn(0).getText();
            const auto it = indexById.find(ticketId);
            if (it == indexById.end()) {
                ++orphanRows;
                continue;
            }

            const std::string fieldKey = fieldQuery.getColumn(1).getText();
            const std::string fieldValue =
                fieldQuery.getColumn(2).isNull() ? std::string() : std::string(fieldQuery.getColumn(2).getText());
            results[it->second].fieldValues[fieldKey] = fieldValue;
        }
        if (orphanRows > 0) {
            LOG_WARN("LocalCacheManager::GetAllTickets ignored orphan field rows=%zu", orphanRows);
        }

        SQLite::Statement richQuery(
            db, "SELECT ticket_id, field_key, field_value FROM ticket_field_rich_values_v2 WHERE backend_key = ?");
        richQuery.bind(1, backendKey);
        while (richQuery.executeStep()) {
            const std::string ticketId = richQuery.getColumn(0).getText();
            const auto it = indexById.find(ticketId);
            if (it == indexById.end())
                continue;
            const std::string fieldKey = richQuery.getColumn(1).getText();
            const std::string fieldValue =
                richQuery.getColumn(2).isNull() ? std::string() : std::string(richQuery.getColumn(2).getText());
            results[it->second].fieldRichValues[fieldKey] = fieldValue;
        }
        return results;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::GetAllTickets failed err=%s", ex.what());
        throw;
    }
}

std::vector<std::string> LocalCacheManager::GetAllTicketIds(const std::string& backendKey) {
    try {
        const ConnGuard guard(*this, "GetAllTicketIds");
        SQLite::Database& db = conn(guard);
        std::vector<std::string> results;
        SQLite::Statement query(db, "SELECT id FROM tickets_v2 WHERE backend_key = ?");
        query.bind(1, backendKey);
        while (query.executeStep()) {
            results.push_back(query.getColumn(0).getText());
        }
        return results;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::GetAllTicketIds failed err=%s", ex.what());
        throw;
    }
}
