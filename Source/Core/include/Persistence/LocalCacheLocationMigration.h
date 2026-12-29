#pragma once

// LocalCacheLocationMigration — the one-time move of the local cache from where older builds left it (the process
// working directory, the runtime asset directory, the shared user-data directory) to the planned location
// (LocalCacheDbPathPure.h).
//
// The import never writes, moves or deletes the legacy file: it is opened read-only (with `trusted_schema` off), copied
// with SQLite's online backup into a temporary file next to the target, checked, and published with a rename that
// cannot replace an existing file. The first open of the target then moves the copied queue rows in the legacy file to
// its failed list, so that an older build started on it does not send them again (TellQueueSources). Every
// first creator of the target (an import, an empty start) holds `<target>.init-lock`, so two Smatchet processes
// starting together cannot both create it. When the copy cannot be made now the caller may open the legacy file itself
// for the session. It must then switch off the RebuildCorruptFile open option, so a corrupt file is never moved aside,
// and keep `BorrowLease` for as long as that file is open: another process must not import it meanwhile.
//
// An older file that exists but cannot be read (locked, damaged, no access) does not stop the start and is not
// forgotten: it goes on the target's owed list (LocalCacheQueueLedger.h) before the target is created, and the cache
// takes its queue over when it can. A source whose queue was copied gets a record beside it, so its rows are not sent
// twice when that file is used again. The states a stop can leave: docs/plans/active/local-cache-queue-survival.md.
//
// Worker thread only: it does file I/O and waits for locks.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace smatchet {
namespace persistence {

enum class LegacyCacheImportKind {
    NotNeeded,            ///< the target already exists, or another process won the race and published it
    Imported,             ///< the best legacy file was copied to the target
    CreatedEmpty,         ///< no legacy file exists; an empty target was created so later starts see it
    UseLegacyThisSession, ///< the copy could not be made now (a lock, a publish failure): open `OpenPath` instead
    LegacyUnreadable,     ///< no legacy file can be read: an empty target was created (under the lock) to start fresh
    Deferred ///< nothing was imported and the target must not be created this session (a lock that did not clear, an
             ///< I/O fault): open nothing durable; the next start tries again. `Detail` says why.
};

/// What probing one candidate (opened read-only) found.
struct LegacyCandidateInfo {
    std::string Path;
    std::int64_t PendingLive = 0; ///< rows in pending_creates + pending_field_edits + pending_actions
    std::int64_t TicketRows = 0;  ///< rows in tickets_v2 (or the legacy tickets table)
    std::int64_t MtimeSec = 0;
    std::string Error; ///< why it could not be read; empty when readable
    /// Another process holds a lock on it: the file may be perfectly good, and a later try can succeed.
    bool Busy = false;
    /// SQLite calls the file damaged.
    bool Damaged = false;
    /// Not one of ours (triggers, views, virtual tables): never read further, copied or borrowed.
    bool Foreign = false;
    /// Readable only as an unchanging file: a WAL-mode database in a folder this user cannot write to. It cannot be
    /// borrowed.
    bool ReadOnlyFolder = false;
};

struct LegacyCacheImportResult {
    LegacyCacheImportKind Kind = LegacyCacheImportKind::NotNeeded;
    /// The path the cache should open: the target, or (UseLegacyThisSession) the legacy file.
    std::string OpenPath;
    /// The file that was imported, or that is opened this session.
    std::string LegacyPath;
    /// Other legacy files that were not imported, for the user to be told about; never opened because they are here.
    /// The list beside the imported file can have named some of them, and nobody has looked at those.
    std::vector<std::string> OtherCandidates;
    /// The ones among them that went on the target's owed list.
    std::vector<std::string> OwedCandidates;
    std::string Detail;
    /// UseLegacyThisSession: keep it as long as the file is open.
    std::shared_ptr<void> BorrowLease;
};

struct LegacyCacheImportOptions {
    /// How long a read waits for a lock another process holds, and how long to wait for another importer's lock.
    int BusyBudgetMs = 2000;
    /// How long the statements on one older file may run before it counts as unreadable. A cache at the size limit
    /// takes a few seconds; a damaged one may have no end.
    int ReadBudgetMs = 30000;
    /// Checked between steps and while waiting: set to end the import at once.
    const std::atomic<bool>* Abort = nullptr;
    /// A legacy file larger than this is not a cache of ours: it is ignored (and listed), never copied or borrowed.
    std::uintmax_t MaxFileBytes = std::uintmax_t(2) * 1024u * 1024u * 1024u;
    /// An `init-lock` older than this is a crashed importer's and is reclaimed once.
    std::chrono::seconds StaleLockAge{120};
    /// Test seam, called with "copy" after each part of the copy, with "ask" before other databases are asked and with
    /// "stamp" before the copy is stamped.
    std::function<void(const char* step)> AtStepForTest;
    /// Test seam, called after the temporary copy is verified and before it is published.
    std::function<void()> BeforePublishForTest;
    /// Test seam replacing the no-replace rename: returns 0 on success, else an errno-style code (EEXIST = lost the
    /// race).
    std::function<int(const std::string& from, const std::string& to)> PublishForTest;
};

/// Probe one legacy candidate read-only. Never throws.
LegacyCandidateInfo ProbeLegacyCandidate(const std::string& path, int busyBudgetMs,
                                         const std::atomic<bool>* abort = nullptr, int readBudgetMs = 30000);

/// Finishes a repair of the older cache `path` that a stop cut short: until then its queues are in the damaged file
/// that was moved aside. True when there was nothing to finish, or it is done; false, with `why`, when it has to be
/// tried again later. Changes nothing when `path` holds a file that cannot be read or is not a cache. Never throws.
bool FinishRepairOf(const std::string& path, const std::atomic<bool>* abort, std::string& why);

/// Import the best of `candidates` to `target` if `target` does not exist yet. Never throws.
LegacyCacheImportResult ImportLegacyLocalCacheIfNeeded(const std::string& target,
                                                       const std::vector<std::string>& candidates,
                                                       const LegacyCacheImportOptions& options);

enum class LegacyWorkingCopy {
    Clean,   ///< a verified copy
    Damaged, ///< a copy as it is, with whatever can still be read in it
    NotNow,  ///< locked, no access, aborted: ask again later
    Unusable ///< gone, or not a cache of ours
};

/// True when the folder of `path` takes no file from this user (permissions or a read-only volume): a database in it
/// cannot be used as a live cache.
bool IsReadOnlyFolder(const std::string& path);

/// Copies the older cache at `source` to `working` (which must not exist) so its queue can be read from there. The
/// source is never written. `hadWal` says whether `working` has a WAL. On any other outcome `why` says why.
LegacyWorkingCopy CopyLegacyCacheForQueues(const std::string& source, const std::string& working,
                                           const LegacyCacheImportOptions& options, bool& hadWal, std::string& why);

} // namespace persistence
} // namespace smatchet
