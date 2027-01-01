// LocalCacheManager — moving a damaged file aside without losing its queues, and taking over every queue this database
// still owes (`<db>.queue-owed`). The debt is written down before the damaged file moves and struck off only after the
// transaction that copied its rows has committed, so a kill, a quit or a full disk at any point leaves either the file
// where it was or a debt the next open settles. The full state table: docs/plans/active/local-cache-queue-survival.md.

#include "LocalCacheManager.h"
#include "LocalCacheManagerInternal.h"

#include "Logger.h"
#include "Persistence/LocalCacheLocationMigration.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "Persistence/SqliteOpenRecoveryPure.h"
#include "ScopeExit.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = ghc::filesystem;
using smatchet::persistence::FileLease;
using smatchet::persistence::OwedQueueSource;
using smatchet::persistence::SoleUse;

/// A damaged file larger than this is not salvaged: the working copy would double the disk use and hold the open (and
/// shutdown) for as long as it takes, to read seven small tables. Same cap as the legacy import.
constexpr std::uintmax_t kMaxSalvageBytes = std::uintmax_t(2) * 1024u * 1024u * 1024u;
/// How long a rebuild waits for another process that is just taking over queues into the same database.
constexpr int kLedgerWaitMs = 2000;
/// How long an open waits for a process that keeps the file to itself: a repair, or a long checkpoint of a session that
/// is closing. After it the session has no durable cache, so it is long; an abort ends it at once.
constexpr int kFirstLockWaitMs = 25000;
/// How long the start waits for an older cache another process holds. It stays owed, so the next start asks again.
constexpr int kOwedLegacyBusyMs = 250;

enum class FileState { Missing, Present, Unknown };

FileState StateOf(const std::string& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(fs::u8path(path), ec);
    if (status.type() == fs::file_type::not_found) {
        return FileState::Missing;
    }
    return ec ? FileState::Unknown : FileState::Present;
}

/// A moment for another process that is only looking at the file (an import probes every older cache).
constexpr int kSoleUseWaitMs = 500;

/// Moves `from` to `to` without replacing anything. A missing `from` is fine.
bool MoveAside(const std::string& from, const std::string& to, std::string& error) {
    const FileState state = StateOf(from);
    if (state == FileState::Missing) {
        return true;
    }
    if (state == FileState::Unknown || StateOf(to) != FileState::Missing) {
        if (StateOf(from) == FileState::Missing) {
            return true; // another process has moved it there meanwhile
        }
        error = "'" + from + "' cannot be moved to '" + to + "'";
        return false;
    }
    std::error_code ec;
    fs::rename(fs::u8path(from), fs::u8path(to), ec);
    if (ec && StateOf(from) != FileState::Missing) { // else an open that came between has moved it to its place
        error = "'" + from + "': " + ec.message();
        return false;
    }
    return true;
}

