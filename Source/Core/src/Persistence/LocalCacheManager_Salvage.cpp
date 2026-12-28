// LocalCacheManager — copies the offline queues out of another database file into this one.
//
// The other file is a damaged cache that was just moved aside, or an older cache the location import could not read.
// Its queues hold the user's unsent writes. This is best effort and says so: a table that cannot be read in full, or
// whose shape does not match, is named in the recovery report instead of being silently dropped, and the report is
// stored so a later launch can still tell the user.
//
// All of one file's rows go in with ONE transaction that also stores the receipt (LocalCacheQueueCopy.h). A fault of
// this database (a full disk, a lock, an abort) rolls everything back and the file stays owed
// (LocalCacheManager_QueueCarryOver.cpp). The other file is read through a connection of its own, never attached: the
// first damaged page read inside a transaction makes SQLite refuse every later write of that connection.
// Runs inside the constructor, so it holds the connection guard already and never opens a RunTxn_.

#include "Logger.h"
#include "LocalCacheManagerInternal.h"
#include "PendingActionTypes.h"
#include "Persistence/LocalCacheLocationMigration.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "Persistence/SqliteOpenRecoveryPure.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = ghc::filesystem;

/// Every table that carries the user's unsent work, plus `cache_meta` (its flags describe those same rows). A new queue
/// table must be added here, or its rows are lost on a rebuild.
const char* const kSalvageTables[] = {
    "pending_creates", "pending_creates_dead", "pending_field_edits", "pending_field_edits_dead",
    "pending_actions", "pending_actions_dead", "cache_meta"};

/// Written by the salvage itself, after the copy, so the new record always wins over one copied from the old file.
constexpr const char* kRecoveryMetaKey = "last_corruption_recovery_v1";

/// How long the statements on one table of a working copy may run.
constexpr int kWorkingCopyBudgetMs = 15000;

struct ColumnInfo {
    std::string Name;
    bool NotNull = false;
    bool HasDefault = false;
    bool IsPrimaryKey = false;
};

/// Identifiers are spliced into SQL, so only plain ones are ever used.
bool IsPlainIdentifier(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!std::isalnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

std::string Quoted(const std::string& identifier) { return "\"" + identifier + "\""; }

std::vector<ColumnInfo> ReadColumns(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db,
                                    const std::string& table) {
    std::vector<ColumnInfo> columns;
    SQLite::Statement info(db, "PRAGMA main.table_info(" + Quoted(table) + ")");
    while (info.executeStep()) {
        ColumnInfo column;
        column.Name = info.getColumn(1).getString();
        column.NotNull = info.getColumn(3).getInt() != 0;
        column.HasDefault = !info.getColumn(4).isNull();
        column.IsPrimaryKey = info.getColumn(5).getInt() != 0;
        columns.push_back(column);
    }
    return columns;
}

bool ContainsColumn(const std::vector<ColumnInfo>& columns, const std::string& name) {
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].Name == name) {
            return true;
        }
    }
    return false;
}

/// The columns both files have and the new file can fill in. Empty when the shapes do not match: a column the new file
/// requires but the old one lacks would make every row fail.
bool SharedColumns(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, SQLite::Database& other,
                   const std::string& table, std::vector<std::string>& out) {
    const std::vector<ColumnInfo> mainColumns = ReadColumns(guard, db, table);
    const std::vector<ColumnInfo> oldColumns = ReadColumns(guard, other, table);
    for (std::size_t i = 0; i < mainColumns.size(); ++i) {
        const ColumnInfo& column = mainColumns[i];
        if (!IsPlainIdentifier(column.Name)) {
            return false;
        }
        if (ContainsColumn(oldColumns, column.Name)) {
            out.push_back(column.Name);
        } else if (column.NotNull && !column.HasDefault && !column.IsPrimaryKey) {
            return false;
        }
    }
    return !out.empty();
}

std::string JoinQuoted(const std::vector<std::string>& names) {
    std::string joined;
    for (std::size_t i = 0; i < names.size(); ++i) {
        joined += (i == 0 ? "" : ", ") + Quoted(names[i]);
    }
    return joined;
}

/// How the ids of one queue move on their way into this database, so that they never meet ids already used here. All
/// zero when the queue has never held a row here, which keeps the ids of a rebuilt cache as they were.
struct IdShift {
    std::int64_t Live = 0; ///< `id`, and `original_id` of the dead twin
    std::int64_t Dead = 0; ///< `dead_id`
    /// A row id above this is damage: adding a shift to one could overflow, and no id would be left after it.
    std::int64_t MaxId = smatchet::persistence::kMaxQueueNumber;
};

