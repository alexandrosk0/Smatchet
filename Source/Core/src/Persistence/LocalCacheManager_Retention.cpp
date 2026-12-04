// LocalCacheManager's retention of unused cache namespaces: what the sweep may read about a backend key, and the
// chunked, queue-safe purge of one. Worker threads only. See Persistence/AGENTS.md ("Cache namespaces age out").
//
// A namespace is one backend key's rows in the cache tables. The queue tables (pending_*, *_dead) and left_view_history
// are not cache and appear nowhere in a DELETE below: the only statements that name a queue table are the EXISTS
// probes that keep a namespace alive.

#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "Logger.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

// The tables a namespace is discovered in (each leads its primary key with backend_key, so the skip-scan is an index
// seek per distinct key). Fixed literals: they are concatenated into SQL.
const char* const kNamespaceTables[] = {"tickets_v2",       "ticket_field_values_v2", "ticket_field_rich_values_v2",
                                        "ticket_sync_meta", "lookup_cache",           "cache_namespace_seen"};
// The residue a purge removes once a namespace has no ticket row left (orphans, meta, saved lookups).
const char* const kResidueTables[] = {"ticket_field_values_v2", "ticket_field_rich_values_v2", "ticket_sync_meta",
                                      "lookup_cache"};

/// The smallest backend key in `table` greater than `after` (false when there is none). One index seek.
bool NextBackendKeyAfter(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db, const char* table,
                         const std::string& after, std::string& out) {
    SQLite::Statement q(db, std::string("SELECT backend_key FROM ") + table +
                                " WHERE backend_key > ? ORDER BY backend_key LIMIT 1");
    q.bind(1, after);
    if (!q.executeStep()) {
        return false;
    }
    out = q.getColumn(0).getText();
    return true;
}

/// True when a live queue table holds a row for `key`: its offline writes have not been sent, so the namespace stays.
bool HasQueuedRows(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db, const std::string& key) {
    SQLite::Statement q(db, "SELECT EXISTS(SELECT 1 FROM pending_creates WHERE backend_key = ?1) "
                            "OR EXISTS(SELECT 1 FROM pending_field_edits WHERE backend_key = ?1) "
                            "OR EXISTS(SELECT 1 FROM pending_actions WHERE backend_key = ?1)");
    q.bind(1, key);
    return q.executeStep() && q.getColumn(0).getInt() != 0;
}

struct ChunkOutcome {
    std::size_t Tickets = 0;
    std::size_t Other = 0;
    bool Queued = false;
    bool Done = false;
};

} // namespace

std::vector<smatchet::persistence::CacheNamespaceStat> LocalCacheManager::LoadCacheNamespaceStats() {
    try {
        const ConnGuard guard(*this, "LoadCacheNamespaceStats");
        SQLite::Database& db = conn(guard);
        std::map<std::string, smatchet::persistence::CacheNamespaceStat> byKey;
        for (const char* table : kNamespaceTables) {
            std::string key;
            std::string after;
            while (NextBackendKeyAfter(guard, db, table, after, key)) {
                after = key;
                smatchet::persistence::CacheNamespaceStat& stat = byKey[key];
                stat.BackendKey = key;
            }
        }
        SQLite::Statement seen(db, "SELECT backend_key, last_seen_at FROM cache_namespace_seen");
        while (seen.executeStep()) {
            smatchet::persistence::CacheNamespaceStat& stat = byKey[seen.getColumn(0).getString()];
            stat.BackendKey = seen.getColumn(0).getString();
            stat.Seen = true;
            stat.LastSeenAtSec = seen.getColumn(1).getInt64();
        }
        std::vector<smatchet::persistence::CacheNamespaceStat> out;
        out.reserve(byKey.size());
        for (std::map<std::string, smatchet::persistence::CacheNamespaceStat>::iterator it = byKey.begin();
             it != byKey.end(); ++it) {
            it->second.HasQueuedRows = HasQueuedRows(guard, db, it->first);
            out.push_back(std::move(it->second));
        }
        return out;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::LoadCacheNamespaceStats failed err=%s", ex.what());
        throw;
    }
}

