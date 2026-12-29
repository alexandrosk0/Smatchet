#include "Persistence/LocalCacheLocationMigration.h"

#include "Logger.h"
#include "Persistence/LocalCacheDbPathPure.h" // SameLocalPath
#include "Persistence/LocalCacheManager.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "Persistence/SqliteOpenRecoveryPure.h"
#include "ScopeExit.h"
#include "Tracker/TrackerHttpPure.h" // UrlEncode

#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace smatchet {
namespace persistence {

namespace {

namespace fs = ghc::filesystem;

constexpr int kRepairBusyMs = 250; ///< how long an older cache is waited for before its repair is put off

constexpr int kNoReplaceUnsupported =
    -2; // PublishNoReplace: fall back to a checked rename (callers hold the init-lock)

bool IsAborted(const LegacyCacheImportOptions& options) {
    return options.Abort != nullptr && options.Abort->load(std::memory_order_acquire);
}

std::string Sidecar(const std::string& path, const char* suffix) { return path + suffix; }

void RemoveFileQuietly(const std::string& path) {
    std::error_code ec;
    fs::remove(fs::u8path(path), ec);
}

void RemoveWithSidecars(const std::string& path) {
    RemoveFileQuietly(path);
    RemoveFileQuietly(Sidecar(path, "-wal"));
    RemoveFileQuietly(Sidecar(path, "-shm"));
    RemoveFileQuietly(Sidecar(path, "-journal"));
}

bool PathExists(const std::string& path) {
    std::error_code ec;
    return fs::exists(fs::u8path(path), ec) && !ec;
}

/// False when the file cannot be stat'ed; `out` is then untouched.
bool FileMtime(const std::string& path, std::int64_t& out) {
    std::error_code ec;
    const fs::file_time_type stamp = fs::last_write_time(fs::u8path(path), ec);
    if (ec) {
        return false;
    }
    out = static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::seconds>(stamp.time_since_epoch()).count());
    return true;
}

enum class CandidateGate { Eligible, Missing, Rejected, Unreadable };

/// False for a database whose header names a file format no SQLite writes. SQLite reads such a file and refuses every
/// write to it, and to a copy of it.
bool HasKnownFormat(const std::string& path) {
    fs::ifstream in(fs::u8path(path), std::ios::binary);
    char header[20] = {};
    in.read(header, sizeof(header));
    if (in.gcount() != static_cast<std::streamsize>(sizeof(header)) || std::string(header, 15) != "SQLite format 3") {
        return true; // no database: the open says so
    }
    return header[18] == header[19] && (header[18] == 1 || header[18] == 2);
}

/// Whether a candidate may be probed at all. A legacy file must be a regular file (never a FIFO or device, which would
/// block the open, and never a symlink), small enough, and on POSIX owned by the current user: a file planted by anyone
/// else is not the user's own cache and must neither be imported nor borrowed. Missing means exactly "there is no such
/// file": any other failure to look at it is Unreadable, because the file may be there and hold queued writes.
CandidateGate GateCandidate(const std::string& path, std::uintmax_t maxBytes, std::string& why) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(fs::u8path(path), ec);
    if (status.type() == fs::file_type::not_found) {
        return CandidateGate::Missing;
    }
    if (ec || status.type() == fs::file_type::none || status.type() == fs::file_type::unknown) {
        why = "it cannot be looked at: " + ec.message();
        return CandidateGate::Unreadable;
    }
    if (status.type() != fs::file_type::regular) {
        why = "it is not a regular file";
        return CandidateGate::Rejected;
    }
    const std::uintmax_t bytes = fs::file_size(fs::u8path(path), ec);
    if (ec) {
        why = "its size cannot be read: " + ec.message();
        return CandidateGate::Unreadable;
    }
    if (bytes > maxBytes) {
        why = "it is larger than a cache can be";
        return CandidateGate::Rejected;
    }
#if !defined(_WIN32)
    struct stat info;
    if (::lstat(path.c_str(), &info) != 0) {
        why = "its owner cannot be read";
        return CandidateGate::Unreadable;
    }
    if (info.st_uid != ::geteuid()) {
        why = "it belongs to another user";
        return CandidateGate::Rejected;
    }
#endif
    if (JournalNamesAnotherFile(path)) {
        // SQLite would delete the file it names; and opening a pipe in that place never returns.
        why = "its journal is not one it can have written itself";
        return CandidateGate::Unreadable;
    }
    if (!HasKnownFormat(path)) {
        why = "its file format is not known";
        return CandidateGate::Unreadable;
    }
    return CandidateGate::Eligible;
}

std::int64_t FileMtimeSec(const std::string& path) {
    std::int64_t mtime = 0;
    return FileMtime(path, mtime) ? mtime : 0;
}

#if defined(_WIN32)
// A wide path, with the extended-length prefix once it nears MAX_PATH (an imported cache can sit deep in a profile).
std::wstring ToWinPath(const std::string& utf8) {
    std::wstring wide = fs::u8path(utf8).wstring();
    if (wide.size() < MAX_PATH - 12 || wide.compare(0, 4, L"\\\\?\\") == 0) {
        return wide;
    }
    if (wide.compare(0, 2, L"\\\\") == 0) {
        return L"\\\\?\\UNC\\" + wide.substr(2); // \\server\share\x -> \\?\UNC\server\share\x
    }
    if (wide.size() > 2 && wide[1] == L':') {
        return L"\\\\?\\" + wide;
    }
    return wide;
}
#endif

/// Creates `path` exclusively (fails when it exists) and writes `note` into it. 0 on success, else an errno-style code
/// (EEXIST when the file is already there).
int CreateExclusive(const std::string& path, const std::string& note) {
#if defined(_WIN32)
    const HANDLE handle =
        ::CreateFileW(ToWinPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_ACCESS_DENIED || error == ERROR_WRITE_PROTECT) {
            return EACCES;
        }
        return (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) ? EEXIST : EIO;
    }
    DWORD written = 0;
    if (!note.empty()) {
        (void)::WriteFile(handle, note.data(), static_cast<DWORD>(note.size()), &written, nullptr);
    }
    ::CloseHandle(handle);
    return 0;
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return errno != 0 ? errno : EIO;
    }
    if (!note.empty()) {
        const ssize_t written = ::write(fd, note.data(), note.size());
        (void)written; // the note is informational; the file's existence is the lock
    }
    ::close(fd);
    return 0;
#endif
}

/// Renames `from` to `to` without ever replacing `to`. 0 on success, EEXIST when `to` exists, kNoReplaceUnsupported
/// when the platform or filesystem has no atomic no-replace rename, else an errno-style failure.
int PublishNoReplace(const std::string& from, const std::string& to) {
#if defined(_WIN32)
    if (::MoveFileExW(ToWinPath(from).c_str(), ToWinPath(to).c_str(), MOVEFILE_WRITE_THROUGH)) {
        return 0;
    }
    const DWORD error = ::GetLastError();
    return (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) ? EEXIST : EIO;
#elif defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned int kRenameNoReplace = 1; // RENAME_NOREPLACE, absent from older headers
    // The libc wrapper is missing before glibc 2.28, so go through the syscall.
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), kRenameNoReplace) == 0) {
        return 0;
    }
    const int error = errno;
    if (error == EINVAL || error == ENOTSUP || error == ENOSYS) {
        return kNoReplaceUnsupported; // the filesystem or kernel lacks the flag
    }
    return error;
