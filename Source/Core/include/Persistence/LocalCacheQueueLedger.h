#pragma once

// LocalCacheQueueLedger — the small state files that make moving the offline queues between database files safe to
// interrupt. A queued write must survive every stop of a rebuild, a repair or an import, and must be sent once; the
// states and what each start does about them are listed in docs/plans/active/local-cache-queue-survival.md.
//
//   <db>.queue-owed      which files still hold queues that `<db>` has to take over: a damaged file that was moved
//                        aside (written BEFORE the move) or an older cache the import could not read. An entry goes
//                        away only after the transaction that copied its rows has committed.
//   <db>.queue-copied    written beside a file whose queue rows were copied into another database: which database, and
//                        which rows. When that file is opened again its copied rows are not simply sent a second time.
//   <db>.borrowed        an OS lock held while a session works on an older file because `<db>` could not be created
//                        yet: another process must not import that file meanwhile.
//
// A state file names other files, so it is as untrusted as a database found in the same folder: on POSIX one that
// another user owns counts as missing, and the paths, ids and suffixes in it are checked before anything uses them.
//
// No SQLite here. Worker thread only (file I/O).

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace smatchet {
namespace persistence {

/// One file whose queue rows `<db>` still has to take over.
struct OwedQueueSource {
    enum class Kind { Quarantine, Legacy };
    Kind SourceKind = Kind::Quarantine;
    /// Names this debt. The receipt the target stores with the copied rows carries it, so a repeat is recognised.
    std::string Token;
    /// The database file (UTF-8) and its WAL.
    std::string Main;
    std::string Wal;
    std::string Reason;
    /// Tokens of the copy records (ReadQueueCopies) that speak about rows of this file and not about those of the
    /// database that took its place. Only a quarantined file has any.
    std::vector<std::string> Copies;
};

/// The copied rows of one queue table and of its failed list, as they were in the SOURCE file.
struct CopiedQueueRows {
    /// Rows up to this id are not meant: an older record speaks about them (QueueCopyRecord::Continues).
    std::int64_t AfterId = 0;
    std::int64_t MaxId = 0;
    /// Newest `created_at` among them (0 when the table has none): a file recreated later starts its ids again, and its
    /// new rows must not be mistaken for the copied ones.
    std::int64_t MaxCreatedAt = 0;
};

/// "The queue rows of this file were copied to `Target`."
struct QueueCopyRecord {
    std::string Token;
    /// Absolute. Empty when the state file named a path that is not followed (relative, a device, another network
    /// share): that database then cannot be asked.
    std::string Target;
    /// False from before the copy is published until it is: if the target has no receipt then, the copy never happened.
    bool Done = false;
    /// The same database had taken rows of this file before: this record is only about the later ones, and the next
    /// record in the list still counts.
    bool Continues = false;
    std::map<std::string, CopiedQueueRows> Tables; ///< by live queue table name
};

/// A name no other copy ever used, on this machine or another.
std::string NewQueueToken();

std::string OwedQueuesPath(const std::string& dbPath);
std::string QueueCopiedPath(const std::string& dbPath);

/// False only when the file exists and could not be read just now (`out` is empty then). A missing file is an empty
/// list; a malformed one is logged and read as empty.
bool ReadOwedQueues(const std::string& dbPath, std::vector<OwedQueueSource>& out);
/// Replaces the list, durably. An empty list removes the file. False (with `error`) when it could not be stored.
/// Quarantine entries must name files that start with `dbPath`: only their suffix is stored.
bool WriteOwedQueues(const std::string& dbPath, const std::vector<OwedQueueSource>& owed, std::string& error);

/// True when `target`, read from a state file beside `sourcePath`, may be looked at: absolute, without control
/// characters, and on a network share only when `sourcePath` is on that share (merely asking whether a file exists
/// there signs in to the server).
bool IsFollowableTarget(const std::string& target, const std::string& sourcePath);

/// Row ids, id shifts and times in a state file or a receipt lie in [0, kMaxQueueNumber]: sums of them cannot overflow.
constexpr std::int64_t kMaxQueueNumber = (std::int64_t(1) << 53) - 1;

/// `%XX` form of a path for JSON text, and back.
std::string EncodeLedgerPath(const std::string& path);
std::string DecodeLedgerPath(const std::string& text);

/// Copies the bytes of the regular file `from` to `to`, which must not exist and is readable by the current user only.
/// Follows no link and never waits on a FIFO. A failed copy leaves no file.
bool CopyFilePrivately(const std::string& from, const std::string& to, std::string& error);

/// The copies recorded for `sourcePath`, newest first. Same contract as ReadOwedQueues.
bool ReadQueueCopies(const std::string& sourcePath, std::vector<QueueCopyRecord>& out);
bool WriteQueueCopies(const std::string& sourcePath, const std::vector<QueueCopyRecord>& copies, std::string& error);
/// One record as text, and back. `beside` is the database it is read for, as for ReadQueueCopies.
std::string EncodeQueueCopy(const QueueCopyRecord& copy);
bool DecodeQueueCopy(const std::string& text, const std::string& beside, QueueCopyRecord& out);
/// Notes that the announced copy `token` was made. False when that is still not stored: until then only the copy's own
/// receipt says so, and the copy repeats this when it is opened.
bool MarkQueueCopyDone(const std::string& sourcePath, const std::string& token);

/// An exclusive lock on a small file, held for the object's lifetime and dropped by the OS when the process dies. Two
/// leases on one path exclude each other within a process too. The file is removed on release.
class FileLease {
    struct Key {
        explicit Key() {}
    };

  public:
    enum class Result {
        Held,
        InUse,      ///< someone else holds it
        Unavailable ///< the lock file cannot be made or this filesystem has no locks
    };
    static Result TryAcquire(const std::string& path, std::unique_ptr<FileLease>& out);
#if defined(_WIN32)
    FileLease(Key, void* handle) : handle_(handle) {}
#else
    FileLease(Key, int fd, const std::string& path) : fd_(fd), path_(path) {}
#endif
    ~FileLease();
    FileLease(const FileLease&) = delete;
    FileLease& operator=(const FileLease&) = delete;

  private:
#if defined(_WIN32)
    void* handle_;
#else
    int fd_;
    std::string path_;
#endif
};

} // namespace persistence
} // namespace smatchet