/// True when an error while reading the other file is damage in it. Anything else (memory, a lock, an unreadable disk)
/// is thrown on: the whole copy is undone and tried again later, not reported as rows that cannot be recovered.
bool IsReadDamage(const SQLite::Exception& ex) {
    switch (ex.getErrorCode()) {
    case SQLITE_INTERRUPT: // its StatementLimit: no queue takes that long, so its pages go round in a circle
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
    case SQLITE_ERROR: // its schema does not parse
    case SQLITE_FORMAT:
        return true;
    case SQLITE_IOERR:
        return ex.getExtendedErrorCode() == SQLITE_IOERR_SHORT_READ;
    default:
        return false;
    }
}

/// True when only this one row will not go in.
bool IsRowProblem(const SQLite::Exception& ex) {
    return ex.getErrorCode() == SQLITE_CONSTRAINT || ex.getErrorCode() == SQLITE_MISMATCH ||
           ex.getErrorCode() == SQLITE_TOOBIG;
}

/// Reads the markers of a damaged working copy without their index and gives them a new table: damage limited to the
/// index must not hide that another database took the rows.
void RebuildMarkers(SQLite::Database& working) {
    SQLite::Transaction txn(working);
    working.exec("ALTER TABLE cache_meta RENAME TO cache_meta_damaged");
    working.exec("CREATE TABLE cache_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    working.exec("INSERT OR IGNORE INTO cache_meta (key, value) SELECT key, value FROM cache_meta_damaged NOT INDEXED");
    txn.commit();
}

/// Settles the rows a third database was taking back from the working copy of `sourcePath`.
void ResolveLentInWorkingCopy(SQLite::Database& working, const std::string& sourcePath, const std::string& dbPath,
                              const std::atomic<bool>* abort) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            if (attempt > 0) {
                RebuildMarkers(working);
            }
            smatchet::persistence::ResolveLentQueues(working, dbPath, abort);
            return;
        } catch (const SQLite::Exception& ex) {
            if (!IsReadDamage(ex)) {
                throw;
            }
            LOG_WARN("LocalCacheManager: the markers of '%s' cannot be read (attempt %d): %s", sourcePath.c_str(),
                     attempt + 1, ex.what());
        }
    }
}

struct TableCopy {
    std::string Table;
    std::vector<std::string> Columns;
    std::string Select; ///< on the other file: the same columns, ids shifted
};

TableCopy PlanTableCopy(const std::string& table, const std::vector<std::string>& columns, const IdShift& shift) {
    TableCopy plan;
    plan.Table = table;
    plan.Columns = columns;
    std::string where;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const std::string quoted = Quoted(columns[i]);
        const bool isKey = columns[i] == "id" || columns[i] == "dead_id";
        const bool isLiveId = columns[i] == "id" || columns[i] == "original_id";
        const std::int64_t by = isLiveId ? shift.Live : columns[i] == "dead_id" ? shift.Dead : 0;
        plan.Select += (i == 0 ? "SELECT " : ", ") + (by == 0 ? quoted : quoted + " + " + std::to_string(by));
        if (isKey || isLiveId) {
            where += (where.empty() ? " WHERE " : " AND ") + ("(" + quoted + " IS NULL OR " + quoted) +
                     " <= " + std::to_string(shift.MaxId) + ")";
        }
        if (isKey) {
            where += " AND " + quoted + " > 0";
        }
    }
    if (table == "cache_meta" && shift.Live != 0) {
        // Receipts describe row ids of the other file, which have just changed.
        where = std::string(" WHERE \"key\" NOT LIKE '") + smatchet::persistence::kQueueReceiptPrefix + "%'";
    }
    plan.Select += " FROM main." + Quoted(table) + where;
    return plan;
}