/// The lock that serializes every change of `<db>.queue-owed`. Null when this folder has no locks: the receipts still
/// keep a row from being copied twice.
std::unique_ptr<FileLease> AcquireLedgerLease(const std::string& dbPath, int waitMs, bool& inUse) {
    const std::string path = smatchet::persistence::OwedQueuesPath(dbPath) + ".lock";
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    std::unique_ptr<FileLease> lease;
    for (;;) {
        const FileLease::Result result = FileLease::TryAcquire(path, lease);
        inUse = result == FileLease::Result::InUse;
        if (!inUse || std::chrono::steady_clock::now() >= deadline) {
            return lease;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void RemoveWithSidecars(const std::string& path) {
    const char* const suffixes[] = {"", "-wal", "-shm", "-journal"};
    for (std::size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        std::error_code ec;
        fs::remove(fs::u8path(path + suffixes[i]), ec);
    }
}

/// A regular file (never a symlink or device) of the current user, no larger than the cap: the only kind worth a
/// working copy. The state file only names it, and queued changes are sent with this user's sign-in.
bool IsSalvageableFile(const std::string& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(fs::u8path(path), ec);
    if (ec || status.type() != fs::file_type::regular) {
        return false;
    }
#if !defined(_WIN32)
    struct stat info;
    if (::lstat(path.c_str(), &info) != 0 || info.st_uid != ::geteuid()) {
        return false;
    }
#endif
    const std::uintmax_t bytes = fs::file_size(fs::u8path(path), ec);
    return !ec && bytes <= kMaxSalvageBytes;
}

void AddDebt(const std::string& dbPath, const OwedQueueSource& source) {
    std::vector<OwedQueueSource> owed;
    std::string error;
    if (!smatchet::persistence::ReadOwedQueues(dbPath, owed)) {
        error = "it could not be read";
    } else {
        owed.push_back(source);
        if (smatchet::persistence::WriteOwedQueues(dbPath, owed, error)) {
            return;
        }
    }
    throw std::runtime_error("the damaged database was left where it is, because the note that its queued changes "
                             "still have to be recovered could not be stored: " +
                             error);
}

/// The copy records beside `dbPath` that speak about the rows now in it: those of an older quarantined file are in that
/// file's own debt already.
std::vector<std::string> OpenCopyTokens(const std::string& dbPath) {
    std::vector<smatchet::persistence::QueueCopyRecord> copies;
    std::vector<OwedQueueSource> owed;
    if (!smatchet::persistence::ReadQueueCopies(dbPath, copies) ||
        !smatchet::persistence::ReadOwedQueues(dbPath, owed)) {
        throw std::runtime_error("the damaged database was left where it is, because the record of its copied queued "
                                 "changes could not be read");
    }
    std::vector<std::string> tokens;
    for (const smatchet::persistence::QueueCopyRecord& copy : copies) {
        const bool older = std::any_of(owed.begin(), owed.end(), [&copy](const OwedQueueSource& source) {
            return std::find(source.Copies.begin(), source.Copies.end(), copy.Token) != source.Copies.end();
        });
        if (!older) {
            tokens.push_back(copy.Token);
        }
    }
    return tokens;
}

void StrikeDebt(const std::string& dbPath, const std::string& token) {
    std::vector<OwedQueueSource> owed;
    std::string error;
    if (smatchet::persistence::ReadOwedQueues(dbPath, owed)) {
        for (std::size_t i = owed.size(); i > 0; --i) {
            if (owed[i - 1].Token == token) {
                owed.erase(owed.begin() + static_cast<std::ptrdiff_t>(i - 1));
            }
        }
        if (smatchet::persistence::WriteOwedQueues(dbPath, owed, error)) {
            return;
        }
    }
    // Harmless: the receipt in the database makes the next open strike it off.
    LOG_WARN("LocalCacheManager: a settled queue is still listed beside '%s': %s", dbPath.c_str(), error.c_str());
}

} // namespace

namespace lcm_detail {

void FinishInterruptedQuarantine(const std::string& dbPath) {
    // SQLite writes the first page of a new database before it makes a WAL, and nobody can write that page while the
    // caller holds its lock: a WAL beside an empty database is an old one, and SQLite would delete it.
    std::error_code ec;
    if (StateOf(dbPath + "-wal") == FileState::Missing || fs::file_size(fs::u8path(dbPath), ec) != 0 || ec) {
        return;
    }
    std::vector<OwedQueueSource> owed;
    if (!smatchet::persistence::ReadOwedQueues(dbPath, owed)) {
        throw std::runtime_error("a WAL without its database is there, and what it belongs to could not be read");
    }
    std::string to = dbPath + "-wal.stale-" + std::to_string(static_cast<long long>(std::time(nullptr)));
    for (std::size_t i = owed.size(); i > 0; --i) {
        const OwedQueueSource& source = owed[i - 1];
        if (source.SourceKind == OwedQueueSource::Kind::Quarantine && StateOf(source.Main) == FileState::Present &&
            StateOf(source.Wal) == FileState::Missing) {
            to = source.Wal; // the process ended between the two renames: it holds the newest rows of the moved file
            break;
        }
    }
    std::string error;
    if (!MoveAside(dbPath + "-wal", to, error)) {
        throw std::runtime_error("a WAL without its database could not be moved aside: " + error);
    }
    LOG_WARN("LocalCacheManager: moved the WAL left at '%s' to '%s'", dbPath.c_str(), to.c_str());
}

void PrepareDatabaseFile(const std::string& dbPath) {
    if (smatchet::persistence::JournalNamesAnotherFile(dbPath)) {
        throw std::runtime_error("the database is not opened: a side file of '" + dbPath +
                                 "' (-journal, -wal or -shm) is not one that SQLite wrote");
    }
#if !defined(_WIN32)
    if (!dbPath.empty() && dbPath != ":memory:") { // SQLite would create it readable for every user of the machine
        const int fd = ::open(dbPath.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) {
            (void)::close(fd);
        } // else it is there already, or the open below says what is wrong
    }
#endif
}

namespace {

enum class FirstLock { Held, Moved, Busy, Unavailable };

/// Takes the shared lock SQLite itself takes with the first statement, on the same file handle, without reading the
/// database or its WAL. SQLite finds it held and goes on from there; closing the connection releases it.
FirstLock TryFirstLock(SQLite::Database& db) {
    sqlite3_file* file = nullptr;
    if (sqlite3_file_control(db.getHandle(), "main", SQLITE_FCNTL_FILE_POINTER, &file) != SQLITE_OK ||
        file == nullptr || file->pMethods == nullptr) {
        return FirstLock::Unavailable;
    }
    const int rc = file->pMethods->xLock(file, SQLITE_LOCK_SHARED);
    if (rc != SQLITE_OK) {
        return (rc & 0xff) == SQLITE_BUSY ? FirstLock::Busy : FirstLock::Unavailable;
    }
    int moved = 0; // stays 0 on Windows, where an open file cannot be renamed
    const bool asked = sqlite3_file_control(db.getHandle(), "main", SQLITE_FCNTL_HAS_MOVED, &moved) == SQLITE_OK;
    return asked && moved != 0 ? FirstLock::Moved : FirstLock::Held;
}

} // namespace

SQLite::Database OpenDatabaseFile(const std::string& dbPath, bool ownFile, const std::atomic<bool>* abort,
                                  const std::function<void()>& beforeLock) {
    const int flags = SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE | SQLite::OPEN_FULLMUTEX;
    if (dbPath == ":memory:") {
        return SQLite::Database(dbPath, flags);
    }
    PrepareDatabaseFile(dbPath);
    SQLite::Database db(dbPath, flags);
    if (beforeLock) {
        beforeLock();
    }
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kFirstLockWaitMs);
    FirstLock lock = TryFirstLock(db);
    while (lock == FirstLock::Busy || lock == FirstLock::Moved) {
        if (abort != nullptr && abort->load(std::memory_order_acquire)) {
            throw std::runtime_error("LocalCacheManager: the open was aborted");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            throw SQLite::Exception("another process keeps the database locked", SQLITE_BUSY);
        }
        if (lock == FirstLock::Moved) {
            LOG_INFO("LocalCacheManager: '%s' was moved aside while it was being opened; opening it again",
                     dbPath.c_str());
            PrepareDatabaseFile(dbPath);
            db = SQLite::Database(dbPath, flags);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        lock = TryFirstLock(db);
    }
    if (ownFile && lock == FirstLock::Held) {
        FinishInterruptedQuarantine(dbPath);
    } else if (smatchet::persistence::WalBesideEmptyDatabase(dbPath)) {
        // A borrowed file is not tidied up, and where the lock failed SQLite may still get it: it would delete the WAL.
        throw std::runtime_error("the database is empty, and a WAL that is not its own is beside it");
    }
    return db;
}

} // namespace lcm_detail

void LocalCacheManager::OpenAt_(const ConnGuard& guard) {
    conn(guard) = lcm_detail::OpenDatabaseFile(dbPath_, true, openBusy_ != nullptr ? openBusy_->Abort : nullptr,
                                               std::function<void()>());
    ApplyWalPragmas(guard);
}

bool LocalCacheManager::AdoptIfRebuilt_(const ConnGuard& guard) {
    try {
        OpenAt_(guard);
        InitSchema(guard);
    } catch (const SQLite::Exception& ex) {
        if (smatchet::IsRebuildableCorruptCode(ex.getErrorCode())) {
            return false;
        }
        throw;
    }
    LOG_INFO("LocalCacheManager: another process has rebuilt '%s' already", dbPath_.c_str());
    return true;
}

void LocalCacheManager::RebuildFreshAfterCorruption(const ConnGuard& guard, const std::string& reason,
                                                    const OpenOptions& options, RebuildCause cause) {
    if (OpenAbortRequested_()) {
        throw std::runtime_error("LocalCacheManager: the open was aborted"); // nothing has moved yet
    }
    SQLite::Database& db = conn(guard);
    bool ledgerInUse = false;
    std::unique_ptr<FileLease> lease = AcquireLedgerLease(dbPath_, kLedgerWaitMs, ledgerInUse);
    if (ledgerInUse) {
        throw std::runtime_error("another Smatchet process is recovering this database right now");
    }
    if (cause == RebuildCause::Unreadable && AdoptIfRebuilt_(guard)) {
        return;
    }
    // Release the SQLite handle BEFORE renaming — Windows cannot move an open file. Move-assigning
    // an in-memory DB closes the on-disk connection (SQLiteCpp Database is move-assignable).
    db = SQLite::Database(":memory:");
    std::unique_ptr<SoleUse> alone;
    if (SoleUse::TryAcquire(dbPath_, kSoleUseWaitMs, alone) == SoleUse::Result::InUse) {
        // Moved aside under it, that process would go on queueing changes in a file nobody opens again.
        throw std::runtime_error("another Smatchet process is using this database; close it first");
    }
    const std::string base = smatchet::MakeCorruptQuarantineSuffix(static_cast<long long>(std::time(nullptr)));
    std::string suffix = base;
    for (int i = 1; StateOf(dbPath_ + suffix) != FileState::Missing && i < 1000; ++i) {
        suffix = base + "-" + std::to_string(i); // an earlier damaged copy of this second may still hold queued rows
    }
    LOG_ERROR("LocalCacheManager: cache file '%s' is corrupt (%s); quarantining to '%s' and "
              "rebuilding a fresh cache",
              dbPath_.c_str(), reason.c_str(), (dbPath_ + suffix).c_str());
    OwedQueueSource source;
    source.SourceKind = OwedQueueSource::Kind::Quarantine;
    source.Token = smatchet::persistence::NewQueueToken();
    source.Main = dbPath_ + suffix;
    source.Wal = dbPath_ + "-wal" + suffix;
    source.Reason = reason;
    source.Copies = OpenCopyTokens(dbPath_);
    AddDebt(dbPath_, source); // before the move: from here on a stop anywhere is picked up by the next open
#if defined(_WIN32)
    alone.reset(); // an open file cannot be renamed there, and nobody else can rename it either
#endif
    std::string error;
    // The side files are looked at before the main file goes: after that another process can open the path, and then a
    // -shm or a new -wal there is in use. The -shm is only an index of the WAL, and SQLite makes a new one.
    if (!MoveAside(dbPath_ + "-shm", dbPath_ + "-shm" + suffix, error)) {
        LOG_WARN("LocalCacheManager: %s", error.c_str());
    }
    const bool hadWal = StateOf(dbPath_ + "-wal") != FileState::Missing;
    const bool movedAside = MoveAside(dbPath_, source.Main, error);
    LOG_TRACE("cache.db: quarantine of '%s' -> '%s': %s (repair=%d)", dbPath_.c_str(), source.Main.c_str(),
              movedAside ? "moved" : "not moved", options.QuarantineExistingFile ? 1 : 0);
    if (!movedAside) {
        // Going on would open the same damaged file again and call it rebuilt. The database has not moved, so say so.
        StrikeDebt(dbPath_, source.Token);
        throw std::runtime_error("the damaged database file could not be moved aside (is another Smatchet or a file "
                                 "scanner using it?): " +
                                 error);
    }
    if (options.QuarantinedTo != nullptr) {
        *options.QuarantinedTo = source.Main; // from here on the queues live only in that copy
    }
    if (options.BetweenMovesForTest) {
        options.BetweenMovesForTest();
    }
    // A stale -wal against a fresh database is a corruption hazard, and this one holds the damaged file's newest rows.
    // When it is at its place already, another process that opened the path has moved it there.
    if (hadWal && StateOf(source.Wal) == FileState::Missing && !MoveAside(dbPath_ + "-wal", source.Wal, error)) {
        throw std::runtime_error("the rest of the damaged database could not be moved aside: " + error);
    }
    if (options.FailAfterQuarantineForTest) {
        throw std::runtime_error("injected failure after the damaged file was moved aside");
    }
    // Reopen on the now-absent path → fresh empty DB, then re-init. A throw HERE is an
    // unrecoverable environment fault (not a corrupt file) and propagates.
    alone.reset();
    OpenAt_(guard);
    InitSchema(guard); // the constructor settles the debt next
}

void LocalCacheManager::SettleOwedQueues_(const ConnGuard& guard) noexcept {
    try {
        owedLegacyCaches_.clear(); // a second run in the same open lists them afresh
        std::vector<OwedQueueSource> owed;
        if (!smatchet::persistence::ReadOwedQueues(dbPath_, owed) || owed.empty()) {
            return;
        }
        bool inUse = false;
        const std::unique_ptr<FileLease> lease = AcquireLedgerLease(dbPath_, 0, inUse);
        if (inUse) {
            LOG_INFO("LocalCacheManager: another process is taking over the queues '%s' is owed", dbPath_.c_str());
            return;
        }
        if (!smatchet::persistence::ReadOwedQueues(dbPath_, owed)) { // again, now that nobody else changes it
            return;
        }
        for (std::size_t i = 0; i < owed.size(); ++i) {
            CarryOver outcome = CarryOver::StillOwed;
            try {
                if (owed[i].SourceKind == OwedQueueSource::Kind::Quarantine &&
                    StateOf(owed[i].Main) == FileState::Missing) {
                    LOG_WARN("LocalCacheManager: '%s' is not there (it was never moved aside, or it was removed)",
                             owed[i].Main.c_str());
                    outcome = CarryOver::Settled;
                } else {
                    outcome = SettleOneOwedQueue_(guard, owed[i]);
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("LocalCacheManager: the queue of '%s' could not be taken over now: %s", owed[i].Main.c_str(),
                          ex.what());
            }
            LOG_TRACE("cache.db: owed queue of '%s': %s", owed[i].Main.c_str(),
                      outcome == CarryOver::Settled ? "settled" : "still owed");
            if (outcome == CarryOver::Settled) {
                StrikeDebt(dbPath_, owed[i].Token);
            } else if (owed[i].SourceKind == OwedQueueSource::Kind::Legacy) {
                owedLegacyCaches_.push_back(owed[i].Main);
            }
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager: taking over owed queues stopped: %s", ex.what());
    } catch (...) { // catch-all-ok: noexcept contract; whatever was not settled is still listed for the next open
        LOG_ERROR("LocalCacheManager: taking over owed queues stopped: unknown exception");
    }
}

LocalCacheManager::CarryOver LocalCacheManager::MakeWorkingCopy_(const OwedQueueSource& source,
                                                                 const std::string& working, CarryRun& run,
                                                                 bool& skip) {
    using smatchet::persistence::LegacyWorkingCopy;
    if (source.SourceKind == OwedQueueSource::Kind::Legacy) {
        smatchet::persistence::LegacyCacheImportOptions limits;
        limits.BusyBudgetMs = kOwedLegacyBusyMs;
        limits.Abort = openBusy_ != nullptr ? openBusy_->Abort : nullptr;
        std::string why;
        switch (smatchet::persistence::CopyLegacyCacheForQueues(source.Main, working, limits, run.HadWal, why)) {
        case LegacyWorkingCopy::Clean:
            break;
        case LegacyWorkingCopy::Damaged:
            run.Damaged = true;
            break;
        case LegacyWorkingCopy::NotNow:
            LOG_WARN("LocalCacheManager: the older cache '%s' still cannot be read: %s", source.Main.c_str(),
                     why.c_str());
            return CarryOver::StillOwed;
        case LegacyWorkingCopy::Unusable:
            LOG_WARN("LocalCacheManager: the older cache '%s' is not taken over: %s", source.Main.c_str(), why.c_str());
            skip = true;
            break;
        }
        return CarryOver::Settled;
    }
    // Work on a copy: opening the quarantined file in place could write a journal beside it, and the copy can be opened
    // without its -wal when the WAL is what is damaged.
    run.Damaged = true;
    if (StateOf(source.Main) == FileState::Present && !IsSalvageableFile(source.Main)) {
        LOG_ERROR("LocalCacheManager: '%s' is not a regular file of this user, or too large to salvage",
                  source.Main.c_str());
        run.Incomplete = AllSalvageTables();
        skip = true;
        return CarryOver::Settled;
    }
    std::string error;
    if (!smatchet::persistence::CopyFilePrivately(source.Main, working, error)) {
        throw std::runtime_error("the damaged file could not be copied for salvage: " + error);
    }
    const FileState wal = StateOf(source.Wal);
    if (wal == FileState::Missing) {
        return CarryOver::Settled;
    }
    if (wal == FileState::Unknown) {
        throw std::runtime_error("the damaged file's WAL cannot be looked at");
    }
    if (!IsSalvageableFile(source.Wal)) {
        LOG_ERROR("LocalCacheManager: the WAL '%s' cannot be used; the newest changes may be missing",
                  source.Wal.c_str());
        run.Incomplete = AllSalvageTables(); // what the file itself holds is still copied
        return CarryOver::Settled;
    }
    if (!smatchet::persistence::CopyFilePrivately(source.Wal, working + "-wal", error)) {
        throw std::runtime_error("the damaged file's WAL could not be copied for salvage: " + error);
    }
    run.HadWal = true;
    return CarryOver::Settled;
}

LocalCacheManager::CarryOver LocalCacheManager::SettleOneOwedQueue_(const ConnGuard& guard,
                                                                    const OwedQueueSource& source) {
    const bool legacy = source.SourceKind == OwedQueueSource::Kind::Legacy;
    smatchet::persistence::QueueIdShifts shifts;
    if (smatchet::persistence::ReadQueueReceipt(conn(guard), source.Token, shifts)) {
        if (legacy) {
            smatchet::persistence::MarkQueueCopyDone(source.Main, source.Token);
        }
        return CarryOver::Settled; // copied by an open that ended before it could strike the debt off
    }
    if (OpenAbortRequested_()) {
        return CarryOver::StillOwed;
    }
    const std::string working = legacy ? dbPath_ + ".salvage-legacy" : source.Main + ".salvage";
    const smatchet::ScopeExit removeWorking([&working]() { RemoveWithSidecars(working); });
    RemoveWithSidecars(working); // left by a killed process
    CarryRun run;
    CarryOver outcome = CarryOver::Settled;
    try {
        bool skip = false;
        const smatchet::persistence::DatabaseFingerprint before = smatchet::persistence::FingerprintOf(source.Main);
        outcome = MakeWorkingCopy_(source, working, run, skip);
        if (outcome == CarryOver::StillOwed) {
            return outcome;
        }
        std::unique_ptr<SoleUse> alone; // nobody opens the older file until its record says that its rows were copied
        if (legacy && !skip) {
            const SoleUse::Result held = SoleUse::TryAcquire(source.Main, kOwedLegacyBusyMs, alone);
            if (held == SoleUse::Result::InUse || !(smatchet::persistence::FingerprintOf(source.Main) == before)) {
                LOG_WARN("LocalCacheManager: the older cache '%s' is in use; its queue is taken over later",
                         source.Main.c_str());
                return CarryOver::StillOwed;
            }
        }
        if (!skip) {
            const std::unique_ptr<WorkingQueues> queues =
                OpenWorkingQueues_(working, source,
                                   legacy ? smatchet::persistence::CopiesNotedIn(conn(guard), dbPath_, source.Main)
                                          : std::vector<smatchet::persistence::QueueCopyRecord>(),
                                   run, openBusy_ != nullptr ? openBusy_->Abort : nullptr);
            outcome = queues ? CopyQueuesFromWorkingFile_(guard, *queues, source, run) : CarryOver::StillOwed;
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheManager: salvage from '%s' failed and will be tried again at the next start: %s",
                  source.Main.c_str(), ex.what());
        outcome = CarryOver::StillOwed;
        run.Incomplete = AllSalvageTables(); // everything was rolled back
        run.QueuedRows = 0;
    }
    if (outcome == CarryOver::StillOwed && (OpenAbortRequested_() || !run.Damaged)) {
        return outcome; // the next open tells the user what came of it
    }
    if (!run.Recorded && (run.Damaged || !run.Incomplete.empty())) {
        RecordRecovery_(guard, source, run.Incomplete, run.QueuedRows);
    } else if (!run.Recorded) {
        LOG_INFO("LocalCacheManager: took over %lld queued change(s) from the older cache '%s'",
                 static_cast<long long>(run.QueuedRows), source.Main.c_str());
    }
    return outcome;
}

void LocalCacheManager::SettleQueues_(const ConnGuard& guard, const OpenOptions& options) {
    try {
        // First of all: rows another database had begun to take back from this one must not move on from here.
        smatchet::persistence::ResolveLentQueues(conn(guard), dbPath_,
                                                 openBusy_ != nullptr ? openBusy_->Abort : nullptr);
        if (options.RebuildCorruptFile) { // a borrowed older file takes nothing over: it is not the planned cache
            SettleOwedQueues_(guard);
        }
        std::vector<OwedQueueSource> owed;
        if (!smatchet::persistence::ReadOwedQueues(dbPath_, owed)) {
            throw std::runtime_error("the list of queued changes still to recover could not be read");
        }
        std::vector<std::string> held; // these records speak about rows of a damaged file that is still to be salvaged
        for (std::size_t i = 0; i < owed.size(); ++i) {
            held.insert(held.end(), owed[i].Copies.begin(), owed[i].Copies.end());
        }
        smatchet::persistence::ResolveQueueCopies(conn(guard), dbPath_, held,
                                                  openBusy_ != nullptr ? openBusy_->Abort : nullptr);
        if (options.RebuildCorruptFile) { // what a borrowed file notes is not this app's word: it may be anybody's file
            TellOlderCaches_(guard, options);
        }
    } catch (const SQLite::Exception& ex) {
        if (!options.RebuildCorruptFile || !smatchet::IsRebuildableCorruptCode(ex.getErrorCode())) {
            throw;
        }
        // Left as it is, this file would fail every start here. The salvage settles its records as well; the next open
        // removes them.
        RebuildFreshAfterCorruption(guard, ex.what(), options, RebuildCause::QueueDamage);
        SettleOwedQueues_(guard);
        TellOlderCaches_(guard, options);
    }
}

void LocalCacheManager::TellOlderCaches_(const ConnGuard& guard, const OpenOptions& options) {
    smatchet::persistence::TellRequest request;
    request.NoteTemplate = options.HandedOverNote;
    request.Planned = options.OlderCaches;
    request.Abort = openBusy_ != nullptr ? openBusy_->Abort : nullptr;
    const smatchet::persistence::TellOutcome told =
        smatchet::persistence::TellQueueSources(conn(guard), dbPath_, request);
    olderCachesNotTold_ = told.NotTold;
    if (smatchet::IsRebuildableCorruptCode(told.OwnError)) {
        NoteCorruption_("TellOlderCaches", "telling an older cache what was taken from it");
    }
    if (!told.InUse.empty()) {
        throw std::runtime_error("another Smatchet is using the older database '" + told.InUse +
                                 "', which lists the same queued changes; close it first");
    }
}

namespace {

/// True when a repair of the older cache `path` was cut short, or nobody can tell. Reads its list and opens nothing.
bool HasUnfinishedRepair(const std::string& path) {
    std::vector<OwedQueueSource> owed;
    if (!smatchet::persistence::ReadOwedQueues(path, owed)) {
        return true;
    }
    return std::any_of(owed.begin(), owed.end(), [](const OwedQueueSource& source) {
        return source.SourceKind == OwedQueueSource::Kind::Quarantine && StateOf(source.Main) != FileState::Missing;
    });
}

} // namespace

std::vector<smatchet::persistence::OlderQueue>
LocalCacheManager::FindOlderQueues(const std::vector<std::string>& olderCaches, const std::atomic<bool>* abort) {
    std::vector<OwedQueueSource> owed;
    (void)smatchet::persistence::ReadOwedQueues(dbPath_, owed);
    std::vector<smatchet::persistence::OlderQueue> found;
    for (const std::string& path : olderCaches) {
        if (std::any_of(owed.begin(), owed.end(), [&path](const OwedQueueSource& source) {
                return source.SourceKind == OwedQueueSource::Kind::Legacy && source.Main == path;
            })) {
            continue; // taken over without asking as soon as it can be read
        }
        std::vector<smatchet::persistence::QueueCopyRecord> noted;
        {
            const ConnGuard guard(*this, "FindOlderQueues");
            noted = smatchet::persistence::CopiesNotedIn(conn(guard), dbPath_, path);
        }
        smatchet::persistence::OlderQueue queue;
        queue.Path = path;
        queue.Rows = smatchet::persistence::CountUntakenRows(dbPath_, path, noted, abort);
        if (queue.Rows == 0 && HasUnfinishedRepair(path)) {
            // Its changes are in the damaged file it was moved aside as. Only an open of it as the live cache brings
            // them back: it may be anybody's file, and finishing the repair here would mean writing to it.
            queue.Rows = smatchet::persistence::kUnknownRows;
        }
        if (queue.Rows != 0) {
            LOG_INFO("LocalCacheManager: the older cache '%s' holds %lld queued change(s) nobody took over (-1: it "
                     "cannot be read, or its repair is unfinished)",
                     path.c_str(), static_cast<long long>(queue.Rows));
            found.push_back(queue);
        }
    }
    return found;
}

LocalCacheManager::TakeOverResult LocalCacheManager::TakeOverOlderQueues(const std::vector<std::string>& olderCaches,
                                                                         const std::string& handedOverNote,
                                                                         const std::atomic<bool>* abort) {
    bool inUse = false;
    const std::unique_ptr<FileLease> lease = AcquireLedgerLease(dbPath_, kLedgerWaitMs, inUse);
    if (inUse) {
        throw std::runtime_error("another Smatchet process is taking over queued changes right now");
    }
    TakeOverResult result;
    for (const std::string& path : olderCaches) {
        if (abort != nullptr && abort->load(std::memory_order_acquire)) {
            break;
        }
        try {
            TakeOverOlderQueue_(path, handedOverNote, abort, result);
        } catch (const smatchet::persistence::OwnDatabaseError& ex) {
            NoteIfCorruption_("TakeOverOlderQueues", ex);
            LOG_ERROR("LocalCacheManager: the queue of '%s' is not taken over: %s", path.c_str(), ex.what());
            result.Failed = ex.what(); // the next file would fare no better
            break;
        } catch (const SQLite::Exception& ex) {
            // Rolled back. What the other files gave stays taken, and the caller has to hear of it.
            NoteIfCorruption_("TakeOverOlderQueues", ex);
            LOG_WARN("LocalCacheManager: the queue of '%s' is not taken over: %s", path.c_str(), ex.what());
            result.Unreadable.push_back(path);
        } catch (const std::exception& ex) {
            LOG_WARN("LocalCacheManager: the queue of '%s' is not taken over: %s", path.c_str(), ex.what());
            result.Unreadable.push_back(path);
        }
    }
    const ConnGuard guard(*this, "TakeOverOlderQueues");
    result.NotTold = olderCachesNotTold_;
    return result;
}

void LocalCacheManager::TakeOverOlderQueue_(const std::string& olderCache, const std::string& handedOverNote,
                                            const std::atomic<bool>* abort, TakeOverResult& result) {
    using smatchet::persistence::LegacyWorkingCopy;
    using smatchet::persistence::OlderFile;
    const std::string working = dbPath_ + ".salvage-legacy";
    const smatchet::ScopeExit removeWorking([&working]() { RemoveWithSidecars(working); });
    RemoveWithSidecars(working); // left by a killed process
    CarryRun run;
    run.OnRequest = true;
    std::string why;
    smatchet::persistence::LegacyCacheImportOptions limits;
    limits.BusyBudgetMs = kOwedLegacyBusyMs;
    limits.Abort = abort;
    const smatchet::persistence::DatabaseFingerprint before = smatchet::persistence::FingerprintOf(olderCache);
    const LegacyWorkingCopy copied =
        smatchet::persistence::CopyLegacyCacheForQueues(olderCache, working, limits, run.HadWal, why);
    if (copied != LegacyWorkingCopy::Clean) {
        // A damaged file is not salvaged on request: nothing is lost by leaving it, and the user can still use the
        // version that wrote it.
        LOG_WARN("LocalCacheManager: the queue of '%s' is not taken over: %s", olderCache.c_str(), why.c_str());
        (copied == LegacyWorkingCopy::NotNow ? result.InUse : result.Unreadable).push_back(olderCache);
        return;
    }
    std::unique_ptr<OlderFile> older; // null: it cannot be written, so no version can send from it and forget it
    try {
        older = OlderFile::Open(olderCache, kOwedLegacyBusyMs, abort);
    } catch (const SQLite::Exception& ex) {
        if (ex.getErrorCode() == SQLITE_BUSY) {
            result.InUse.push_back(olderCache);
            return;
        }
        LOG_WARN("LocalCacheManager: '%s' cannot be opened to be changed: %s", olderCache.c_str(), ex.what());
        if (ex.getErrorCode() != SQLITE_READONLY && ex.getErrorCode() != SQLITE_CANTOPEN &&
            ex.getErrorCode() != SQLITE_PERM) {
            result.Unreadable.push_back(olderCache); // it may be writable, and then a version could still send from it
            return;
        }
    } catch (const std::runtime_error& ex) {
        LOG_WARN("LocalCacheManager: the queue of '%s' is not taken over: %s", olderCache.c_str(), ex.what());
        result.Unreadable.push_back(olderCache);
        return;
    }
    if (!(smatchet::persistence::FingerprintOf(olderCache) == before)) {
        result.InUse.push_back(olderCache); // somebody changed it after it was copied
        return;
    }
    OwedQueueSource source;
    source.SourceKind = OwedQueueSource::Kind::Legacy;
    source.Token = smatchet::persistence::NewQueueToken();
    source.Main = olderCache;
    source.Wal = olderCache + "-wal";
    source.Reason = "queued by an older version";
    std::vector<smatchet::persistence::QueueCopyRecord> noted;
    {
        const ConnGuard guard(*this, "TakeOverOlderQueues");
        noted = smatchet::persistence::CopiesNotedIn(conn(guard), dbPath_, olderCache);
    }
    const std::unique_ptr<WorkingQueues> queues = OpenWorkingQueues_(working, source, noted, run, abort);
    if (!queues) {
        result.Unreadable.push_back(olderCache);
        return;
    }
    // From here on no file is copied and nobody is asked: other users of this connection wait for milliseconds.
    const ConnGuard guard(*this, "TakeOverOlderQueues");
    if (CopyQueuesFromWorkingFile_(guard, *queues, source, run) == CarryOver::StillOwed) {
        result.Unreadable.push_back(olderCache);
        return;
    }
    result.Rows += run.QueuedRows;
    result.Parked += run.ParkedRows;
    if (!run.Incomplete.empty()) {
        result.Unreadable.push_back(olderCache);
    }
    smatchet::persistence::TellRequest request;
    request.NoteTemplate = handedOverNote;
    request.Planned.push_back(olderCache);
    request.Only = olderCache;
    request.Held = older.get();
    try {
        const smatchet::persistence::TellOutcome told =
            smatchet::persistence::TellQueueSources(conn(guard), dbPath_, request);
        olderCachesNotTold_ = told.NotTold;
        if (smatchet::IsRebuildableCorruptCode(told.OwnError)) {
            NoteCorruption_("TakeOverOlderQueues", "telling an older cache what was taken from it");
        }
    } catch (const SQLite::Exception& ex) { // the rows are here all the same; the next open tells the file
        NoteIfCorruption_("TakeOverOlderQueues", ex);
        LOG_WARN("LocalCacheManager: '%s' could not be told now: %s", olderCache.c_str(), ex.what());
        olderCachesNotTold_.push_back(olderCache);
    }
}
