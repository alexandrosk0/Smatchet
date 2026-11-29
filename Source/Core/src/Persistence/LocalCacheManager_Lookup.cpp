#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "Logger.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdint>
#include <ctime>
#include <exception>
#include <map>
#include <string>
#include <utility>
#include <vector>

// LocalCacheManager's ILookupCache half (Quality Pillar 6): persisted read-side lookups such as the
// workflow remembered from earlier online use. Additive table; an older cache file gains it on open.
// Every method holds the connection guard (connMutex_) for its whole operation and uses its own local
// SQLite::Statement.

void LocalCacheManager::InitLookupCacheSchema_(const ConnGuard& guard) {
    SQLite::Database& db = conn(guard);
    db.exec("CREATE TABLE IF NOT EXISTS lookup_cache ("
            "backend_key TEXT NOT NULL, kind TEXT NOT NULL, cache_key TEXT NOT NULL, "
            "payload_json TEXT NOT NULL, schema_version INTEGER NOT NULL DEFAULT 1, "
            "updated_at INTEGER NOT NULL, PRIMARY KEY (backend_key, kind, cache_key))");
}

bool LocalCacheManager::UpsertLookup(const std::string& backendKey, const std::string& kind,
                                     const std::string& cacheKey, const std::string& payloadJson) {
    try {
        const ConnGuard guard(*this, "UpsertLookup");
        SQLite::Database& db = conn(guard);
        const std::int64_t nowSec = std::time(nullptr);
        SQLite::Statement stmt(db, "INSERT OR REPLACE INTO lookup_cache (backend_key, kind, cache_key, "
                                   "payload_json, schema_version, updated_at) VALUES (?, ?, ?, ?, 1, ?)");
        stmt.bind(1, backendKey);
        stmt.bind(2, kind);
        stmt.bind(3, cacheKey);
        stmt.bind(4, payloadJson);
        stmt.bind(5, nowSec);
        stmt.exec();
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager::UpsertLookup failed: %s", ex.what());
        return false;
    }
}

bool LocalCacheManager::TryGetLookup(const std::string& backendKey, const std::string& kind,
                                     const std::string& cacheKey, LookupCacheRow& out) {
    try {
        const ConnGuard guard(*this, "TryGetLookup");
        SQLite::Database& db = conn(guard);
        SQLite::Statement stmt(db, "SELECT cache_key, payload_json, updated_at FROM lookup_cache "
                                   "WHERE backend_key = ? AND kind = ? AND cache_key = ?");
        stmt.bind(1, backendKey);
        stmt.bind(2, kind);
        stmt.bind(3, cacheKey);
        if (stmt.executeStep()) {
            out.CacheKey = stmt.getColumn(0).getText();
            out.PayloadJson = stmt.getColumn(1).getText();
            out.UpdatedAtEpochSec = stmt.getColumn(2).getInt64();
            return true;
        }
        return false;
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager::TryGetLookup failed: %s", ex.what());
        return false;
    }
}

std::vector<LookupCacheRow> LocalCacheManager::LoadLookups(const std::string& backendKey, const std::string& kind) {
    std::vector<LookupCacheRow> result;
    try {
        const ConnGuard guard(*this, "LoadLookups");
        SQLite::Database& db = conn(guard);
        SQLite::Statement stmt(db, "SELECT cache_key, payload_json, updated_at FROM lookup_cache "
                                   "WHERE backend_key = ? AND kind = ?");
        stmt.bind(1, backendKey);
        stmt.bind(2, kind);
        while (stmt.executeStep()) {
            LookupCacheRow row;
            row.CacheKey = stmt.getColumn(0).getText();
            row.PayloadJson = stmt.getColumn(1).getText();
            row.UpdatedAtEpochSec = stmt.getColumn(2).getInt64();
            result.push_back(std::move(row));
        }
    } catch (const std::exception& ex) {
        // Never hand back a partial list as if it were complete: the caller would record the load as
        // done and never retry. Rethrow so it can un-latch and retry (ILookupCache contract).
        LOG_WARN("LocalCacheManager::LoadLookups failed: %s", ex.what());
        throw;
    }
    return result;
}