/// Copies every row that can be read, and reports whether each one went in. A page that cannot be read ends the walk.
bool CopyRows(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db, SQLite::Database& other,
              const TableCopy& plan, std::int64_t& copied) {
    std::string placeholders;
    for (std::size_t i = 0; i < plan.Columns.size(); ++i) {
        placeholders += i == 0 ? "?" : ", ?";
    }
    SQLite::Statement insert(db, "INSERT OR IGNORE INTO main." + Quoted(plan.Table) + " (" + JoinQuoted(plan.Columns) +
                                     ") VALUES (" + placeholders + ")");
    SQLite::Statement select(other, plan.Select);
    bool complete = true;
    for (;;) {
        try {
            if (!select.executeStep()) {
                return complete;
            }
        } catch (const SQLite::Exception& ex) {
            if (!IsReadDamage(ex)) {
                throw;
            }
            LOG_WARN("LocalCacheManager: salvage of table %s stopped at a damaged page: %s", plan.Table.c_str(),
                     ex.what());
            return false; // everything after it is lost
        }
        (void)insert.tryReset(); // repeats the error of the row before, which is already counted
        insert.clearBindings();
        for (std::size_t i = 0; i < plan.Columns.size(); ++i) {
            smatchet::persistence::BindColumn(insert, static_cast<int>(i) + 1, select.getColumn(static_cast<int>(i)));
        }
        try {
            const int inserted = insert.exec();
            copied += inserted;
            complete = complete && inserted > 0; // OR IGNORE skips a damaged record without an error
        } catch (const SQLite::Exception& ex) {
            if (!IsRowProblem(ex)) {
                // Taken for damage over there, it would settle the debt.
                throw smatchet::persistence::OwnDatabaseError(
                    "storing a row in " + plan.Table + " failed: " + ex.what(), ex.getErrorCode());
            }
            complete = false; // this one row would not go in; the rest still can
        }
    }
}

/// Copies one table inside the caller's transaction. False when any of it could not be carried over; throws when this
/// database is what failed.
bool CopyTable(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, SQLite::Database& other,
               const std::string& table, const IdShift& shift, std::int64_t& copied) { // rows copied into `copied`
    try {
        if (!smatchet::persistence::IsPlainTable(other, table)) {
            return true; // an older file without this table has nothing to carry over
        }
        std::vector<std::string> columns;
        if (!SharedColumns(guard, db, other, table, columns)) {
            return false;
        }
        const bool complete = CopyRows(guard, db, other, PlanTableCopy(table, columns, shift), copied);
        if (table == "cache_meta") {
            return true; // a key this database already has keeps its own value
        }
        // The id bound leaves a damaged record out without an error, so the row count has the last word. Never counted
        // from an index, which can disagree with a damaged table.
        SQLite::Statement count(other, "SELECT COUNT(*) FROM main." + Quoted(table) + " NOT INDEXED WHERE 1");
        return complete && count.executeStep() && copied == count.getColumn(0).getInt64();
    } catch (const SQLite::Exception& ex) {
        if (!IsReadDamage(ex)) {
            throw;
        }
        LOG_WARN("LocalCacheManager: salvage of table %s failed: %s", table.c_str(), ex.what());
        return false;
    }
}

std::int64_t QueryId(const LocalCacheManager::ConnGuard& /*guard*/, SQLite::Database& db, const std::string& sql) {
    SQLite::Statement q(db, sql);
    return q.executeStep() ? q.getColumn(0).getInt64() : 0;
}

/// The highest id this database ever gave a row of the live table, as far as it can tell: a dead-letter row refers to
/// its live row by `original_id`, and sent rows are deleted, so the sequence is usually above any id still there.
std::int64_t HighestLiveId(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db,
                           const smatchet::persistence::QueueTablePair& pair) {
    const std::string live = pair.Live;
    return (std::max)(
        (std::max)(QueryId(guard, db, "SELECT COALESCE(MAX(id), 0) FROM main." + live),
                   QueryId(guard, db, std::string("SELECT COALESCE(MAX(original_id), 0) FROM main.") + pair.Dead)),
        QueryId(guard, db, "SELECT COALESCE(MAX(seq), 0) FROM main.sqlite_sequence WHERE name = '" + live + "'"));
}

