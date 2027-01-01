#pragma once

// LocalCacheQueueCopy — the SQLite half of moving queue rows between database files exactly once (the state files are
// LocalCacheQueueLedger.h, the state table is docs/plans/active/local-cache-queue-survival.md).
//
// These functions work on a connection the caller owns: the import's own connections, or the cache's `db_` while the
// constructor holds its ConnGuard. Worker thread only.

#include "Persistence/LocalCacheQueueLedger.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace SQLite {
class Column;
class Database;
class Statement;
} // namespace SQLite
struct sqlite3_file;

namespace smatchet {
namespace persistence {

struct QueueTablePair {
    const char* Live;
    const char* Dead;
};
/// Every live queue with its dead-letter twin. A new queue table must be added here and to `kSalvageTables`.
constexpr QueueTablePair kQueueTablePairs[] = {{"pending_creates", "pending_creates_dead"},
                                               {"pending_field_edits", "pending_field_edits_dead"},
                                               {"pending_actions", "pending_actions_dead"}};
constexpr std::size_t kQueueTablePairCount = sizeof(kQueueTablePairs) / sizeof(kQueueTablePairs[0]);

/// `cache_meta` keys of the receipts below; they describe one database's row ids and are only valid in that database.
constexpr const char* kQueueReceiptPrefix = "queue_carried:";

/// How far the ids of each live queue table were shifted when its rows were copied (0 for a whole-file copy).
using QueueIdShifts = std::map<std::string, std::int64_t>;

/// Commits made inside the scope reach the disk before they return (`synchronous=FULL`), so a state file may be changed
/// right after one. The cache's own NORMAL can lose the last commit to a power loss.
class DurableCommits {
  public:
    explicit DurableCommits(SQLite::Database& db);
    ~DurableCommits();
    DurableCommits(const DurableCommits&) = delete;
    DurableCommits& operator=(const DurableCommits&) = delete;

  private:
    SQLite::Database& db_;
};

/// The app's own database failed, not the file being read. No SQLite::Exception, so nobody takes it for damage there.
class OwnDatabaseError : public std::runtime_error {
  public:
    OwnDatabaseError(const std::string& what, int code) : std::runtime_error(what), Code(code) {}
    const int Code; ///< SQLite's
};

/// `cache_meta` flags of the one-time steps that bring queued rows to the current keys. They say what was done to the
/// rows of one file; for rows that came from a file an older version can still write to they prove nothing.
/// `legacy_project_swept_v1` is not one of them: every published version runs that step on its own rows, and running it
/// again would move this app's valid creates without a project to the failed list.
constexpr const char* kRowFixFlags[] = {"pending_queue_backend_key_stamp_v1", "cache_identity_rekey_v1"};

/// Clears them, so that the next open runs the steps again. Rows that already have the current keys stay as they are.
void ForgetRowFixes(SQLite::Database& db);

/// Interrupts the statements of a connection (SQLITE_INTERRUPT) once `budgetMs` is used up or `*abort` is true. A
/// database from elsewhere can hold a table whose pages lead back to each other, which has no last row. Set it before
/// the first statement; it must not outlive the connection.
class StatementLimit {
  public:
    StatementLimit(SQLite::Database& db, int budgetMs, const std::atomic<bool>* abort);
    ~StatementLimit();
    StatementLimit(const StatementLimit&) = delete;
    StatementLimit& operator=(const StatementLimit&) = delete;
    /// Gives the next step the whole budget again.
    void Restart();