#elif defined(__APPLE__)
    if (::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) {
        return 0;
    }
    const int error = errno;
    return (error == ENOTSUP || error == EINVAL) ? kNoReplaceUnsupported : error;
#else
    (void)from;
    (void)to;
    return kNoReplaceUnsupported;
#endif
}

/// The rename that is only safe because the caller holds the init-lock: every first creator of the target does.
int PublishCheckedRename(const std::string& from, const std::string& to) {
#if !defined(_WIN32)
    // link() fails with EEXIST when `to` exists, so even here a published target is never replaced.
    if (::link(from.c_str(), to.c_str()) == 0) {
        (void)::unlink(from.c_str());
        return 0;
    }
    const int error = errno != 0 ? errno : EIO;
    if (error != EPERM && error != ENOTSUP && error != EOPNOTSUPP && error != ENOSYS) {
        return error; // EEXIST (a published target), a real failure
    }
    // A volume without hard links (exFAT, some network shares): the caller holds the init-lock, so the checked rename
    // is safe here.
    if (PathExists(to)) {
        return EEXIST;
    }
    return std::rename(from.c_str(), to.c_str()) == 0 ? 0 : (errno != 0 ? errno : EIO);
#else
    if (PathExists(to)) {
        return EEXIST;
    }
    return std::rename(from.c_str(), to.c_str()) == 0 ? 0 : (errno != 0 ? errno : EIO);
#endif
}

void SyncFileBestEffort(const std::string& path) {
#if !defined(_WIN32)
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (::fsync(fd) != 0) {
            LOG_WARN("LocalCacheLocationMigration: fsync of '%s' failed errno=%d", path.c_str(), errno);
        }
        ::close(fd);
    }
#else
    (void)path; // MoveFileExW(MOVEFILE_WRITE_THROUGH) flushes on publish
#endif
}

void SyncParentDirBestEffort(const std::string& path) {
#if !defined(_WIN32)
    const std::string::size_type slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? std::string(".") : (slash == 0 ? "/" : path.substr(0, slash));
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        if (::fsync(fd) != 0) {
            LOG_WARN("LocalCacheLocationMigration: fsync of directory '%s' failed errno=%d", dir.c_str(), errno);
        }
        ::close(fd);
    }
#else
    (void)path;
#endif
}