/// The live queues are AUTOINCREMENT, and ids already handed out must never be handed out again. Raises each live
/// table's sequence to the highest id anywhere that names one of its rows, the other file's own sequence included.
void RaiseQueueSequences(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, SQLite::Database& other,
                         const smatchet::persistence::QueueIdShifts& shifts, std::int64_t maxId) {
    for (std::size_t i = 0; i < smatchet::persistence::kQueueTablePairCount; ++i) {
        const smatchet::persistence::QueueTablePair& pair = smatchet::persistence::kQueueTablePairs[i];
        std::int64_t highest = HighestLiveId(guard, db, pair);
        try {
            const std::int64_t old =
                QueryId(guard, other,
                        std::string("SELECT COALESCE(MAX(seq), 0) FROM main.sqlite_sequence WHERE name = '") +
                            pair.Live + "' AND seq <= " + std::to_string(maxId));
            highest = (std::max)(highest, old + shifts.at(pair.Live));
        } catch (const SQLite::Exception& ex) {
            if (!IsReadDamage(ex)) {
                throw;
            }
            // no sequence table in the old file, or it could not be read: the maxima above still hold
        }
        SQLite::Statement update(db, "UPDATE main.sqlite_sequence SET seq = ? WHERE name = ?");
        update.bind(1, highest);
        update.bind(2, pair.Live);
        if (update.exec() == 0 && highest > 0) {
            SQLite::Statement insert(db, "INSERT INTO main.sqlite_sequence (name, seq) VALUES (?, ?)");
            insert.bind(1, pair.Live);
            insert.bind(2, highest);
            insert.exec();
        }
    }
}

constexpr std::size_t kSalvageTableCount = sizeof(kSalvageTables) / sizeof(kSalvageTables[0]);

bool IsLiveQueueTable(const std::string& table) {
    for (std::size_t i = 0; i < smatchet::persistence::kQueueTablePairCount; ++i) {
        if (table == smatchet::persistence::kQueueTablePairs[i].Live) {
            return true;
        }
    }
    return false;
}

/// Opens the working copy, retrying once without its WAL (the WAL may be what is damaged). Null when it is not a
/// database; throws when it could not be tried.
std::unique_ptr<SQLite::Database> OpenWorkingCopy(const std::string& path, bool hadWal) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            std::unique_ptr<SQLite::Database> other = std::make_unique<SQLite::Database>(path, SQLite::OPEN_READWRITE);
            const smatchet::persistence::StatementLimit limit(*other, kWorkingCopyBudgetMs, nullptr);
            other->exec("PRAGMA trusted_schema = OFF");
            SQLite::Statement probe(*other, "SELECT COUNT(*) FROM sqlite_master WHERE 1"); // the first read decides
            probe.executeStep();
            return other;
        } catch (const SQLite::Exception& ex) {
            LOG_WARN("LocalCacheManager: the salvage copy does not open (%s)%s", ex.what(),
                     attempt == 0 && hadWal ? "; retrying without the WAL" : "");
            if (!IsReadDamage(ex)) {
                throw;
            }
        }
        if (!hadWal) {
            break;
        }
        std::error_code ec;
        fs::remove(fs::u8path(path + "-wal"), ec);
    }
    return nullptr;
}

/// Clears the flag of every row fix-up the other file never had, so the step runs again over the rows just copied.
/// `older`: an older build may have queued rows after a newer one ran the steps on that file, so its flags say nothing.
void ReopenRowFixes(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, SQLite::Database& other,
                    bool older) {
    for (const char* const flag : smatchet::persistence::kRowFixFlags) {
        bool theirs = false;
        try {
            theirs =
                !older && smatchet::persistence::IsPlainTable(other, "cache_meta") &&
                QueryId(guard, other, std::string("SELECT 1 FROM main.cache_meta WHERE key = '") + flag + "'") != 0;
        } catch (const SQLite::Exception& ex) {
            if (!IsReadDamage(ex)) {
                throw;
            }
        }
        if (!theirs) {
            db.exec(std::string("DELETE FROM main.cache_meta WHERE key = '") + flag + "'");
        }
    }
}