  private:
    static int Check(void* self);
    SQLite::Database& db_;
    const std::chrono::milliseconds budget_;
    const std::atomic<bool>* const abort_;
    std::chrono::steady_clock::time_point deadline_;
};

/// Binds a value read from another database as it is.
void BindColumn(SQLite::Statement& insert, int index, const SQLite::Column& column);

/// True for an ordinary table of that name in the main schema (not a view, not a virtual table).
bool IsPlainTable(SQLite::Database& db, const std::string& table);

/// True when the file holds anything the schema of the cache does not use: a trigger, a view, a virtual table, a
/// constraint, a computed column, a default or index with an expression, a collation, a unique index, a name in
/// capitals. In a file we would adopt it would run, or drop rows, on every later write.
bool HoldsForeignSchema(SQLite::Database& db);

/// True when a side file of `dbPath` is no regular file, or its rollback journal names a further one or cannot be read.
/// SQLite writes the former only for a transaction over several attached databases, which no version of this app makes:
/// such a database is not opened for writing.
bool JournalNamesAnotherFile(const std::string& dbPath);

/// True when `dbPath` is empty and a WAL with content is beside it, or when that cannot be told. SQLite writes the
/// first page of a database before it makes a WAL, so the WAL is what a move of an older database left; it can hold
/// queued changes, and SQLite deletes it at the first read, even of a read-only connection.
bool WalBesideEmptyDatabase(const std::string& dbPath);

/// The highest row id taken over from another file. No queue gets near it, and it leaves the ids given afterwards, and
/// those of further files, far below kMaxQueueNumber.
constexpr std::int64_t kMaxImportedQueueId = std::int64_t(1) << 40;

/// True when a queue table of `db` holds an id outside [1, kMaxImportedQueueId], or has handed one out: no id this app
/// gives is there, and rows of another file could not be numbered after it.
bool HoldsImpossibleQueueIds(SQLite::Database& db);

/// What identifies the queue rows now in `db` whose ids lie above `shifts`, by their live table; a table without any is
/// left out. The failed rows count by the live id they had: they move, and must be found again, with the live ones.
std::map<std::string, CopiedQueueRows> DescribeQueueRows(SQLite::Database& db, const QueueIdShifts& shifts);

/// Stores "the rows of copy `token` are in this database" in `cache_meta` (created when an old file has none). Part of
/// the caller's transaction, if one is open.
void WriteQueueReceipt(SQLite::Database& db, const std::string& token, const QueueIdShifts& shifts);
bool ReadQueueReceipt(SQLite::Database& db, const std::string& token, QueueIdShifts& shifts);

/// Moves the rows of `pair` with an id in (`shift`, `shift` + MaxId] that are not newer than `rows` to the failed list,
/// saying that they may already have been sent from `otherDatabase`. Returns the rows moved. Part of the caller's
/// transaction.
std::int64_t ParkCopiedRows(SQLite::Database& db, const QueueTablePair& pair, const CopiedQueueRows& rows,
                            std::int64_t shift, const std::string& otherDatabase);

/// Settles the announced copies of `copies` that are not marked done: one that was never made is removed, one that was
/// made, or whose target cannot tell, is kept as done. Call it before a new record goes in front of the list.
void DropCopiesNeverMade(std::vector<QueueCopyRecord>& copies, const std::atomic<bool>* abort = nullptr);

/// Called on every open of `dbPath`, after its schema is up to date. When queue rows of this file were copied to
/// another database earlier, decides what they are now:
///   sent or discarded there            dropped here
///   waiting there, nobody uses it      brought back, then removed there
///   waiting there, in use right now    dropped here: that database has them and sends them
///   unknown (it is gone or unreadable) moved to the failed list
/// Records named in `held` are about a damaged file that still has to be salvaged; they stay. Throws when a database
/// error or a lock stops it; the state file then stays and the next open repeats it.
void ResolveQueueCopies(SQLite::Database& db, const std::string& dbPath, const std::vector<std::string>& held,
                        const std::atomic<bool>* abort = nullptr, int askingBudgetMs = 15000);

/// Notes in `db` that rows named by `copies` were dealt with while they were carried over: their records then say
/// nothing more, wherever the process stops. Part of the caller's transaction.
void MarkQueueCopiesSettled(SQLite::Database& db, const std::vector<QueueCopyRecord>& copies);

/// Called on every open, and on a copy of a database before its rows are used: settles rows that another database had
/// begun to take back from `db` when the process stopped. They are removed if it has them, kept if it does not, and
/// moved to the failed list if it cannot say. Throws when a lock stops it.
/// Throws std::runtime_error when `abort` was set meanwhile.
void ResolveLentQueues(SQLite::Database& db, const std::string& dbPath, const std::atomic<bool>* abort = nullptr);

/// Removes every marker ResolveLentQueues reads, from a file about to become this app's own.
void DropLentMarkers(SQLite::Database& db);

/// Stores in `db` which rows of which file `copy` gave it, until that file has been told (TellQueueSources). Part of
/// the caller's transaction, if one is open.
void WriteQueueSource(SQLite::Database& db, const QueueCopyRecord& copy, const std::string& sourcePath);

/// Removes the notes of WriteQueueSource from a file taken over as a whole, except those that name one of `allowed` and
/// that the record beside that file bears out: the file may come from elsewhere, and a note makes this app change the
/// file it names.
void KeepQueueSources(SQLite::Database& db, const std::vector<std::string>& allowed);

/// The copies `db` made of the file `path`, from its own notes: in a read-only folder no record could be left.
std::vector<QueueCopyRecord> CopiesNotedIn(SQLite::Database& db, const std::string& dbPath, const std::string& path);

/// Puts those of `noted` that the records read beside the file do not have in front of them.
void AddMissingCopies(const std::vector<QueueCopyRecord>& noted, std::vector<QueueCopyRecord>& copies);

/// The error text of a row moved to the failed list of the older file it was copied from; `{path}` is this database.
constexpr const char* kHandedOverNote =
    "A newer version of Smatchet took this change over into the database '{path}' and sends it from there. Restore it "
    "here only if you do not use that version any more, and check the tracker first.";

/// An older cache file opened to be changed, with every other connection kept out until this object goes.
class OlderFile {
    struct Key {
        explicit Key() {}
    };