long long ProcessId() {
#if defined(_WIN32)
    return static_cast<long long>(::GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

enum class LockResult { Acquired, TimedOut, Aborted, Failed };

/// What this process writes into its init-lock, so a release removes only a lock that is still its own.
std::string MakeLockNote() {
    return "pid=" + std::to_string(ProcessId()) + " time=" + std::to_string(std::time(nullptr)) +
           " token=" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "\n";
}

/// Removes `lockPath` only when it still holds `note`: after a stale-lock reclaim race the file may be another
/// process's, and deleting it would let a third process in.
void ReleaseInitLock(const std::string& lockPath, const std::string& note) {
    fs::ifstream in(fs::u8path(lockPath), std::ios::binary);
    if (!in) {
        return;
    }
    std::string held(note.size() + 1, '\0'); // one byte more than ours, so a longer foreign note cannot compare equal
    in.read(&held[0], static_cast<std::streamsize>(held.size()));
    held.resize(static_cast<std::size_t>(in.gcount()));
    in.close();
    if (held == note) {
        RemoveFileQuietly(lockPath);
    }
}

/// Takes `<target>.init-lock`. A lock older than StaleLockAge is a crashed importer's and is reclaimed once; a live one
/// is waited on for at most BusyBudgetMs. A lock that cannot be stat'ed is never called stale.
LockResult AcquireInitLock(const std::string& lockPath, const std::string& note,
                           const LegacyCacheImportOptions& options) {
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    bool reclaimedStale = false;
    for (;;) {
        if (IsAborted(options)) {
            return LockResult::Aborted;
        }
        const int created = CreateExclusive(lockPath, note);
        if (created == 0) {
            return LockResult::Acquired;
        }
        if (created != EEXIST) {
            LOG_WARN("LocalCacheLocationMigration: could not create '%s' (errno %d)", lockPath.c_str(), created);
            return LockResult::Failed;
        }
        std::int64_t lockMtime = 0;
        if (!reclaimedStale && FileMtime(lockPath, lockMtime)) {
            const std::int64_t ageSec = static_cast<std::int64_t>(std::time(nullptr)) - lockMtime;
            if (std::llabs(static_cast<long long>(ageSec)) > static_cast<long long>(options.StaleLockAge.count())) {
                LOG_WARN("LocalCacheLocationMigration: reclaiming a stale init-lock '%s' (%lld s old)",
                         lockPath.c_str(), static_cast<long long>(ageSec));
                RemoveFileQuietly(lockPath);
                reclaimedStale = true;
                continue;
            }
        }
        const long long waitedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        if (waitedMs >= options.BusyBudgetMs) {
            return LockResult::TimedOut;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
}

/// Interrupts the running statement of a connection once `abort` is set (checked every few thousand VM steps).
int AbortProgress(void* abort) {
    return static_cast<const std::atomic<bool>*>(abort)->load(std::memory_order_acquire) ? 1 : 0;
}

/// A legacy file is untrusted input: its schema functions, views and triggers must never run, and a long statement
/// must be interruptible.
void HardenLegacyConnection(SQLite::Database& db, const std::atomic<bool>* abort) {
    db.exec("PRAGMA trusted_schema = OFF");
    if (abort != nullptr) {
        sqlite3_progress_handler(db.getHandle(), 4096, AbortProgress,
                                 const_cast<std::atomic<bool>*>(abort)); // read-only use; the API wants void*
    }
}

constexpr const char* kForeignSchemaDetail = "its tables or indexes are not ones that Smatchet creates";

/// Opens a legacy file for reading. `readOnlyFolder` opens it as a file that cannot change: SQLite cannot read a
/// WAL-mode database whose folder takes no -shm file otherwise.
std::unique_ptr<SQLite::Database> OpenLegacy(const std::string& path, int busyBudgetMs, const std::atomic<bool>* abort,
                                             bool readOnlyFolder) {
    std::unique_ptr<SQLite::Database> db;
    if (readOnlyFolder) {
        const std::string generic = fs::u8path(path).generic_string();
        std::string uri = "file:";
#if defined(_WIN32)
        if (generic.compare(0, 2, "//") != 0) {
            uri += "/"; // file:/C:/...; a //server/share path goes in as it is
        }
#endif
        uri += UrlEncode(generic); // no plain "//" is left that SQLite could read as a host
        db = std::make_unique<SQLite::Database>(uri + "?immutable=1", SQLite::OPEN_READONLY | SQLite::OPEN_URI);
    } else {
        db = std::make_unique<SQLite::Database>(path, SQLite::OPEN_READONLY);
    }
    db->setBusyTimeout(busyBudgetMs);
    HardenLegacyConnection(*db, abort);
    return db;
}

/// True when a failed read is worth one more try as an unchanging file: there is no access to make the side files, and
/// no WAL whose newer content such a read would miss.
bool MayBeReadOnlyFolder(const std::string& path, int code) {
    if (code != SQLITE_CANTOPEN && code != SQLITE_READONLY) {
        return false;
    }
    std::error_code ec;
    if (fs::symlink_status(fs::u8path(Sidecar(path, "-journal")), ec).type() != fs::file_type::not_found) {
        return false; // a half-done change that such a read would take for the content
    }
    const fs::path wal = fs::u8path(Sidecar(path, "-wal"));
    if (fs::symlink_status(wal, ec).type() == fs::file_type::not_found) {
        return true;
    }
    const std::uintmax_t bytes = fs::file_size(wal, ec);
    return !ec && bytes == 0;
}

/// Zero when the table is absent in this file's age of schema or not a plain table: counting a hostile file's view
/// could run arbitrary SQL, and a virtual table's module is not ours to drive.
std::int64_t CountRows(SQLite::Database& db, const char* table) {
    if (!IsPlainTable(db, table)) {
        return 0;
    }
    // "WHERE 1": without it the whole count is one step, which no limit can interrupt.
    SQLite::Statement q(db, std::string("SELECT COUNT(*) FROM ") + table + " WHERE 1");
    return q.executeStep() ? q.getColumn(0).getInt64() : 0;
}

bool BetterCandidate(const LegacyCandidateInfo& a, const LegacyCandidateInfo& b) {
    if (a.PendingLive != b.PendingLive) {
        return a.PendingLive > b.PendingLive;
    }
    if (a.TicketRows != b.TicketRows) {
        return a.TicketRows > b.TicketRows;
    }
    return a.MtimeSec > b.MtimeSec;
}

enum class CopyOutcome { Done, Busy, Corrupt, Foreign, Failed, Aborted };

/// Pages copied per backup step: small enough that an abort is noticed within milliseconds on a slow disk.
constexpr int kBackupPagesPerStep = 256;

/// A locking protocol error is no lock: side files that nobody can use cause it, at every open.
bool IsLocked(int code) { return IsTransientBusyCode(code) && code != SQLITE_PROTOCOL; }

/// The most pages a copy of `src` may have. A few bytes of a planted WAL can claim any number, and the copy would write
/// them all. Pages that were freed before they reached the disk count too, so the files are not the exact limit.
std::int64_t MostPages(SQLite::Database& source, const std::string& src, std::uintmax_t maxBytes) {
    std::error_code ec;
    std::uintmax_t bytes = fs::file_size(fs::u8path(src), ec);
    bytes = ec ? 0 : bytes;
    const std::uintmax_t wal = fs::file_size(fs::u8path(Sidecar(src, "-wal")), ec);
    bytes += ec ? 0 : wal;
    const std::uintmax_t most = (std::min)(maxBytes, bytes * 4 + 16u * 1024u * 1024u);
    // Before the first read SQLite answers from the header of the main file, and the WAL may hold another page size.
    (void)SQLite::Statement(source, "SELECT COUNT(*) FROM sqlite_master WHERE 1").executeStep();
    SQLite::Statement size(source, "PRAGMA page_size");
    const std::int64_t page = size.executeStep() ? size.getColumn(0).getInt64() : 0;
    return static_cast<std::int64_t>(most / static_cast<std::uintmax_t>(std::max<std::int64_t>(page, 512)));
}

/// Copies `src` into the new file `tmp` with SQLite's online backup and checks the copy. The source is opened read-only
/// and never written. On any outcome but Done the caller removes `tmp`.
CopyOutcome CopyCandidate(const std::string& src, bool readOnlyFolder, const std::string& tmp,
                          const LegacyCacheImportOptions& options, std::string& detail) {
    try {
        const std::unique_ptr<SQLite::Database> source =
            OpenLegacy(src, options.BusyBudgetMs, options.Abort, readOnlyFolder);
        {
            SQLite::Database destination(tmp, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
            HardenLegacyConnection(destination, options.Abort);
            {
                std::int64_t maxPages = MostPages(*source, src, options.MaxFileBytes);
                SQLite::Backup backup(destination, *source);
                int rc = SQLITE_OK;
                do {
                    if (IsAborted(options)) {
                        detail = "aborted";
                        return CopyOutcome::Aborted;
                    }
                    rc = backup.executeStep(kBackupPagesPerStep);
                    if (backup.getTotalPageCount() > maxPages) {
                        maxPages = MostPages(*source, src, options.MaxFileBytes); // a session may be filling it
                    }
                    if (backup.getTotalPageCount() > maxPages) {
                        detail = "it claims to be larger than its files";
                        return CopyOutcome::Corrupt;
                    }
                    if (options.AtStepForTest) {
                        options.AtStepForTest("copy");
                    }
                } while (rc == SQLITE_OK);
                if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
                    detail = "the legacy file is locked by another process";
                    return CopyOutcome::Busy;
                }
                if (rc != SQLITE_DONE) {
                    detail = "the copy stopped early (code " + std::to_string(rc) + ")";
                    return CopyOutcome::Failed;
                }
            }
            {
                // Before the integrity check, which evaluates the CHECK constraints and computed columns of the file.
                const StatementLimit limit(destination, options.ReadBudgetMs, options.Abort);
                if (HoldsForeignSchema(destination)) {
                    detail = kForeignSchemaDetail;
                    return CopyOutcome::Foreign;
                }
            }
            HardenLegacyConnection(destination, options.Abort); // the limit took the place of its handler
            SQLite::Statement check(destination, "PRAGMA quick_check");
            if (!check.executeStep() || std::string(check.getColumn(0).getText()) != "ok") {
                detail = "the copy failed its integrity check";
                return CopyOutcome::Corrupt;
            }
            if (HoldsImpossibleQueueIds(destination)) {
                detail = "its queue holds ids this app never gives";
                return CopyOutcome::Corrupt; // the salvage takes the rows that can be numbered
            }
        }
        SyncFileBestEffort(tmp);
        return CopyOutcome::Done;
    } catch (const SQLite::Exception& ex) {
        detail = ex.what();
        if (IsAborted(options)) {
            return CopyOutcome::Aborted;
        }
        if (ex.getErrorCode() == SQLITE_INTERRUPT || IsRebuildableCorruptCode(ex.getErrorCode())) {
            return CopyOutcome::Corrupt; // interrupted: a read that has no end
        }
        return IsLocked(ex.getErrorCode()) ? CopyOutcome::Busy : CopyOutcome::Failed;
    }
}

LegacyCacheImportResult Deferred(const std::string& why) {
    LegacyCacheImportResult result;
    result.Kind = LegacyCacheImportKind::Deferred;
    result.Detail = why;
    return result;
}

LegacyCacheImportResult UseLegacy(const LegacyCandidateInfo& candidate, const std::string& why) {
    if (candidate.ReadOnlyFolder) {
        return Deferred(why + "; the older file cannot be used in place because its folder is read-only");
    }
    LegacyCacheImportResult result;
    result.Kind = LegacyCacheImportKind::UseLegacyThisSession;
    result.OpenPath = candidate.Path;
    result.LegacyPath = candidate.Path;
    result.Detail = why;
    return result;
}

struct ProbeSet {
    std::vector<LegacyCandidateInfo> Readable; ///< best first
    std::vector<LegacyCandidateInfo> Busy;
    std::vector<LegacyCandidateInfo> Unreadable; ///< damaged, or no access: started without, and owed
    std::vector<std::string> Rejected;           ///< not eligible (not ours, not a file, too large): listed, never used
    bool AnyExists = false;
};

ProbeSet ProbeAll(const std::vector<std::string>& candidates, const LegacyCacheImportOptions& options) {
    ProbeSet probes;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (IsAborted(options)) {
            break;
        }
        std::string why;
        std::string unfinished;
        const bool repaired = FinishRepairOf(candidates[i], options.Abort, unfinished);
        const CandidateGate gate = GateCandidate(candidates[i], options.MaxFileBytes, why);
        if (gate == CandidateGate::Missing && repaired) {
            continue;
        }
        if (gate == CandidateGate::Rejected) {
            LOG_WARN("LocalCacheLocationMigration: ignoring the legacy cache '%s': %s", candidates[i].c_str(),
                     why.c_str());
            probes.Rejected.push_back(candidates[i]);
            continue;
        }
        probes.AnyExists = true;
        LegacyCandidateInfo info;
        if (gate == CandidateGate::Unreadable) {
            info.Path = candidates[i];
            info.Error = why;
        } else {
            info = ProbeLegacyCandidate(candidates[i], options.BusyBudgetMs, options.Abort, options.ReadBudgetMs);
        }
        if (!repaired && !info.Foreign) {
            // Its queues are in the damaged file it was moved aside as: owed, and never borrowed.
            info.Path = candidates[i];
            info.Error = unfinished;
            info.Busy = false;
        }
        const char* const verdict = info.Error.empty() ? "readable"
                                    : info.Busy        ? "locked"
                                    : info.Damaged     ? "damaged"
                                    : info.Foreign     ? "not a cache"
                                                       : "not accessible";
        LOG_TRACE("cache.open: legacy probe '%s': %s pending=%lld tickets=%lld mtime=%lld", info.Path.c_str(), verdict,
                  static_cast<long long>(info.PendingLive), static_cast<long long>(info.TicketRows),
                  static_cast<long long>(info.MtimeSec));
        if (info.Error.empty()) {
            probes.Readable.push_back(info);
            continue;
        }
        LOG_WARN("LocalCacheLocationMigration: legacy cache '%s' is %s: %s", info.Path.c_str(), verdict,
                 info.Error.c_str());
        if (info.Foreign) {
            probes.Rejected.push_back(info.Path);
        } else {
            (info.Busy ? probes.Busy : probes.Unreadable).push_back(info);
        }
    }
    std::stable_sort(probes.Readable.begin(), probes.Readable.end(), BetterCandidate);
    std::stable_sort(
        probes.Busy.begin(), probes.Busy.end(),
        [](const LegacyCandidateInfo& a, const LegacyCandidateInfo& b) { return a.MtimeSec > b.MtimeSec; });
    return probes;
}

/// Removes the temporary copies (and their sidecars) an earlier crashed import left beside `target`. Only called under
/// the init-lock, so none of them can belong to a running importer.
void SweepStaleImportFiles(const std::string& target) {
    std::error_code ec;
    const fs::path targetPath = fs::u8path(target);
    const fs::path dir = targetPath.has_parent_path() ? targetPath.parent_path() : fs::path(".");
    const std::string prefix = targetPath.filename().string() + ".import-";
    std::vector<fs::path> stale;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, prefix.size(), prefix) == 0) {
            stale.push_back(it->path());
        }
    }
    for (std::size_t i = 0; i < stale.size(); ++i) {
        fs::remove(stale[i], ec);
    }
}

