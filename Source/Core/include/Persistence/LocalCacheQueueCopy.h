#pragma once

// LocalCacheQueueCopy — the SQLite half of moving queue rows between database files exactly once (the state files are
// LocalCacheQueueLedger.h, the state table is docs/plans/active/local-cache-queue-survival.md).
//
// These functions work on a connection the caller owns: the import's own connections, or the cache's `db_` while the
// constructor holds its ConnGuard. Worker thread only.

#include "Persistence/LocalCacheQueueLedger.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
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

/// Binds a value read from another database as it is.
void BindColumn(SQLite::Statement& insert, int index, const SQLite::Column& column);

/// True for an ordinary table of that name in the main schema (not a view, not a virtual table).
bool IsPlainTable(SQLite::Database& db, const std::string& table);
/// True when the file holds anything but ordinary tables and indexes (a trigger, a view, a virtual table). The cache
/// never has one, and one in a file we would adopt would run on every later write.
bool HoldsForeignSchema(SQLite::Database& db);

/// True when the rollback journal beside `dbPath` names a further file, is no regular file or cannot be read. SQLite
/// writes the former only for a transaction over several attached databases, which no version of this app makes: such a
/// database is not opened for writing.
bool JournalNamesAnotherFile(const std::string& dbPath);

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
void DropCopiesNeverMade(std::vector<QueueCopyRecord>& copies);

/// Called on every open of `dbPath`, after its schema is up to date. When queue rows of this file were copied to
/// another database earlier, decides what they are now:
///   sent or discarded there            dropped here
///   waiting there, nobody uses it      brought back, then removed there
///   waiting there, in use right now    dropped here: that database has them and sends them
///   unknown (it is gone or unreadable) moved to the failed list
/// Records named in `held` are about a damaged file that still has to be salvaged; they stay. Throws when a database
/// error or a lock stops it; the state file then stays and the next open repeats it.
void ResolveQueueCopies(SQLite::Database& db, const std::string& dbPath, const std::vector<std::string>& held);

/// Notes in `db` that rows named by `copies` were dealt with while they were carried over: their records then say
/// nothing more, wherever the process stops. Part of the caller's transaction.
void MarkQueueCopiesSettled(SQLite::Database& db, const std::vector<QueueCopyRecord>& copies);

/// Called on every open, and on a copy of a database before its rows are used: settles rows that another database had
/// begun to take back from `db` when the process stopped. They are removed if it has them, kept if it does not, and
/// moved to the failed list if it cannot say. Throws when a lock stops it.
void ResolveLentQueues(SQLite::Database& db, const std::string& dbPath);

/// Stores in the copy `db` which file it was made of, so that its first open can note "done" beside that file when the
/// importing process did not get to it. Part of the caller's transaction, if one is open.
void WriteQueueSource(SQLite::Database& db, const std::string& token, const std::string& sourcePath);
void ConfirmQueueSources(SQLite::Database& db, const std::string& dbPath);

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