void LocalCacheManager::StampCacheNamespacesSeen(const std::vector<std::string>& keys, std::int64_t nowSec) {
    if (keys.empty()) {
        return;
    }
    try {
        RunTxn_("StampCacheNamespacesSeen", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement up(db, "INSERT OR REPLACE INTO cache_namespace_seen (backend_key, last_seen_at) "
                                     "VALUES (?, ?)");
            for (const std::string& key : keys) {
                if (key.empty()) {
                    continue;
                }
                up.bind(1, key);
                up.bind(2, nowSec);
                up.exec();
                up.reset();
                up.clearBindings();
            }
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::StampCacheNamespacesSeen failed keys=%zu err=%s", keys.size(), ex.what());
        throw;
    }
}

LocalCacheManager::CachePurgeResult
LocalCacheManager::PurgeCacheNamespace(const std::string& key, std::size_t chunkRows,
                                       const std::function<bool()>& shouldStop,
                                       const std::function<bool(const std::string&)>& isKeyLive) {
    CachePurgeResult result;
    if (key.empty() || chunkRows == 0) {
        result.Stopped = CachePurgeStop::Requested; // nothing is ever purged under the empty key
        return result;
    }
    try {
        for (;;) {
            // Asked outside the connection guard: the callbacks take AppController locks, which are never held
            // together with it.
            if (shouldStop && shouldStop()) {
                LOG_TRACE("cache.retention: purge of '%s' stopped: stop requested (%zu tickets deleted so far)",
                          key.c_str(), result.TicketsDeleted);
                result.Stopped = CachePurgeStop::Requested;
                return result;
            }
            if (isKeyLive && isKeyLive(key)) {
                LOG_TRACE("cache.retention: purge of '%s' stopped: a pane uses the key again", key.c_str());
                result.Stopped = CachePurgeStop::KeyLive;
                return result;
            }
            const ChunkOutcome chunk =
                RunTxn_("PurgeCacheNamespace", [&](const ConnGuard& guard, SQLite::Database& db) -> ChunkOutcome {
                    ChunkOutcome out;
                    // Re-checked in the transaction that deletes: an offline write queued since the sweep decided
                    // keeps the namespace.
                    if (HasQueuedRows(guard, db, key)) {
                        out.Queued = true;
                        return out;
                    }
                    std::vector<std::string> ids;
                    {
                        SQLite::Statement pick(db,
                                               "SELECT id FROM tickets_v2 WHERE backend_key = ? ORDER BY id LIMIT ?");
                        pick.bind(1, key);
                        pick.bind(2, static_cast<std::int64_t>(chunkRows));
                        while (pick.executeStep()) {
                            ids.push_back(pick.getColumn(0).getString());
                        }
                    }
                    for (const std::string& id : ids) {
                        deleteTicketRows_(guard, key, id); // the ticket, its field and rich values and its meta
                    }
                    out.Tickets = ids.size();
                    if (!ids.empty()) {
                        return out;
                    }
                    // No ticket row is left: sweep the residue, one table and one chunk at a time.
                    for (const char* table : kResidueTables) {
                        SQLite::Statement del(db, std::string("DELETE FROM ") + table +
                                                      " WHERE rowid IN (SELECT rowid FROM " + table +
                                                      " WHERE backend_key = ? LIMIT ?)");
                        del.bind(1, key);
                        del.bind(2, static_cast<std::int64_t>(chunkRows));
                        const int removed = del.exec();
                        if (removed > 0) {
                            out.Other = static_cast<std::size_t>(removed);
                            return out;
                        }
                    }
                    SQLite::Statement forget(db, "DELETE FROM cache_namespace_seen WHERE backend_key = ?");
                    forget.bind(1, key);
                    forget.exec();
                    out.Done = true;
                    return out;
                });
            result.TicketsDeleted += chunk.Tickets;
            result.OtherRowsDeleted += chunk.Other;
            LOG_TRACE("cache.retention: purge chunk of '%s': tickets=%zu other=%zu queued=%d done=%d", key.c_str(),
                      chunk.Tickets, chunk.Other, chunk.Queued ? 1 : 0, chunk.Done ? 1 : 0);
            if (chunk.Queued) {
                result.Stopped = CachePurgeStop::QueuedRows;
                return result;
            }
            if (chunk.Done) {
                return result;
            }
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::PurgeCacheNamespace failed key=%s err=%s", key.c_str(), ex.what());
        throw;
    }
}

bool LocalCacheManager::TryGetCacheMetaValue(const std::string& key, std::string& out) {
    try {
        const ConnGuard guard(*this, "TryGetCacheMetaValue");
        SQLite::Statement q(conn(guard), "SELECT value FROM cache_meta WHERE key = ?");
        q.bind(1, key);
        if (!q.executeStep()) {
            return false;
        }
        out = q.getColumn(0).getString();
        return true;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::TryGetCacheMetaValue failed key=%s err=%s", key.c_str(), ex.what());
        throw;
    }
}

void LocalCacheManager::SetCacheMetaValue(const std::string& key, const std::string& value) {
    try {
        RunTxn_("SetCacheMetaValue", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement up(db, "INSERT OR REPLACE INTO cache_meta (key, value) VALUES (?, ?)");
            up.bind(1, key);
            up.bind(2, value);
            up.exec();
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager::SetCacheMetaValue failed key=%s err=%s", key.c_str(), ex.what());
        throw;
    }
}

std::size_t LocalCacheManager::IncrementalVacuumStep(const std::function<bool()>& shouldStop) {
    constexpr int kPagesPerStep = 256;
    std::size_t freed = 0;
    try {
        for (;;) {
            if (shouldStop && shouldStop()) {
                return freed;
            }
            const ConnGuard guard(*this, "IncrementalVacuumStep");
            SQLite::Database& db = conn(guard);
            // 2 = incremental. Any other mode (none, full) has nothing to give back in steps.
            const int vacuumMode = db.execAndGet("PRAGMA auto_vacuum").getInt();
            if (vacuumMode != 2) {
                LOG_TRACE("cache.retention: vacuum skipped: auto_vacuum=%d (not incremental)", vacuumMode);
                return freed;
            }
            const int before = db.execAndGet("PRAGMA freelist_count").getInt();
            if (before <= 0) {
                LOG_TRACE("cache.retention: vacuum done: no free pages left (%zu freed)", freed);
                return freed;
            }
            db.exec("PRAGMA incremental_vacuum(" + std::to_string(kPagesPerStep) + ")");
            const int after = db.execAndGet("PRAGMA freelist_count").getInt();
            LOG_TRACE("cache.retention: vacuum step: free pages %d -> %d", before, after);
            if (after >= before) {
                return freed; // no progress (a reader holds the pages): try again at the next sweep
            }
            freed += static_cast<std::size_t>(before - after);
        }
    } catch (const SQLite::Exception& ex) {
        NoteIfCorruption_("IncrementalVacuumStep", ex); // a vacuum that finds damage offers the repair like any write
        LOG_WARN("LocalCacheManager::IncrementalVacuumStep stopped: %s", ex.what());
        return freed;
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager::IncrementalVacuumStep stopped: %s", ex.what());
        return freed;
    }
}