/// An empty target created under the init-lock, so a later start (or another process) sees the location as taken.
/// False when it could not be created (the caller must not let the open create it unlocked).
bool CreateEmptyTarget(const std::string& target) {
    const int created = CreateExclusive(target, std::string());
    return created == 0 || created == EEXIST;
}

/// Moves side files of an earlier database at `target` out of the way: SQLite would replay a left-over WAL over the
/// database that is about to appear there, because it checks a WAL only against itself.
bool ClearStaleSidecars(const std::string& target) {
    const char* const suffixes[] = {"-wal", "-shm", "-journal"};
    const std::string aside =
        ".stale-" + std::to_string(static_cast<long long>(std::time(nullptr))) + "-" + std::to_string(ProcessId());
    for (std::size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        const std::string from = Sidecar(target, suffixes[i]);
        std::error_code ec;
        if (fs::symlink_status(fs::u8path(from), ec).type() == fs::file_type::not_found) {
            continue;
        }
        fs::rename(fs::u8path(from), fs::u8path(from + aside), ec);
        if (ec) {
            LOG_WARN("LocalCacheLocationMigration: the left-over '%s' cannot be moved aside: %s", from.c_str(),
                     ec.message().c_str());
            return false;
        }
        LOG_WARN("LocalCacheLocationMigration: moved the left-over '%s' aside", from.c_str());
    }
    return true;
}

constexpr int kStaleSidecars = -3; ///< Publish: left-over side files are in the way

/// Publishes the verified copy `tmp` as `target`. 0 on success, EEXIST when another process published first.
int Publish(const std::string& tmp, const std::string& target, const LegacyCacheImportOptions& options) {
    if (options.BeforePublishForTest) {
        options.BeforePublishForTest();
    }
    if (PathExists(target)) {
        return EEXIST; // its side files are in use
    }
    if (!ClearStaleSidecars(target)) {
        return kStaleSidecars;
    }
    int rc = options.PublishForTest ? options.PublishForTest(tmp, target) : PublishNoReplace(tmp, target);
    if (rc == kNoReplaceUnsupported || rc == ENOTSUP || rc == ENOSYS || rc == EINVAL) {
        rc = PublishCheckedRename(tmp, target); // safe: every first creator of the target holds the init-lock
    }
    return rc;
}