/// Copies every queue table that can be read, names those that did not come across whole, raises the sequences and
/// turns `sending` actions into `ambiguous`. Inside the caller's transaction.
void CopyAllSalvageTables(const LocalCacheManager::ConnGuard& guard, SQLite::Database& db, SQLite::Database& other,
                          bool withMeta, const std::function<bool()>& aborted, std::vector<std::string>& incomplete,
                          std::int64_t& queuedRows, smatchet::persistence::QueueIdShifts& shifts,
                          smatchet::persistence::StatementLimit& limit) {
    // Without its meta it is a file from elsewhere, whose ids are held to the limit of an import. This database's own
    // earlier file may hold ids that were shifted past that.
    const std::int64_t maxId =
        withMeta ? smatchet::persistence::kMaxQueueNumber : smatchet::persistence::kMaxImportedQueueId;
    bool shifted = false;
    std::map<std::string, IdShift> byTable;
    for (std::size_t i = 0; i < smatchet::persistence::kQueueTablePairCount; ++i) {
        const smatchet::persistence::QueueTablePair& pair = smatchet::persistence::kQueueTablePairs[i];
        IdShift shift;
        shift.MaxId = maxId;
        shift.Live = HighestLiveId(guard, db, pair);
        shift.Dead = QueryId(guard, db,
                             std::string("SELECT COALESCE(MAX(seq), 0) FROM main.sqlite_sequence WHERE "
                                         "name = '") +
                                 pair.Dead + "'");
        if (shift.Live > smatchet::persistence::kMaxQueueNumber ||
            shift.Dead > smatchet::persistence::kMaxQueueNumber) {
            throw std::runtime_error("this database has no ids left for the rows of another one"); // they stay owed
        }
        shifts[pair.Live] = shift.Live;
        byTable[pair.Live] = shift;
        byTable[pair.Dead] = shift;
        shifted = shifted || shift.Live != 0;
    }
    byTable["cache_meta"].Live = shifted ? 1 : 0; // only says whether the receipts in it still hold
    for (std::size_t i = 0; i < kSalvageTableCount; ++i) {
        const std::string table = kSalvageTables[i];
        if (aborted()) {
            throw std::runtime_error("the open was aborted");
        }
        if (table == "cache_meta" && !withMeta) {
            continue;
        }
        std::int64_t rows = 0;
        limit.Restart(); // a table that never ends must not cost the next one its rows
        const bool whole = CopyTable(guard, db, other, table, byTable[table], rows);
        LOG_TRACE("cache.db: salvage table %s: %lld row(s) copied, %s", table.c_str(), static_cast<long long>(rows),
                  whole ? "complete" : "incomplete");
        if (!whole) {
            incomplete.push_back(table);
        }
        if (IsLiveQueueTable(table)) {
            queuedRows += rows;
        }
    }
    if (aborted()) {
        throw std::runtime_error("the open was aborted"); // it also interrupts a read, which looks like damage
    }
    limit.Restart();
    ReopenRowFixes(guard, db, other, !withMeta);
    RaiseQueueSequences(guard, db, other, shifts, maxId);
    // A request that was `sending` when the file broke may or may not have reached the tracker, exactly as one found
    // `sending` on an ordinary open: it is checked before it is ever resent.
    SQLite::Statement ambiguous(
        db, "UPDATE pending_actions SET state = ?, claimed_by = '', claimed_at = 0 WHERE state = ? AND id > ?");
    ambiguous.bind(1, PendingActionState::kAmbiguous);
    ambiguous.bind(2, PendingActionState::kSending);
    ambiguous.bind(3, shifts["pending_actions"]);
    const int madeAmbiguous = ambiguous.exec();
    LOG_TRACE("cache.db: salvage fix-ups done: %d sending action(s) marked ambiguous", madeAmbiguous);
}

/// Moves the rows one earlier copy took to the failed list of `db`. Returns how many.
std::int64_t ParkRowsOf(SQLite::Database& db, const smatchet::persistence::QueueCopyRecord& copy,
                        const smatchet::persistence::QueueIdShifts& shifts) {
    std::int64_t parked = 0;
    for (std::size_t i = 0; i < smatchet::persistence::kQueueTablePairCount; ++i) {
        const smatchet::persistence::QueueTablePair& pair = smatchet::persistence::kQueueTablePairs[i];
        const auto rows = copy.Tables.find(pair.Live);
        const auto shift = shifts.find(pair.Live);
        if (rows != copy.Tables.end() && shift != shifts.end()) {
            parked += static_cast<std::int64_t>(
                smatchet::persistence::ParkCopiedRows(db, pair, rows->second, shift->second, copy.Target));
        }
    }
    return parked;
}

/// Puts `record` first in the older file's list and stores it.
bool AnnounceCopy(const std::string& source, const smatchet::persistence::QueueCopyRecord& record,
                  std::vector<smatchet::persistence::QueueCopyRecord> copies) {
    copies.insert(copies.begin(), record);
    std::string error;
    if (!smatchet::persistence::WriteQueueCopies(source, copies, error)) {
        LOG_WARN("LocalCacheManager: could not record beside '%s' that its queue was copied: %s", source.c_str(),
                 error.c_str());
        return false;
    }
    return true;
}

} // namespace