bool LocalCacheManager::DeleteLookup(const std::string& backendKey, const std::string& kind,
                                     const std::string& cacheKey) {
    // SMATCHET_DEVIATION(rule=duplication; reason=single-statement autocommit writers share the guard-bind-exec shape with the queue deleters; owner=orchestrator; revisit=sq-write-helper)
    try {
        const ConnGuard guard(*this, "DeleteLookup");
        SQLite::Database& db = conn(guard);
        SQLite::Statement stmt(db, "DELETE FROM lookup_cache WHERE backend_key = ? AND kind = ? AND cache_key = ?");
        stmt.bind(1, backendKey);
        stmt.bind(2, kind);
        stmt.bind(3, cacheKey);
        stmt.exec();
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager::DeleteLookup failed: %s", ex.what());
        return false;
    }
}

bool LocalCacheManager::ReplaceLookupRowsForCacheKey(const std::string& kind, const std::string& cacheKey,
                                                     const std::map<std::string, std::string>& payloadByBackendKey) {
    try {
        const std::int64_t nowSec = std::time(nullptr);
        RunTxn_("ReplaceLookupRowsForCacheKey", [&](const ConnGuard&, SQLite::Database& db) {
            SQLite::Statement del(db, "DELETE FROM lookup_cache WHERE kind = ? AND cache_key = ?");
            del.bind(1, kind);
            del.bind(2, cacheKey);
            del.exec();
            if (payloadByBackendKey.empty()) {
                return;
            }
            SQLite::Statement ins(db, "INSERT INTO lookup_cache (backend_key, kind, cache_key, payload_json, "
                                      "schema_version, updated_at) VALUES (?, ?, ?, ?, 1, ?)");
            for (std::map<std::string, std::string>::const_iterator it = payloadByBackendKey.begin();
                 it != payloadByBackendKey.end(); ++it) {
                ins.bind(1, it->first);
                ins.bind(2, kind);
                ins.bind(3, cacheKey);
                ins.bind(4, it->second);
                ins.bind(5, nowSec);
                ins.exec();
                ins.reset();
                ins.clearBindings();
            }
        });
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager::ReplaceLookupRowsForCacheKey failed kind=%s: %s", kind.c_str(), ex.what());
        return false;
    }
}

std::vector<LocalCacheManager::BackendLookupRow> LocalCacheManager::LoadLookupsAllBackends(const std::string& kind) {
    std::vector<BackendLookupRow> result;
    try {
        const ConnGuard guard(*this, "LoadLookupsAllBackends");
        SQLite::Database& db = conn(guard);
        SQLite::Statement stmt(db, "SELECT backend_key, cache_key, payload_json, updated_at FROM lookup_cache "
                                   "WHERE kind = ? ORDER BY backend_key, cache_key");
        stmt.bind(1, kind);
        // SMATCHET_DEVIATION(rule=duplication; reason=guarded SELECT-and-map readers share the guard-step-push-rethrow shape with the queue loaders; owner=orchestrator; revisit=sq-write-helper)
        while (stmt.executeStep()) {
            BackendLookupRow row;
            row.BackendKey = stmt.getColumn(0).getText();
            row.CacheKey = stmt.getColumn(1).getText();
            row.PayloadJson = stmt.getColumn(2).getText();
            row.UpdatedAtEpochSec = stmt.getColumn(3).getInt64();
            result.push_back(std::move(row));
        }
    } catch (const std::exception& ex) {
        // As LoadLookups: a partial list would read as complete, so the caller gets the failure instead.
        LOG_WARN("LocalCacheManager::LoadLookupsAllBackends failed kind=%s: %s", kind.c_str(), ex.what());
        throw;
    }
    return result;
}