/// Writes the target's state files, before the target exists: which older files it still owes a look (`owed`), and the
/// records of earlier copies of the rows it is about to receive.
bool WriteTargetState(const std::string& target, const std::vector<LegacyCandidateInfo>& owed,
                      const std::vector<QueueCopyRecord>& inherited, std::string& error) {
    std::vector<OwedQueueSource> list;
    for (std::size_t i = 0; i < owed.size(); ++i) {
        OwedQueueSource source;
        source.SourceKind = OwedQueueSource::Kind::Legacy;
        source.Token = NewQueueToken();
        source.Main = owed[i].Path;
        source.Reason = owed[i].Error;
        list.push_back(source);
    }
    return WriteOwedQueues(target, list, error) && WriteQueueCopies(target, inherited, error);
}

void DropTargetState(const std::string& target) {
    std::string error;
    if (!WriteTargetState(target, std::vector<LegacyCandidateInfo>(), std::vector<QueueCopyRecord>(), error)) {
        // Harmless while the target does not exist: the next import writes both files anew.
        LOG_WARN("LocalCacheLocationMigration: state files of '%s' stay behind: %s", target.c_str(), error.c_str());
    }
}

std::vector<std::string> PathsOf(const std::vector<LegacyCandidateInfo>& infos) {
    std::vector<std::string> paths;
    for (std::size_t i = 0; i < infos.size(); ++i) {
        paths.push_back(infos[i].Path);
    }
    return paths;
}

/// Nothing can be imported now: start on an empty target, created here under the lock, that owes `owed` a look.
LegacyCacheImportResult StartEmpty(const std::string& target, const std::vector<LegacyCandidateInfo>& owed,
                                   LegacyCacheImportKind kind, const char* why) {
    std::string error;
    if (!ClearStaleSidecars(target)) {
        return Deferred("files of an earlier database are in the way at the cache location");
    }
    if (!WriteTargetState(target, owed, std::vector<QueueCopyRecord>(), error)) {
        return Deferred("the cache location could not be prepared: " + error);
    }
    if (!CreateEmptyTarget(target)) {
        return Deferred("the cache location could not be created");
    }
    LegacyCacheImportResult result;
    result.Kind = kind;
    result.OpenPath = target;
    result.Detail = why;
    result.OwedCandidates = PathsOf(owed);
    return result;
}

enum class Stamp {
    Done,
    NoRoom, ///< the copy cannot be written here; the older file itself may be sound
    Unfit   ///< something in the older file stops the step: opened as it is, it would act on this app's rows
};

/// Notes in the verified copy of `source` which copy it is, and says in `record` which queue rows it carries.
Stamp StampCopy(const std::string& tmp, const std::string& source, const std::vector<std::string>& candidates,
                const LegacyCacheImportOptions& options, QueueCopyRecord& record, std::string& detail) {
    try {
        {
            SQLite::Database db(tmp, SQLite::OPEN_READWRITE);
            const StatementLimit limit(db, options.ReadBudgetMs, options.Abort);
            db.exec("PRAGMA trusted_schema = OFF");
            ResolveLentQueues(db, source, options.Abort);
            DropLentMarkers(db); // any that are left would speak about the rows this app queues later
            std::vector<std::string> others = candidates;
            others.erase(std::remove(others.begin(), others.end(), source), others.end());
            KeepQueueSources(db, others); // what it took from another older place is this app's to settle now
            ForgetRowFixes(db); // set when this file was borrowed for a session; an older version may have queued since
            record.Tables = DescribeQueueRows(db, QueueIdShifts());
            if (!record.Tables.empty()) {
                SQLite::Transaction txn(db);
                WriteQueueReceipt(db, record.Token, QueueIdShifts());
                WriteQueueSource(db, record, source);
                txn.commit();
            }
        } // closing it folds the WAL into the file
        SyncFileBestEffort(tmp);
        if (PathExists(Sidecar(tmp, "-wal"))) {
            detail = "the copy could not be completed";
            return Stamp::NoRoom;
        }
        return Stamp::Done;
    } catch (const SQLite::Exception& ex) {
        detail = ex.what();
        const int code = ex.getErrorCode();
        const bool here = code == SQLITE_FULL || code == SQLITE_IOERR || code == SQLITE_CANTOPEN ||
                          code == SQLITE_PERM || code == SQLITE_BUSY;
        return here ? Stamp::NoRoom : Stamp::Unfit;
    } catch (const std::exception& ex) {
        detail = ex.what();
        return Stamp::Unfit;
    }
}

/// An inherited record speaks about rows of the file it was found beside, and no others: the target also takes over the
/// queues of other files, with ids above these.
void LimitToRowsOf(const std::map<std::string, CopiedQueueRows>& present, std::vector<QueueCopyRecord>& records) {
    for (QueueCopyRecord& record : records) {
        for (std::map<std::string, CopiedQueueRows>::iterator it = record.Tables.begin(); it != record.Tables.end();) {
            const std::map<std::string, CopiedQueueRows>::const_iterator rows = present.find(it->first);
            if (rows == present.end()) {
                it = record.Tables.erase(it);
                continue;
            }
            it->second.MaxId = (std::min)(it->second.MaxId, rows->second.MaxId);
            if (it->second.MaxCreatedAt == 0 || it->second.MaxCreatedAt > rows->second.MaxCreatedAt) {
                it->second.MaxCreatedAt = rows->second.MaxCreatedAt;
            }
            ++it;
        }
    }
}