std::unique_ptr<LocalCacheManager::WorkingQueues>
LocalCacheManager::OpenWorkingQueues_(const std::string& workingPath,
                                      const smatchet::persistence::OwedQueueSource& source,
                                      const std::vector<smatchet::persistence::QueueCopyRecord>& noted, CarryRun& run,
                                      const std::atomic<bool>* abort) const {
    using smatchet::persistence::QueueCopyRecord;
    std::unique_ptr<WorkingQueues> queues = std::make_unique<WorkingQueues>();
    queues->Abort = abort;
    queues->Db = OpenWorkingCopy(workingPath, run.HadWal);
    LOG_TRACE("cache.db: salvage from '%s': working copy made (wal=%d), opened=%d", source.Main.c_str(),
              run.HadWal ? 1 : 0, queues->Db ? 1 : 0);
    if (!queues->Db) {
        run.Incomplete = AllSalvageTables();
        return queues;
    }
    queues->Limit = std::make_unique<smatchet::persistence::StatementLimit>(*queues->Db, kWorkingCopyBudgetMs, abort);
    const bool legacy = source.SourceKind == smatchet::persistence::OwedQueueSource::Kind::Legacy;
    // The records of a quarantined file stay beside the database that took its place.
    std::vector<QueueCopyRecord>& copies = queues->Copies;
    if (!smatchet::persistence::ReadQueueCopies(legacy ? source.Main : dbPath_, copies)) {
        return nullptr; // its rows may have been sent from somewhere else already
    }
    if (!legacy) {
        copies.erase(std::remove_if(copies.begin(), copies.end(),
                                    [&source](const QueueCopyRecord& copy) {
                                        return std::find(source.Copies.begin(), source.Copies.end(), copy.Token) ==
                                               source.Copies.end();
                                    }),
                     copies.end());
    }
    smatchet::persistence::AddMissingCopies(noted, copies);
    queues->Recorded = copies;
    smatchet::persistence::DropCopiesNeverMade(copies, abort);
    ResolveLentInWorkingCopy(*queues->Db, source.Main, dbPath_, abort);
    return queues;
}

LocalCacheManager::CarryOver
LocalCacheManager::CopyQueuesFromWorkingFile_(const ConnGuard& guard, WorkingQueues& queues,
                                              const smatchet::persistence::OwedQueueSource& source, CarryRun& run) {
    using smatchet::persistence::QueueCopyRecord;
    if (!queues.Db) {
        return CarryOver::Settled;
    }
    SQLite::Database& db = conn(guard);
    SQLite::Database& other = *queues.Db;
    smatchet::persistence::StatementLimit& limit = *queues.Limit;
    const bool legacy = source.SourceKind == smatchet::persistence::OwedQueueSource::Kind::Legacy;
    std::vector<QueueCopyRecord>& copies = queues.Copies;
    limit.Restart();
    QueueCopyRecord record;
    const std::vector<QueueCopyRecord> earlier = copies; // what stays noted beside the older file
    if (legacy) {
        smatchet::persistence::ForgetRowsTakenBefore(db, dbPath_, other, copies, record);
    }
    limit.Restart();
    bool announced = false;
    const smatchet::persistence::LocalCacheRecoveryReport before = recovery_;
    try {
        const smatchet::persistence::DurableCommits durable(db);
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        smatchet::persistence::QueueIdShifts shifts;
        if (smatchet::persistence::ReadQueueReceipt(db, source.Token, shifts)) {
            run.Recorded = true; // in a folder without file locks another process can have done it since the first look
            return CarryOver::Settled;
        }
        CopyAllSalvageTables(
            guard, db, other, !legacy,
            [&queues]() { return queues.Abort != nullptr && queues.Abort->load(std::memory_order_acquire); },
            run.Incomplete, run.QueuedRows, shifts, limit);
        if (legacy) {
            record.Token = source.Token;
            record.Target = dbPath_;
            const std::map<std::string, smatchet::persistence::CopiedQueueRows> taken = std::move(record.Tables);
            record.Tables = smatchet::persistence::DescribeQueueRows(db, shifts);
            for (auto& table : record.Tables) {
                const auto older = taken.find(table.first);
                table.second.AfterId = older == taken.end() ? 0 : older->second.AfterId;
            }
        }
        // Rows an even earlier copy took elsewhere may have been sent there: the user decides.
        for (const QueueCopyRecord& copy : copies) {
            run.ParkedRows += ParkRowsOf(db, copy, shifts);
            if (!copy.Continues) {
                break; // what came before it was settled when that copy was made
            }
        }
        run.QueuedRows -= run.ParkedRows;
        smatchet::persistence::WriteQueueReceipt(db, source.Token, shifts);
        if (legacy && !record.Tables.empty()) {
            smatchet::persistence::WriteQueueSource(db, record, source.Main); // told once this has committed
        }
        if (!legacy) {
            smatchet::persistence::MarkQueueCopiesSettled(db, queues.Recorded);
        }
        if (!run.OnRequest && (run.Damaged || !run.Incomplete.empty())) {
            RecordRecovery_(guard, source, run.Incomplete, run.QueuedRows); // stored with the receipt, or not at all
            run.Recorded = true;
        }
        announced = !record.Tables.empty() && AnnounceCopy(source.Main, record, earlier);
        if (!record.Tables.empty() && !announced && !smatchet::persistence::IsReadOnlyFolder(source.Main)) {
            // Without the record that file would send the same rows when it is used again.
            throw std::runtime_error("it could not be noted beside the older cache that its queue was copied");
        }
        try {
            txn.commit();
        } catch (const SQLite::Exception& ex) { // a full disk often shows only here
            throw smatchet::persistence::OwnDatabaseError(std::string("storing the queue failed: ") + ex.what(),
                                                          ex.getErrorCode());
        }
    } catch (...) {
        std::string error;
        if (announced && !smatchet::persistence::WriteQueueCopies(source.Main, earlier, error)) {
            LOG_WARN("LocalCacheManager: '%s' still announces a copy that was not made: %s", source.Main.c_str(),
                     error.c_str());
        }
        recovery_ = before;
        run.Recorded = false;
        throw;
    }
    if (announced) {
        record.Done = true;
        (void)AnnounceCopy(source.Main, record, earlier);
    }
    return CarryOver::Settled;
}