  public:
    static constexpr int kOlderFileBudgetMs = 15000;
    /// Throws an SQLite::Exception when the file is in use (SQLITE_BUSY after `waitMs`) or cannot be written, and
    /// std::runtime_error when it is not a cache of ours.
    static std::unique_ptr<OlderFile> Open(const std::string& path, int waitMs, const std::atomic<bool>* abort,
                                           int budgetMs = kOlderFileBudgetMs);
    OlderFile(Key, const std::string& path, std::unique_ptr<SQLite::Database> db, const std::atomic<bool>* abort,
              int budgetMs);
    ~OlderFile();
    OlderFile(const OlderFile&) = delete;
    OlderFile& operator=(const OlderFile&) = delete;
    const std::string Path;
    SQLite::Database& Db() { return *db_; }
    /// Gives the next step the whole time budget again.
    void Restart() { limit_.Restart(); }

  private:
    std::unique_ptr<SQLite::Database> db_;
    StatementLimit limit_;
};

struct TellOutcome {
    std::vector<std::string> NotTold; ///< still list rows that are in this database; asked again at the next open
    std::string InUse;                ///< another process has this one open while rows of it wait here
    int OwnError = 0;                 ///< SQLite's code when `db` itself could not be changed, else 0
};

struct TellRequest {
    std::string NoteTemplate;         ///< kHandedOverNote in the user's language, or empty
    std::vector<std::string> Planned; ///< the older places of the cache: looked at on any network share
    /// Asks no other file than this one, for a caller that holds the connection.
    std::string Only;
    OlderFile* Held = nullptr; ///< an older file that is open already
    const std::atomic<bool>* Abort = nullptr;
};

/// Called on every open of `db`, before anything is sent from it. The rows a file gave to `db` are moved to that file's
/// failed list, because an older build started on it does not know that they were copied and would send them again.
/// Rows it dealt with since the copy go to the failed list of `db`.
TellOutcome TellQueueSources(SQLite::Database& db, const std::string& dbPath, const TellRequest& request);

/// How many live queue rows of the older file `path` no copy ever took: an older build queued them there, and nothing
/// but that build sends them. `noted` are the copies only this database knows of (CopiesNotedIn). 0 while another
/// process has the file open, kUnknownRows when it cannot be read. Touches no connection of the caller.
constexpr std::int64_t kUnknownRows = -1;
std::int64_t CountUntakenRows(const std::string& dbPath, const std::string& path,
                              const std::vector<QueueCopyRecord>& noted, const std::atomic<bool>* abort);

/// Removes from `working`, a copy of the older file, the rows that `db` took from that file before (its receipts say
/// which), and takes their records off the front of `copies`. `record` is then about the rows that are left.
void ForgetRowsTakenBefore(SQLite::Database& db, const std::string& dbPath, SQLite::Database& working,
                           std::vector<QueueCopyRecord>& copies, QueueCopyRecord& record);

/// The size and times of a database file and its side files: equal before and after means nobody wrote it.
struct DatabaseFingerprint {
    std::vector<std::int64_t> Values;
    bool operator==(const DatabaseFingerprint& other) const { return Values == other.Values; }
};
DatabaseFingerprint FingerprintOf(const std::string& path);

/// Keeps every other connection, of any process and any version of Smatchet, out of a database file: SQLite's own
/// exclusive lock, taken without reading or writing the file. A WAL-mode connection holds a shared lock for as long as
/// it is open, so an idle session is noticed too.
class SoleUse {
    struct Key {
        explicit Key() {}
    };

  public:
    enum class Result {
        Held,
        InUse,      ///< somebody has the file open
        Unavailable ///< this user cannot lock the file, and so cannot write it either
    };
    static Result TryAcquire(const std::string& path, int waitMs, std::unique_ptr<SoleUse>& out);
    SoleUse(Key, std::unique_ptr<SQLite::Database> db, sqlite3_file* file);
    ~SoleUse();
    SoleUse(const SoleUse&) = delete;
    SoleUse& operator=(const SoleUse&) = delete;

  private:
    std::unique_ptr<SQLite::Database> db_;
    sqlite3_file* file_;
};

} // namespace persistence
} // namespace smatchet