/// Publishes the verified copy `tmp` of `best` with every record that makes a stop at any point recoverable: what the
/// target still owes and what is copied is written first, the rename follows, and "done" comes last. `unfit` says why
/// this file cannot be imported at all; the result means nothing then.
LegacyCacheImportResult PublishCopy(const std::string& target, const LegacyCandidateInfo& best, const std::string& tmp,
                                    const std::vector<LegacyCandidateInfo>& owed, const DatabaseFingerprint& before,
                                    const std::vector<std::string>& candidates, const LegacyCacheImportOptions& options,
                                    std::string& unfit) {
    std::string detail;
    std::unique_ptr<SoleUse> alone; // nobody opens the older file until its record says that its rows were copied
    if (SoleUse::TryAcquire(best.Path, options.BusyBudgetMs, alone) == SoleUse::Result::InUse ||
        !(FingerprintOf(best.Path) == before)) {
        // Copied under a running session, its queued changes would be sent from both files: work in the same file.
        return UseLegacy(best, "another process is using the older cache");
    }
    std::vector<QueueCopyRecord> earlier;
    if (!ReadQueueCopies(best.Path, earlier)) {
        return Deferred("the record of an earlier copy of the older cache could not be read");
    }
    if (options.AtStepForTest) {
        options.AtStepForTest("ask");
    }
    DropCopiesNeverMade(earlier, options.Abort);
    if (IsAborted(options)) {
        return Deferred("the open was aborted"); // cut short, that step may have left a copy nobody made
    }
    QueueCopyRecord record;
    record.Token = NewQueueToken();
    record.Target = target;
    if (options.AtStepForTest) {
        options.AtStepForTest("stamp");
    }
    const Stamp stamp = StampCopy(tmp, best.Path, candidates, options, record, detail);
    if (IsAborted(options)) {
        return Deferred("the open was aborted");
    }
    if (stamp == Stamp::Unfit) {
        unfit = detail.empty() ? "its queue could not be read" : detail;
        return LegacyCacheImportResult();
    }
    if (stamp == Stamp::NoRoom) {
        return UseLegacy(best, detail);
    }
    LimitToRowsOf(record.Tables, earlier);
    // The rows of an earlier copy may have been sent from there: the target inherits the question and settles it when
    // it is first opened.
    if (!WriteTargetState(target, owed, earlier, detail)) {
        DropTargetState(target);
        return UseLegacy(best, detail);
    }
    bool announced = false;
    if (!record.Tables.empty()) {
        std::vector<QueueCopyRecord> copies = earlier;
        copies.insert(copies.begin(), record);
        announced = WriteQueueCopies(best.Path, copies, detail);
        if (!announced && !IsReadOnlyFolder(best.Path)) {
            // Without the record the older cache would send the same rows when it is used again.
            DropTargetState(target);
            return UseLegacy(best, "it could not be noted that its queue was copied: " + detail);
        }
        if (!announced) {
            // The older cache cannot be used as a live cache there.
            LOG_WARN("LocalCacheLocationMigration: could not record beside '%s' that its queue was copied: %s",
                     best.Path.c_str(), detail.c_str());
        }
    }
    const int published = Publish(tmp, target, options);
    if (published == 0) {
        SyncParentDirBestEffort(target);
        if (announced) {
            (void)MarkQueueCopyDone(best.Path, record.Token); // else the first open of the target does
        }
        LOG_INFO("LocalCacheLocationMigration: imported '%s' into '%s'", best.Path.c_str(), target.c_str());
        LegacyCacheImportResult result;
        result.Kind = LegacyCacheImportKind::Imported;
        result.OpenPath = target;
        result.LegacyPath = best.Path;
        result.OwedCandidates = PathsOf(owed);
        return result;
    }
    if (announced && !WriteQueueCopies(best.Path, earlier, detail)) {
        LOG_WARN("LocalCacheLocationMigration: '%s' still announces a copy that was not made: %s", best.Path.c_str(),
                 detail.c_str()); // read as "never made": the target holds no receipt for it
    }
    if (published == EEXIST) {
        LegacyCacheImportResult result; // NotNeeded: another process published first, never overwrite it
        result.OpenPath = target;
        result.Detail = "the target appeared while importing";
        return result; // the state files beside it may be the winner's: they stay
    }
    DropTargetState(target);
    if (published == kStaleSidecars) {
        return Deferred("files of an earlier database are in the way at the cache location");
    }
    LOG_WARN("LocalCacheLocationMigration: could not publish the import (errno %d)", published);
    return UseLegacy(best, "the copy could not be published");
}

/// Pick, copy, verify and publish, under the init-lock. Files whose copy turns out damaged or not a cache move to the
/// matching list of `probes`.
LegacyCacheImportResult ImportWithProbes(const std::string& target, ProbeSet& probes,
                                         const std::vector<std::string>& candidates,
                                         const LegacyCacheImportOptions& options) {
    LegacyCacheImportResult aborted; // NotNeeded, and nothing was created
    aborted.OpenPath = target;
    aborted.Detail = "aborted";
    if (IsAborted(options)) {
        return aborted;
    }
    SweepStaleImportFiles(target);
    if (!probes.AnyExists) {
        // Nothing to import: leave an empty file so later starts (and other processes) see the target as taken.
        return StartEmpty(target, probes.Unreadable, LegacyCacheImportKind::CreatedEmpty, "");
    }
    const std::string tmpBase = target + ".import-" + std::to_string(static_cast<long long>(std::time(nullptr))) + "-" +
                                std::to_string(ProcessId());
    std::string tmp = tmpBase;
    ScopeExit removeTmp([&tmp]() { RemoveWithSidecars(tmp); });
    for (std::size_t i = 0; i < probes.Readable.size(); ++i) {
        LegacyCandidateInfo best = probes.Readable[i];
        std::string detail;
        tmp = tmpBase + "-" + std::to_string(i); // a fresh name per candidate: a leftover cannot block the next copy
        // Pre-created exclusively with owner-only permissions, so the copy never lands in a file someone else made
        // first.
        if (CreateExclusive(tmp, std::string()) != 0) {
            return UseLegacy(best, "the temporary copy could not be created");
        }
        const DatabaseFingerprint before = FingerprintOf(best.Path);
        const CopyOutcome copied = CopyCandidate(best.Path, best.ReadOnlyFolder, tmp, options, detail);
        if (copied == CopyOutcome::Aborted) {
            return aborted;
        }
        if (copied == CopyOutcome::Corrupt || copied == CopyOutcome::Foreign) {
            LOG_WARN("LocalCacheLocationMigration: legacy cache '%s' cannot be imported (%s); trying the next one",
                     best.Path.c_str(), detail.c_str());
            RemoveWithSidecars(tmp);
            best.Error = detail;
            if (copied == CopyOutcome::Corrupt) {
                probes.Unreadable.push_back(best);
            } else {
                probes.Rejected.push_back(best.Path);
            }
            continue;
        }
        if (copied != CopyOutcome::Done) {
            return UseLegacy(best, detail);
        }
        std::vector<LegacyCandidateInfo> owed = probes.Busy; // their queues are unknown: never forget them
        owed.insert(owed.end(), probes.Unreadable.begin(), probes.Unreadable.end());
        std::string unfit;
        const LegacyCacheImportResult published =
            PublishCopy(target, best, tmp, owed, before, candidates, options, unfit);
        if (unfit.empty()) {
            return published;
        }
        LOG_WARN("LocalCacheLocationMigration: legacy cache '%s' cannot be imported (%s); trying the next one",
                 best.Path.c_str(), unfit.c_str());
        RemoveWithSidecars(tmp);
        best.Error = unfit;
        probes.Unreadable.push_back(best);
    }
    if (!probes.Busy.empty()) {
        // A file that is only locked is borrowed for this session: that keeps its tickets as well as its queue, and the
        // next start imports it. Its probe stopped at the lock before the schema check could run: the open of a
        // borrowed file does that check, and never rebuilds the file.
        return UseLegacy(probes.Busy.front(), "every usable legacy cache is locked by another process");
    }
    return StartEmpty(target, probes.Unreadable, LegacyCacheImportKind::LegacyUnreadable,
                      "no legacy cache can be read; their queued changes are recovered as far as possible");
}