std::vector<std::string> LocalCacheManager::AllSalvageTables() {
    return std::vector<std::string>(kSalvageTables, kSalvageTables + kSalvageTableCount);
}

void LocalCacheManager::RecordRecovery_(const ConnGuard& guard, const smatchet::persistence::OwedQueueSource& source,
                                        const std::vector<std::string>& incomplete, std::int64_t queuedRows) {
    if (!recovery_.Rebuilt || recovery_.QuarantinedPath.empty()) {
        recovery_ = smatchet::persistence::LocalCacheRecoveryReport();
        recovery_.QuarantinedPath = source.Main;
        recovery_.Reason = source.Reason;
    }
    recovery_.Rebuilt = true;
    recovery_.WhenSec = static_cast<std::int64_t>(std::time(nullptr));
    recovery_.SalvageAttempted = true;
    recovery_.FromThisLaunch = true;
    recovery_.SalvagedRows += queuedRows;
    for (std::size_t i = 0; i < incomplete.size(); ++i) {
        if (std::find(recovery_.IncompleteTables.begin(), recovery_.IncompleteTables.end(), incomplete[i]) ==
            recovery_.IncompleteTables.end()) {
            recovery_.IncompleteTables.push_back(incomplete[i]);
            recovery_.QuarantinedPath = source.Main; // the file worth naming is the one that still holds something
        }
    }
    LOG_WARN("LocalCacheManager: salvaged %lld queued row(s) from the damaged cache kept at '%s', %zu table(s) "
             "incomplete",
             static_cast<long long>(queuedRows), source.Main.c_str(), incomplete.size());
    try {
        SQLite::Statement record(conn(guard), "INSERT OR REPLACE INTO cache_meta (key, value) VALUES (?, ?)");
        record.bind(1, kRecoveryMetaKey);
        record.bind(2, smatchet::persistence::EncodeRecoveryReport(recovery_));
        record.exec();
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheManager: the recovery record could not be stored: %s", ex.what());
    }
}

bool LocalCacheManager::ReadLastRecoveryReport(smatchet::persistence::LocalCacheRecoveryReport& out) {
    const ConnGuard guard(*this, "ReadLastRecoveryReport");
    SQLite::Statement q(conn(guard), "SELECT value FROM cache_meta WHERE key = ?");
    q.bind(1, kRecoveryMetaKey);
    if (!q.executeStep()) {
        return false;
    }
    return smatchet::persistence::DecodeRecoveryReport(q.getColumn(0).getString(), out);
}
