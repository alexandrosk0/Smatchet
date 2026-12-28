#pragma once
// LocalCacheManagerTestAccess — the one door a test uses to hold or read the cache's connection. It is a friend of
// LocalCacheManager and of its ConnGuard; the single definition lives here so every test TU sees the same type.

#include "LocalCacheManager.h"
#include "../../Source/Core/src/Persistence/LocalCacheManagerInternal.h" // RunTxn_ is a template defined here

struct LocalCacheManagerTestAccess {
    /// Holds the manager's connection guard for the duration of `fn(guard)`.
    template <typename Fn> static void WithGuard(LocalCacheManager& mgr, Fn&& fn) {
        const LocalCacheManager::ConnGuard guard(mgr, "TestHold");
        fn(guard);
    }
    static SQLite::Database& Conn(LocalCacheManager& mgr, const LocalCacheManager::ConnGuard& guard) {
        return mgr.conn(guard);
    }
    /// One integer result of `sql` on the manager's own connection (PRAGMAs, counts).
    static int QueryInt(LocalCacheManager& mgr, const char* sql) {
        int value = 0;
        WithGuard(mgr, [&](const LocalCacheManager::ConnGuard& guard) {
            SQLite::Statement q(mgr.conn(guard), sql);
            if (q.executeStep()) {
                value = q.getColumn(0).getInt();
            }
        });
        return value;
    }
    /// Runs one statement (or script) on the manager's own connection.
    static void Exec(LocalCacheManager& mgr, const char* sql) {
        WithGuard(mgr, [&](const LocalCacheManager::ConnGuard& guard) { mgr.conn(guard).exec(sql); });
    }
    /// Runs the post-rebuild salvage from `quarantinedMain` (and its -wal, which may not exist) into `mgr`.
    static void Salvage(LocalCacheManager& mgr, const std::string& quarantinedMain, const std::string& quarantinedWal,
                        const std::string& reason) {
        smatchet::persistence::OwedQueueSource source;
        source.Token = smatchet::persistence::NewQueueToken();
        source.Main = quarantinedMain;
        source.Wal = quarantinedWal;
        source.Reason = reason;
        WithGuard(mgr, [&](const LocalCacheManager::ConnGuard& guard) { mgr.SettleOneOwedQueue_(guard, source); });
    }
    /// Runs the format-version stamp as the open does, on the manager's own connection.
    static void StampFormatVersion(LocalCacheManager& mgr) {
        WithGuard(mgr, [&](const LocalCacheManager::ConnGuard& guard) { mgr.StampFormatVersion_(guard); });
    }
    /// The classification a write path with its own catch uses: raises the latch for a corruption code only.
    static void NoteIfCorruption(LocalCacheManager& mgr, int code) {
        const SQLite::Exception ex("injected test error", code);
        mgr.NoteIfCorruption_("TestNote", ex);
    }
    /// Runs a write transaction whose body throws a SQLite error with `code`, as a failing statement would.
    static void ThrowFromTxn(LocalCacheManager& mgr, int code) {
        mgr.RunTxn_("TestThrow", [&](const LocalCacheManager::ConnGuard&, SQLite::Database&) -> int {
            throw SQLite::Exception("injected test error", code);
        });
    }
};