/// Steps 4-7 under the init-lock, then the report of every other candidate the user should hear about: readable ones
/// that were not used, ones that could not be read just now, and ones that were not eligible. Whatever the outcome.
LegacyCacheImportResult ImportUnderLock(const std::string& target, const std::vector<std::string>& candidates,
                                        const LegacyCacheImportOptions& options) {
    ProbeSet probes = ProbeAll(candidates, options);
    LOG_TRACE("cache.open: legacy probes: readable=%zu busy=%zu unreadable=%zu rejected=%zu any_exists=%d",
              probes.Readable.size(), probes.Busy.size(), probes.Unreadable.size(), probes.Rejected.size(),
              probes.AnyExists ? 1 : 0);
    LegacyCacheImportResult result = ImportWithProbes(target, probes, candidates, options);
    std::vector<std::string> all = PathsOf(probes.Readable);
    const std::vector<std::string> busy = PathsOf(probes.Busy);
    const std::vector<std::string> unreadable = PathsOf(probes.Unreadable);
    all.insert(all.end(), busy.begin(), busy.end());
    all.insert(all.end(), unreadable.begin(), unreadable.end());
    all.insert(all.end(), probes.Rejected.begin(), probes.Rejected.end());
    if (result.Kind == LegacyCacheImportKind::Imported) {
        // What the imported cache still had to take over itself is named to the user and not followed: its list may
        // have been planted with the file. Those of the planned places were looked at above.
        std::vector<OwedQueueSource> theirs;
        (void)ReadOwedQueues(result.LegacyPath, theirs);
        for (const OwedQueueSource& entry : theirs) {
            if (entry.SourceKind == OwedQueueSource::Kind::Legacy && !SameLocalPath(entry.Main, target)) {
                LOG_WARN("LocalCacheLocationMigration: '%s' had still to take over the queue of '%s'",
                         result.LegacyPath.c_str(), entry.Main.c_str());
                all.push_back(entry.Main);
            }
        }
    }
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i] != result.LegacyPath && std::find(result.OtherCandidates.begin(), result.OtherCandidates.end(),
                                                     all[i]) == result.OtherCandidates.end()) {
            result.OtherCandidates.push_back(all[i]);
        }
    }
    return result;
}

/// True when a rebuild of `dbPath` was cut short: its queues are in the file that was moved aside, and an open of
/// `dbPath` finishes that. False with `error` set when nobody can tell.
bool IsRebuildUnfinished(const std::string& dbPath, std::string& error) {
    std::vector<OwedQueueSource> owed;
    if (!ReadOwedQueues(dbPath, owed)) {
        error = "the list of queued changes still to recover could not be read";
        return false;
    }
    for (std::size_t i = 0; i < owed.size(); ++i) {
        std::error_code ec;
        if (owed[i].SourceKind == OwedQueueSource::Kind::Quarantine &&
            fs::symlink_status(fs::u8path(owed[i].Main), ec).type() != fs::file_type::not_found) {
            return true;
        }
    }
    return false;
}

/// The folder takes no lock file: the target cannot be created either, so the best legacy file serves this session, and
/// nothing is created.
LegacyCacheImportResult ImportWithoutLock(const std::vector<std::string>& candidates,
                                          const LegacyCacheImportOptions& options) {
    const ProbeSet probes = ProbeAll(candidates, options);
    if (probes.Readable.empty()) {
        return Deferred("the import lock could not be created");
    }
    return UseLegacy(probes.Readable.front(), "the import lock could not be created");
}

} // namespace

LegacyCandidateInfo ProbeLegacyCandidate(const std::string& path, int busyBudgetMs, const std::atomic<bool>* abort,
                                         int readBudgetMs) {
    LegacyCandidateInfo info;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool readOnlyFolder = info.ReadOnlyFolder;
        info = LegacyCandidateInfo();
        info.Path = path;
        info.MtimeSec = FileMtimeSec(path);
        info.ReadOnlyFolder = readOnlyFolder;
        try {
            const std::unique_ptr<SQLite::Database> db = OpenLegacy(path, busyBudgetMs, abort, readOnlyFolder);
            const StatementLimit limit(*db, readBudgetMs, abort); // past it the file counts as unreadable
            {
                // A file that is not a database fails here (NOTADB / CORRUPT), before any table is counted.
                SQLite::Statement schema(*db, "SELECT COUNT(*) FROM sqlite_master WHERE 1");
                (void)schema.executeStep();
            }
            if (HoldsForeignSchema(*db)) {
                info.Error = kForeignSchemaDetail;
                info.Foreign = true;
                return info;
            }
            info.PendingLive = CountRows(*db, "pending_creates") + CountRows(*db, "pending_field_edits") +
                               CountRows(*db, "pending_actions");
            info.TicketRows = CountRows(*db, "tickets_v2");
            if (info.TicketRows == 0) {
                info.TicketRows = CountRows(*db, "tickets");
            }
            return info;
        } catch (const SQLite::Exception& ex) {
            info.Error = ex.what();
            info.Busy = IsLocked(ex.getErrorCode());
            info.Damaged = IsRebuildableCorruptCode(ex.getErrorCode());
            if (readOnlyFolder || !MayBeReadOnlyFolder(path, ex.getErrorCode())) {
                info.ReadOnlyFolder = false;
                return info;
            }
            info.ReadOnlyFolder = true; // once more, as a file that cannot change
        } catch (const std::exception& ex) {
            info.Error = ex.what();
            info.ReadOnlyFolder = false;
            return info;
        }
    }
    return info;
}

