#pragma once

// LocalCacheManagerInternal — private to the LocalCacheManager*.cpp translation units: the one write-transaction
// runner (`RunTxn_`, and `RunDurableTxn_` for the offline queue) and the schema helpers that take the connection
// witness. Not installed, not for callers.

#include "Logger.h"
#include "Persistence/LocalCacheManager.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/SqliteOpenRecoveryPure.h"
#include "UiThreadAffinity.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread> // sleep_for: bounded backoff between transaction attempts
#include <type_traits>
#include <utility>

/// A working copy ready to be read, and what is known about earlier copies of its rows.
struct LocalCacheManager::WorkingQueues {
    std::unique_ptr<SQLite::Database> Db;                         ///< null: nothing in it can be read
    std::unique_ptr<smatchet::persistence::StatementLimit> Limit; ///< goes before Db
    const std::atomic<bool>* Abort = nullptr;
    std::vector<smatchet::persistence::QueueCopyRecord> Recorded;
    std::vector<smatchet::persistence::QueueCopyRecord> Copies; ///< without those that were never made
};

namespace lcm_detail {

/// Oldest SQLite the cache runs on (`INSERT ... RETURNING`, see StepReturningId). Checked against the library the
/// process loaded when a file is opened, and against the one we build with right here.
constexpr int kMinSqliteVersionNumber = 3035000;
static_assert(SQLITE_VERSION_NUMBER >= kMinSqliteVersionNumber, "LocalCacheManager needs SQLite 3.35 or newer");

/// Total wall-clock budget for retrying one write transaction on a transient BUSY/LOCKED (issue #2045). The attempt
/// count alone bounds nothing a user can feel: each attempt may sit for the whole armed busy_timeout (5 s) before
/// SQLite hands back BUSY.
constexpr long long kWriteRetryBudgetMs = 500;

/// The interruptible open's busy handler state (OpenOptions::Abort).
struct OpenBusyState {
    const std::atomic<bool>* Abort = nullptr;
    std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
    bool AbortRequested() const { return Abort != nullptr && Abort->load(std::memory_order_acquire); }
};

/// When `dbPath` is still empty and a WAL is beside it: the WAL belongs to a database that was (or is just being) moved
/// aside, so it is moved too. Throws when that cannot be done, because SQLite would delete it. The caller holds a lock
/// on `dbPath`; without one the WAL could be one that another process has just made.
void FinishInterruptedQuarantine(const std::string& dbPath);

/// Before every open of the cache file for writing: refuses one with a journal this app cannot have written, and
/// creates a missing file readable for its user only.
void PrepareDatabaseFile(const std::string& dbPath);

/// Opens the cache file and makes sure that `dbPath` still names the file that was opened: another process can move a
/// damaged one aside at any moment until this one holds a lock, and SQLite would then pair the old file with the WAL of
/// the new one. A connection in WAL mode keeps the shared lock, so nobody moves the file from here on; a file that is
/// not in WAL mode yet is without it between the first statements of the open. `ownFile`: see
/// OpenOptions::RebuildCorruptFile. `beforeLock` is a test seam. Waits up to 25 s for a file in exclusive use, then
/// throws SQLITE_BUSY.
SQLite::Database OpenDatabaseFile(const std::string& dbPath, bool ownFile, const std::atomic<bool>* abort,
                                  const std::function<void()>& beforeLock);

/// Milliseconds since `start` on the steady clock, for the `cache.db:` / `cache.retention:` trace lines.
inline long long MsSince(std::chrono::steady_clock::time_point start) {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

/// Holds a transaction body's result across attempts. A void body has nothing to hold.
template <typename R> struct TxnSlot {
    R value = R();
    template <typename Fn> void Run(Fn&& fn) { value = fn(); }
    R Take() { return std::move(value); }
};
template <> struct TxnSlot<void> {
    template <typename Fn> void Run(Fn&& fn) { fn(); }
    void Take() {}
};

/// Runs an `INSERT ... RETURNING id` and returns the id. The id comes from the statement itself, so a second
/// connection's insert can never be reported as this one's, and the statement is stepped to DONE so a failing
/// autocommit COMMIT (a deferred foreign-key violation, a full disk) throws here instead of leaving the caller with the
/// id of a row that is not there.
inline std::int64_t StepReturningId(SQLite::Statement& insert) {
    if (!insert.executeStep()) {
        throw std::runtime_error("INSERT ... RETURNING produced no row");
    }
    const std::int64_t id = insert.getColumn(0).getInt64();
    if (insert.executeStep()) {
        throw std::runtime_error("INSERT ... RETURNING produced more than one row");
    }
    return id;
}

/// True if `table` has column `col` (identifier names only; must be fixed literals at call sites). The guard proves
/// the caller holds the connection.
inline bool SqliteTableHasColumn(const LocalCacheManager::ConnGuard& /*guard*/, const SQLite::Database& db,
                                 const char* table, const char* col) {
    const std::string sql = std::string("PRAGMA table_info(") + table + ")";
    SQLite::Statement q(db, sql);
    while (q.executeStep()) {
        if (std::strcmp(q.getColumn(1).getText(), col) == 0) {
            return true;
        }
    }
    return false;
}

/// Additive column migration that is safe under concurrent schema-init from a second connection.
/// The `table_info` guard is the fast path: an already-migrated cache runs no ALTER and throws no exception. The
/// catch closes the check-then-act TOCTOU window: two initializers opening the same on-disk cache can both read the
/// column as absent, and the loser's ALTER then fails with "duplicate column name". That specific race is idempotent
/// (the column the loser wanted now exists), so it is swallowed; every other failure propagates untouched.
/// `col`/`columnDef` are fixed literals at all call sites (no user input reaches the SQL).
inline void AddColumnIfMissing(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, const char* table,
                               const char* col, const char* columnDef) {
    if (SqliteTableHasColumn(guard, db, table, col)) {
        return;
    }
    const std::string sql = std::string("ALTER TABLE ") + table + " ADD COLUMN " + col + " " + columnDef;
    try {
        db.exec(sql);
    } catch (const SQLite::Exception& ex) {
        if (smatchet::IsDuplicateColumnRace(ex.getErrorCode(), ex.what())) {
            LOG_WARN("LocalCacheManager: concurrent schema-init added %s.%s first (%s); continuing", table, col,
                     ex.what());
            return;
        }
        throw;
    }
}

/// One deferred read transaction around a multi-statement read: every statement sees the same snapshot, so a second
/// process committing a ticket's rows between two of them cannot hand the caller half of the old ticket and half of the
/// new one. Takes no lock (a deferred BEGIN) and never writes; it rolls back when it goes out of scope. The guard
/// proves the caller holds the connection. Never create one inside a write transaction (BEGIN does not nest), and
/// never inside `readTicketRows_`, which write paths call from inside theirs.
class ReadSnapshot {
  public:
    ReadSnapshot(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db) : txn_(db) {}
    ReadSnapshot(const ReadSnapshot&) = delete;
    ReadSnapshot& operator=(const ReadSnapshot&) = delete;

  private:
    SQLite::Transaction txn_;
};

} // namespace lcm_detail

/// Runs `body(guard, db)` inside one transaction on the shared connection and returns its value (or nothing for a
/// void body), retrying the whole attempt on a transient BUSY/LOCKED with the same bounded backoff the constructor
/// uses for schema-init (Slice-G Phase 3 / G2): a SECOND process writing the shared file can surface a BUSY that
/// busy_timeout does NOT absorb (a WAL snapshot or write-lock conflict is returned immediately). On a transient code
/// the SQLite::Transaction destructor rolls the attempt back before the next one begins. Non-transient errors and an
/// exhausted budget propagate unchanged (never-crash under contention, Quality Pillar 3).
///
/// The connection guard is taken PER ATTEMPT around the whole BEGIN…COMMIT and released on unwind BEFORE the backoff
/// sleep, so a retrying writer never holds the lock while sleeping. Because a body can run more than once it must be
/// replay-safe: it returns its outputs (never writes through a captured reference) and does no non-SQLite side
/// effect; log and publish after the call returns.
template <typename Body>
auto LocalCacheManager::RunTxnWith_(bool durable, const char* op, Body&& body)
    -> decltype(body(std::declval<const ConnGuard&>(), std::declval<SQLite::Database&>())) {
    using Result = decltype(body(std::declval<const ConnGuard&>(), std::declval<SQLite::Database&>()));
    constexpr int kMaxWriteAttempts = 5;
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    lcm_detail::TxnSlot<Result> slot;
    for (int attempt = 0;; ++attempt) {
        try {
            const ConnGuard guard(*this, op); // released on unwind BEFORE the backoff sleep below
            SQLite::Database& db = conn(guard);
            // Before BEGIN, because SQLite refuses the change inside a transaction; undone after COMMIT or ROLLBACK.
            std::unique_ptr<smatchet::persistence::DurableCommits> flushed;
            if (durable) {
                flushed = std::make_unique<smatchet::persistence::DurableCommits>(db);
            }
            SQLite::Transaction transaction(db);
            slot.Run([&]() -> Result { return body(guard, db); });
            transaction.commit();
            if (attempt > 0) {
                LOG_TRACE("cache.db: %s committed on attempt %d after %lld ms of busy retries", op, attempt + 1,
                          lcm_detail::MsSince(started));
            }
            return slot.Take();
        } catch (const SQLite::Exception& ex) {
            const long long elapsedMs = static_cast<long long>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                    .count());
            if (smatchet::ShouldRetryBusyWrite(ex.getErrorCode(), attempt, kMaxWriteAttempts, elapsedMs,
                                               lcm_detail::kWriteRetryBudgetMs)) {
                const int backoffMs = smatchet::BusyRetryBackoffMs(attempt);
                LOG_TRACE("cache.db: %s busy (code %d) on attempt %d; backing off %d ms", op, ex.getErrorCode(),
                          attempt + 1, backoffMs);
                LOG_WARN("LocalCacheManager::%s contended (%s); retry %d/%d after %d ms (%lld/%lld ms of budget "
                         "spent)",
                         op, ex.what(), attempt + 2, kMaxWriteAttempts, backoffMs, elapsedMs,
                         lcm_detail::kWriteRetryBudgetMs);
                std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));
                continue;
            }
            LOG_ERROR("LocalCacheManager::%s failed after %lld ms err=%s", op, elapsedMs, ex.what());
            NoteIfCorruption_(op, ex);
            throw;
        }
    }
}

template <typename Body>
auto LocalCacheManager::RunTxn_(const char* op, Body&& body) -> decltype(body(std::declval<const ConnGuard&>(),
                                                                              std::declval<SQLite::Database&>())) {
    return RunTxnWith_(false, op, std::forward<Body>(body));
}

template <typename Body>
auto LocalCacheManager::RunDurableTxn_(const char* op, Body&& body)
    -> decltype(body(std::declval<const ConnGuard&>(), std::declval<SQLite::Database&>())) {
    UiThreadAffinity::WarnIfOnUiThread(op); // the flush can take longer than a frame
    return RunTxnWith_(true, op, std::forward<Body>(body));
}

template <typename Fn>
auto LocalCacheManager::LoggedQueueOp_(const char* op, std::int64_t id, Fn&& fn) -> decltype(fn()) {
    try {
        return fn();
    } catch (const std::exception& ex) {
        NoteIfCorruption_(op, ex);
        LOG_ERROR("LocalCacheManager::%s failed id=%lld err=%s", op, static_cast<long long>(id), ex.what());
        throw;
    }
}