bool FinishRepairOf(const std::string& path, const std::atomic<bool>* abort, std::string& why) {
    try {
        why.clear();
        if (!IsRebuildUnfinished(path, why)) {
            return why.empty();
        }
        const LegacyCacheImportOptions limits;
        std::string detail;
        const CandidateGate gate = GateCandidate(path, limits.MaxFileBytes, detail);
        if (gate == CandidateGate::Eligible) {
            // The open below writes to it, so it has to be a sound cache of ours.
            detail = ProbeLegacyCandidate(path, kRepairBusyMs, abort, limits.ReadBudgetMs).Error;
        } else if (gate == CandidateGate::Missing) {
            detail.clear(); // stopped before the fresh file was made
        }
        if (!detail.empty()) {
            why = "its repair was cut short and cannot be finished: " + detail;
            return false;
        }
        LOG_INFO("LocalCacheLocationMigration: finishing the repair of '%s'", path.c_str());
        LocalCacheManager::OpenOptions options;
        options.Abort = abort;
        options.OnlyFinishRepair = true;
        { const LocalCacheManager repaired(path, options); }
        std::string unreadable;
        if (IsRebuildUnfinished(path, unreadable) || !unreadable.empty()) {
            why = "its repair was cut short and could not be finished now";
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        why = std::string("its repair was cut short and could not be finished: ") + ex.what();
    } catch (...) { // catch-all-ok: the caller hears why, and the debt is still listed for the next time
        why = "its repair was cut short and could not be finished: unknown exception";
    }
    return false;
}

bool IsReadOnlyFolder(const std::string& path) {
    const std::string probe = path + ".write-probe-" + std::to_string(ProcessId());
    const int rc = CreateExclusive(probe, std::string());
    if (rc == 0) {
        RemoveFileQuietly(probe);
    }
    return rc == EACCES || rc == EROFS || rc == EPERM;
}

LegacyWorkingCopy CopyLegacyCacheForQueues(const std::string& source, const std::string& working,
                                           const LegacyCacheImportOptions& options, bool& hadWal, std::string& why) {
    hadWal = false;
    switch (GateCandidate(source, options.MaxFileBytes, why)) {
    case CandidateGate::Missing: {
        // A folder that is gone too may be a drive that is not connected right now.
        const fs::path folder = fs::u8path(source).parent_path();
        why = "it is not there";
        return PathExists(folder.u8string()) ? LegacyWorkingCopy::Unusable : LegacyWorkingCopy::NotNow;
    }
    case CandidateGate::Rejected:
        return LegacyWorkingCopy::Unusable;
    case CandidateGate::Unreadable:
        return LegacyWorkingCopy::NotNow;
    case CandidateGate::Eligible:
        break;
    }
    if (CreateExclusive(working, std::string()) != 0) {
        why = "the working copy could not be created";
        return LegacyWorkingCopy::NotNow;
    }
    CopyOutcome outcome = CopyCandidate(source, false, working, options, why);
    if (outcome == CopyOutcome::Failed && MayBeReadOnlyFolder(source, SQLITE_CANTOPEN)) {
        outcome = CopyCandidate(source, true, working, options, why);
    }
    switch (outcome) {
    case CopyOutcome::Done:
        return LegacyWorkingCopy::Clean;
    case CopyOutcome::Busy:
    case CopyOutcome::Aborted:
        return LegacyWorkingCopy::NotNow;
    case CopyOutcome::Foreign:
        return LegacyWorkingCopy::Unusable;
    case CopyOutcome::Corrupt:
    case CopyOutcome::Failed:
        break;
    }
    // SQLite will not copy it (a damaged page, or a WAL in a folder that takes no -shm file): take the bytes.
    RemoveWithSidecars(working);
    if (!CopyFilePrivately(source, working, why)) {
        return LegacyWorkingCopy::NotNow;
    }
    std::string walWhy;
    switch (GateCandidate(Sidecar(source, "-wal"), options.MaxFileBytes, walWhy)) {
    case CandidateGate::Missing:
        break;
    case CandidateGate::Rejected: // whatever that is, the newest rows may be missing: say so
        LOG_WARN("LocalCacheLocationMigration: the WAL of '%s' is not used: %s", source.c_str(), walWhy.c_str());
        return LegacyWorkingCopy::Damaged;
    case CandidateGate::Unreadable:
        why = "its WAL cannot be read: " + walWhy;
        return LegacyWorkingCopy::NotNow;
    case CandidateGate::Eligible:
        if (!CopyFilePrivately(Sidecar(source, "-wal"), Sidecar(working, "-wal"), walWhy)) {
            why = "its WAL cannot be read: " + walWhy;
            return LegacyWorkingCopy::NotNow;
        }
        hadWal = true;
        break;
    }
    if (PathExists(Sidecar(source, "-journal")) &&
        (GateCandidate(Sidecar(source, "-journal"), options.MaxFileBytes, walWhy) != CandidateGate::Eligible ||
         !CopyFilePrivately(Sidecar(source, "-journal"), Sidecar(working, "-journal"), walWhy))) {
        why = "its journal cannot be read: " + walWhy;
        return LegacyWorkingCopy::NotNow;
    }
    if (JournalNamesAnotherFile(working)) {
        why = "a side file of it is not one that SQLite wrote";
        return LegacyWorkingCopy::NotNow;
    }
    return outcome == CopyOutcome::Corrupt ? LegacyWorkingCopy::Damaged : LegacyWorkingCopy::Clean;
}

LegacyCacheImportResult ImportLegacyLocalCacheIfNeeded(const std::string& target,
                                                       const std::vector<std::string>& candidates,
                                                       const LegacyCacheImportOptions& options) {
    LegacyCacheImportResult result;
    result.OpenPath = target;
    try {
        if (target.empty() || PathExists(target)) {
            LOG_TRACE("cache.open: legacy import not needed: the target exists");
            return result; // NotNeeded
        }
        std::string unreadable;
        if (IsRebuildUnfinished(target, unreadable)) {
            LOG_TRACE("cache.open: legacy import not needed: the open finishes a rebuild of the target");
            return result;
        }
        if (!unreadable.empty()) {
            return Deferred(unreadable);
        }
        std::error_code ec;
        const fs::path parent = fs::u8path(target).parent_path();
        if (!parent.empty()) {
            fs::create_directories(parent, ec); // a failure surfaces as the lock or the open failing
        }
        const std::string lockPath = target + ".init-lock";
        const std::string note = MakeLockNote();
        const LockResult locked = AcquireInitLock(lockPath, note, options);
        LOG_TRACE("cache.open: init-lock '%s': %s", lockPath.c_str(),
                  locked == LockResult::Acquired
                      ? "acquired"
                      : (locked == LockResult::TimedOut ? "timed out"
                                                        : (locked == LockResult::Aborted ? "aborted" : "not created")));
        if (locked == LockResult::Aborted) {
            result.Detail = "aborted";
            return result;
        }
        if (locked == LockResult::TimedOut) {
            // A live process is importing right now. Borrowing the file it is copying would leave this session's writes
            // in a file the next start never imports from (the target will exist), so this session waits it out with a
            // memory-only cache and the next start finds the published target.
            return Deferred("another Smatchet process is moving the cache");
        }
        if (locked != LockResult::Acquired) {
            return ImportWithoutLock(candidates, options);
        }
        ScopeExit releaseLock([lockPath, note]() { ReleaseInitLock(lockPath, note); });
        if (PathExists(target)) {
            return result; // lost the race before the lock: the winner's file stands
        }
        std::unique_ptr<FileLease> borrow;
        switch (FileLease::TryAcquire(target + ".borrowed", borrow)) {
        case FileLease::Result::InUse:
            // Another session works on the older file. A copy made now would miss what it queues from here on, and both
            // files would send what is queued already.
            return Deferred("another Smatchet process is working on the older cache file");
        case FileLease::Result::Unavailable:
            LOG_WARN("LocalCacheLocationMigration: '%s' takes no lock; two sessions may use an older cache at once",
                     target.c_str());
            break;
        case FileLease::Result::Held:
            break;
        }
        result = ImportUnderLock(target, candidates, options);
        if (result.Kind == LegacyCacheImportKind::UseLegacyThisSession) {
            result.BorrowLease = std::shared_ptr<FileLease>(std::move(borrow)); // taken before the init-lock goes
        }
        return result;
    } catch (const std::exception& ex) {
        LOG_ERROR("LocalCacheLocationMigration: the import failed: %s", ex.what());
        result.Kind = LegacyCacheImportKind::Deferred;
        result.Detail = ex.what();
    } catch (...) { // catch-all-ok: this runs on a worker and must never throw; the legacy files are untouched
        LOG_ERROR("LocalCacheLocationMigration: the import failed: unknown exception");
        result.Kind = LegacyCacheImportKind::Deferred;
        result.Detail = "unknown exception";
    }
    return result;
}

} // namespace persistence
} // namespace smatchet
