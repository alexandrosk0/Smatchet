#include "Persistence/LocalCacheQueueCopy.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "PendingActionTypes.h"
#include "Persistence/LocalCacheDbPathPure.h"
#include "Persistence/LocalCacheManager.h" // HasOtherTableShapes
#include "LocalCacheQueueCopyInternal.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <exception>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace smatchet {
namespace persistence {

namespace fs = ghc::filesystem;

namespace queue_detail {

std::vector<std::string> ColumnNames(SQLite::Database& db, const std::string& table) {
    std::vector<std::string> names;
    SQLite::Statement info(db, "PRAGMA main.table_info(\"" + table + "\")");
    while (info.executeStep()) {
        names.push_back(info.getColumn(1).getString());
    }
    return names;
}

bool Contains(const std::vector<std::string>& names, const std::string& name) {
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (names[i] == name) {
            return true;
        }
    }
    return false;
}

std::string Join(const std::vector<std::string>& parts) {
    std::string joined;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        joined += (i == 0 ? "" : ", ") + parts[i];
    }
    return joined;
}

std::string Quoted(const std::string& name) { return "\"" + name + "\""; }

/// Names that can be spliced into SQL. A column of any other name is not one of the cache's.
bool IsPlainName(const std::string& name) {
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!std::isalnum(c) && c != '_') {
            return false;
        }
    }
    return !name.empty();
}

/// The condition for a table's copied rows. `idColumn` is `id`, or `original_id` in a dead table.
std::string CopiedRowsWhere(const char* idColumn, const CopiedQueueRows& rows, std::int64_t shift, bool checkCreated) {
    std::string where = std::string(idColumn) + " > " + std::to_string(shift + rows.AfterId) + " AND " + idColumn +
                        " <= " + std::to_string(shift + rows.MaxId);
    if (checkCreated && rows.MaxCreatedAt > 0) {
        where += " AND created_at <= " + std::to_string(rows.MaxCreatedAt);
    }
    return where;
}

bool HasMeta(SQLite::Database& db, const std::string& key) {
    SQLite::Statement q(db, "SELECT 1 FROM cache_meta WHERE key = ?");
    q.bind(1, key);
    return q.executeStep();
}

void SetMeta(SQLite::Database& db, const std::string& key, const std::string& value) {
    SQLite::Statement insert(db, "INSERT OR REPLACE INTO cache_meta (key, value) VALUES (?, ?)");
    insert.bind(1, key);
    insert.bind(2, value);
    insert.exec();
}

void DeleteMeta(SQLite::Database& db, const std::string& key) {
    SQLite::Statement erase(db, "DELETE FROM cache_meta WHERE key = ?");
    erase.bind(1, key);
    erase.exec();
}

constexpr std::size_t kMaxMarkers = 256;

/// Every `cache_meta` entry whose key starts with `prefix`, by the rest of its key. Bounded: each one costs file
/// checks, this app leaves one or two, and the file may come from elsewhere.
std::map<std::string, std::string> MetaWithPrefix(SQLite::Database& db, const std::string& prefix) {
    std::map<std::string, std::string> found;
    std::string end = prefix;
    ++end[end.size() - 1]; // the first key after all of them: ':' becomes ';'
    SQLite::Statement q(db, std::string("SELECT key, value FROM cache_meta WHERE key >= ? AND key < ? ") +
                                "AND length(CAST(value AS BLOB)) <= 65536 LIMIT " + std::to_string(kMaxMarkers));
    q.bind(1, prefix);
    q.bind(2, end);
    while (q.executeStep()) {
        found[q.getColumn(0).getString().substr(prefix.size())] = q.getColumn(1).getString();
    }
    return found;
}

bool IsMissing(const std::string& path) {
    std::error_code ec;
    return fs::symlink_status(fs::u8path(path), ec).type() == fs::file_type::not_found;
}

bool IsBusy(const SQLite::Exception& ex) {
    return ex.getErrorCode() == SQLITE_BUSY || ex.getErrorCode() == SQLITE_LOCKED;
}

/// The other database is only touched when it is a regular file of the current user.
bool IsOwnRegularFile(const std::string& path) {
    std::error_code ec;
    if (fs::symlink_status(fs::u8path(path), ec).type() != fs::file_type::regular) {
        return false;
    }
#if !defined(_WIN32)
    struct stat info;
    if (::lstat(path.c_str(), &info) != 0 || info.st_uid != ::geteuid()) {
        return false;
    }
#endif
    return true;
}

const char* WhyNotOpened(const std::string& path) {
    if (!IsOwnRegularFile(path)) {
        return "it is not a regular file of this user";
    }
    if (JournalNamesAnotherFile(path)) {
        return "a side file of it (-journal, -wal or -shm) is not one that SQLite wrote";
    }
    if (WalBesideEmptyDatabase(path)) {
        return "it is empty, and the write-ahead log beside it belongs to a database that was moved away";
    }
    return nullptr;
}

const CopiedQueueRows* RowsOf(const QueueCopyRecord& record, const char* table) {
    const std::map<std::string, CopiedQueueRows>::const_iterator rows = record.Tables.find(table);
    return rows == record.Tables.end() ? nullptr : &rows->second;
}

/// The failed rows go with the live ones: left here too, the user could send both.
void DropFailedRows(SQLite::Database& db, const QueueTablePair& pair, const CopiedQueueRows* rows, std::int64_t shift,
                    bool checkCreated) {
    if (rows != nullptr && IsPlainTable(db, pair.Dead)) {
        db.exec(std::string("DELETE FROM ") + pair.Dead + " WHERE " +
                CopiedRowsWhere("original_id", *rows, shift, checkCreated));
    }
}

/// Moves the rows of `pair` that match `where` to the failed list, with `note` as their error.
std::int64_t MoveToFailedList(SQLite::Database& db, const QueueTablePair& pair, const std::string& where,
                              const std::string& note) {
    const std::vector<std::string> live = ColumnNames(db, pair.Live);
    const std::vector<std::string> dead = ColumnNames(db, pair.Dead);
    std::vector<std::string> into;
    std::vector<std::string> from;
    for (std::size_t i = 0; i < dead.size(); ++i) {
        if (dead[i] == "original_id") {
            into.push_back(dead[i]);
            from.push_back("id");
        } else if (dead[i] == "archived_at") {
            into.push_back(dead[i]);
            from.push_back(std::to_string(static_cast<long long>(std::time(nullptr))));
        } else if (dead[i] == "terminal_reason") {
            into.push_back(dead[i]);
            from.push_back(std::string("'") + kParkedReason + "'");
        } else if (dead[i] == "last_error") {
            into.push_back(dead[i]);
            from.push_back("?");
        } else if (dead[i] != "dead_id" && IsPlainName(dead[i]) && Contains(live, dead[i])) {
            into.push_back(Quoted(dead[i])); // the file may come from elsewhere, and its column names with it
            from.push_back(Quoted(dead[i]));
        }
    }
    SQLite::Statement park(db, std::string("INSERT INTO ") + pair.Dead + " (" + Join(into) + ") SELECT " + Join(from) +
                                   " FROM " + pair.Live + " WHERE " + where);
    if (Contains(dead, "last_error")) {
        park.bind(1, note);
    }
    const std::int64_t parked = park.exec();
    db.exec(std::string("DELETE FROM ") + pair.Live + " WHERE " + where);
    return parked;
}

} // namespace queue_detail

using namespace queue_detail;

namespace {

/// Copies the rows of `table` in `from` that match `where` into the same table of `to`, moving `idColumn` back by
/// `shift` and leaving out `skipColumn`. Throws when a row cannot be read or stored: the caller rolls back.
std::int64_t BringRowsBack(SQLite::Database& from, SQLite::Database& to, const std::string& table,
                           const std::string& where, const std::string& idColumn, std::int64_t shift,
                           const std::string& skipColumn) {
    const std::vector<std::string> theirs = ColumnNames(from, table);
    const std::vector<std::string> ours = ColumnNames(to, table);
    std::vector<std::string> selected;
    std::vector<std::string> inserted;
    std::vector<std::string> marks;
    for (std::size_t i = 0; i < ours.size(); ++i) {
        if (ours[i] == skipColumn || !IsPlainName(ours[i]) || !Contains(theirs, ours[i])) {
            continue;
        }
        inserted.push_back(Quoted(ours[i]));
        selected.push_back(ours[i] == idColumn ? Quoted(ours[i]) + " - " + std::to_string(shift) : Quoted(ours[i]));
        marks.push_back("?");
    }
    SQLite::Statement select(from, "SELECT " + Join(selected) + " FROM " + Quoted(table) + " WHERE " + where);
    SQLite::Statement insert(to,
                             "INSERT INTO " + Quoted(table) + " (" + Join(inserted) + ") VALUES (" + Join(marks) + ")");
    std::int64_t rows = 0;
    while (select.executeStep()) {
        insert.reset();
        insert.clearBindings();
        for (std::size_t i = 0; i < inserted.size(); ++i) {
            BindColumn(insert, static_cast<int>(i) + 1, select.getColumn(static_cast<int>(i)));
        }
        rows += insert.exec();
    }
    return rows;
}

/// What the database a copy went to can say about it.
enum class OtherSide {
    NeverPublished, ///< the copy was announced but never made
    Unknown,        ///< that database is gone, was replaced or cannot be read
    InUse,          ///< it holds the copy, and another process works on it: the rows are sent from there
    Open            ///< it holds the copy, and nobody else can open it while `Db` lives
};

struct OtherDatabase {
    OtherSide Side = OtherSide::Unknown;
    std::unique_ptr<SQLite::Database> Db;
    QueueIdShifts Shifts;
};

/// The time one step may spend on asking other databases, all of them together: a file from elsewhere can name many.
struct AskingTime {
    AskingTime(const std::atomic<bool>* abort, int budgetMs)
        : Abort(abort), Deadline(std::chrono::steady_clock::now() + std::chrono::milliseconds(budgetMs)) {}
    bool Aborted() const { return Abort != nullptr && Abort->load(std::memory_order_acquire); }
    /// 0 once it is used up or the caller gave up.
    int LeftMs() const {
        const long long left =
            std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - std::chrono::steady_clock::now()).count();
        return Aborted() || left <= 0 ? 0 : static_cast<int>(left);
    }
    const std::atomic<bool>* const Abort;
    const std::chrono::steady_clock::time_point Deadline;
};
constexpr int kAskingBudgetMs = 5000;

OtherDatabase OpenOtherDatabase(const QueueCopyRecord& record, const std::string& dbPath, const AskingTime& time) {
    OtherDatabase other;
    if (record.Target.empty()) {
        return other;
    }
    if (SameLocalPath(record.Target, dbPath)) {
        return other; // an earlier file at this very path, which this one replaced
    }
    const OtherSide noReceipt = record.Done ? OtherSide::Unknown : OtherSide::NeverPublished;
    if (IsMissing(record.Target)) {
        other.Side = noReceipt;
        return other;
    }
    std::vector<QueueCopyRecord> onward;
    if (time.LeftMs() == 0) {
        return other;
    }
    const char* const refused = WhyNotOpened(record.Target);
    if (refused != nullptr) {
        LOG_WARN("LocalCacheQueueCopy: '%s' is not opened: %s", record.Target.c_str(), refused);
        return other;
    }
    if (!ReadQueueCopies(record.Target, onward)) {
        return other;
    }
    bool inUse = false;
    try {
        std::unique_ptr<SQLite::Database> db =
            std::make_unique<SQLite::Database>(record.Target, SQLite::OPEN_READWRITE, kOtherDatabaseBusyMs);
        const StatementLimit limit(*db, time.LeftMs(), time.Abort);
        db->exec("PRAGMA trusted_schema = OFF");
        // Set before the first read, so that the lock needs the file to itself: a session that merely has it open may
        // have read its queue already and be about to send it.
        SQLite::Statement(*db, "PRAGMA locking_mode = EXCLUSIVE").executeStep();
        db->exec("PRAGMA synchronous = FULL");
        db->exec("BEGIN EXCLUSIVE");
        if (HoldsForeignSchema(*db)) {
            return other;
        }
        if (!IsPlainTable(*db, "cache_meta") || !ReadQueueReceipt(*db, record.Token, other.Shifts)) {
            other.Side = noReceipt;
            return other;
        }
        if (!onward.empty()) {
            return other; // it handed the rows on to a third database: only that one knows, so ask the user
        }
        other.Side = OtherSide::Open;
        other.Db = std::move(db);
        return other;
    } catch (const SQLite::Exception& ex) {
        inUse = IsBusy(ex);
        LOG_WARN("LocalCacheQueueCopy: '%s' cannot be taken over from: %s", record.Target.c_str(), ex.what());
    }
    if (!inUse) {
        return other;
    }
    try {
        SQLite::Database db(record.Target, SQLite::OPEN_READONLY, kOtherDatabaseBusyMs);
        const StatementLimit limit(db, time.LeftMs(), time.Abort);
        db.exec("PRAGMA trusted_schema = OFF");
        const bool holds = IsPlainTable(db, "cache_meta") && ReadQueueReceipt(db, record.Token, other.Shifts);
        other.Side = holds ? OtherSide::InUse : noReceipt;
    } catch (const SQLite::Exception& ex) {
        if (IsBusy(ex)) {
            throw; // it will answer later: guessing now would lose the rows or send them twice
        }
        LOG_WARN("LocalCacheQueueCopy: '%s' cannot say what became of the copied queue: %s", record.Target.c_str(),
                 ex.what());
    }
    return other;
}

/// Says in the other database, durably, that `dbPath` is taking the rows of `record`: from here on it asks before it
/// sends them, so a stop between the two commits below leaves them with exactly one of the two.
/// `lent` turns true as soon as the marker may be stored.
void AnnounceTakeBack(const QueueCopyRecord& record, OtherDatabase& other, const std::string& dbPath, bool& lent) {
    nlohmann::json tables = nlohmann::json::object();
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const char* const live = kQueueTablePairs[i].Live;
        const CopiedQueueRows* const rows = RowsOf(record, live);
        if (rows != nullptr) {
            nlohmann::json range = nlohmann::json::object();
            range["shift"] = other.Shifts[live];
            range["after_id"] = rows->AfterId;
            range["max_id"] = rows->MaxId;
            tables[live] = range;
        }
    }
    nlohmann::json marker = nlohmann::json::object();
    marker["to"] = EncodeLedgerPath(dbPath);
    marker["tables"] = tables;
    SetMeta(*other.Db, kLentPrefix + record.Token, marker.dump());
    lent = true;
    other.Db->exec("COMMIT");
    other.Db->exec("BEGIN EXCLUSIVE");
}

/// Removes the marker of a take-back that failed, so that the other database keeps its rows without asking. Throws when
/// that does not work either: then the record here has to stay, because the other database will ask for it.
void WithdrawTakeBack(const QueueCopyRecord& record, OtherDatabase& other) {
    try {
        if (sqlite3_get_autocommit(other.Db->getHandle()) == 0) { // some errors end the transaction, others do not
            other.Db->exec("ROLLBACK");
        }
        other.Db->exec("BEGIN IMMEDIATE");
        DeleteMeta(*other.Db, kLentPrefix + record.Token);
        other.Db->exec("COMMIT");
    } catch (const SQLite::Exception& ex) { // not one of this database: nobody may take it for damage here
        throw std::runtime_error("queued changes could not be brought back from '" + record.Target +
                                 "', and it could not be told so: " + ex.what());
    }
}

/// Replaces this file's copied rows by what is left of them in the other database. `lent`: see AnnounceTakeBack.
void TakeQueueBack(SQLite::Database& db, const QueueCopyRecord& record, OtherDatabase& other, const std::string& dbPath,
                   bool& lent) {
    const std::string takenKey = kTakenBackPrefix + record.Token;
    std::int64_t back = 0;
    if (!HasMeta(db, takenKey)) { // set: an earlier open stopped between the two commits; the rows are here
        AnnounceTakeBack(record, other, dbPath, lent);
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
            const QueueTablePair& pair = kQueueTablePairs[i];
            const std::map<std::string, CopiedQueueRows>::const_iterator rows = record.Tables.find(pair.Live);
            if (rows == record.Tables.end()) {
                continue;
            }
            const std::int64_t shift = other.Shifts[pair.Live];
            db.exec(std::string("DELETE FROM ") + pair.Live + " WHERE " + CopiedRowsWhere("id", rows->second, 0, true));
            if (IsPlainTable(*other.Db, pair.Live)) {
                back += BringRowsBack(*other.Db, db, pair.Live, CopiedRowsWhere("id", rows->second, shift, false), "id",
                                      shift, std::string());
            }
            if (IsPlainTable(*other.Db, pair.Dead)) {
                // Rows that failed over there after the copy; one that had failed before is in this file already.
                db.exec(std::string("DELETE FROM ") + pair.Dead + " WHERE " +
                        CopiedRowsWhere("original_id", rows->second, 0, true));
                BringRowsBack(*other.Db, db, pair.Dead, CopiedRowsWhere("original_id", rows->second, shift, false),
                              "original_id", shift, "dead_id");
            }
        }
        // A request that was on its way over there may have arrived: checked before it is ever sent again.
        SQLite::Statement ambiguous(
            db, "UPDATE pending_actions SET state = ?, claimed_by = '', claimed_at = 0 WHERE state = ? AND id <= ? "
                "AND id > ?");
        const std::map<std::string, CopiedQueueRows>::const_iterator actions = record.Tables.find("pending_actions");
        ambiguous.bind(1, PendingActionState::kAmbiguous);
        ambiguous.bind(2, PendingActionState::kSending);
        ambiguous.bind(3, actions == record.Tables.end() ? std::int64_t(0) : actions->second.MaxId);
        ambiguous.bind(4, actions == record.Tables.end() ? std::int64_t(0) : actions->second.AfterId);
        ambiguous.exec();
        SetMeta(db, takenKey, "1");
        txn.commit();
    }
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const char* const live = kQueueTablePairs[i].Live;
        const std::map<std::string, CopiedQueueRows>::const_iterator rows = record.Tables.find(live);
        if (rows != record.Tables.end() && IsPlainTable(*other.Db, live)) {
            other.Db->exec(std::string("DELETE FROM ") + live + " WHERE " +
                           CopiedRowsWhere("id", rows->second, other.Shifts[live], false));
        }
        DropFailedRows(*other.Db, kQueueTablePairs[i], RowsOf(record, live), other.Shifts[live], false);
    }
    DeleteMeta(*other.Db, kLentPrefix + record.Token);
    DeleteMeta(*other.Db, kSourcePrefix + record.Token); // the rows are this file's again: there is nothing to tell it
    other.Db->exec("COMMIT");
    LOG_INFO("LocalCacheQueueCopy: %lld queued change(s) came back from '%s'", static_cast<long long>(back),
             record.Target.c_str());
}

/// Drops this file's copied rows: the other database has them and a running session sends them from there.
void LeaveQueueThere(SQLite::Database& db, const QueueCopyRecord& record) {
    SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
    if (HasMeta(db, kTakenBackPrefix + record.Token)) {
        return; // another process brought them back meanwhile
    }
    std::int64_t dropped = 0;
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const CopiedQueueRows* const rows = RowsOf(record, kQueueTablePairs[i].Live);
        if (rows != nullptr) {
            dropped += db.exec(std::string("DELETE FROM ") + kQueueTablePairs[i].Live + " WHERE " +
                               CopiedRowsWhere("id", *rows, 0, true));
            DropFailedRows(db, kQueueTablePairs[i], rows, 0, true);
        }
    }
    SetMeta(db, kToldPrefix + record.Token, "1"); // the other database has nothing left to tell this one
    txn.commit();
    LOG_WARN("LocalCacheQueueCopy: %lld queued change(s) stay with '%s', which another process is using",
             static_cast<long long>(dropped), record.Target.c_str());
}

void ParkAll(SQLite::Database& db, const QueueCopyRecord& record) {
    SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
    if (HasMeta(db, kTakenBackPrefix + record.Token)) {
        return; // another process brought them back meanwhile
    }
    std::int64_t parked = 0;
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const std::map<std::string, CopiedQueueRows>::const_iterator rows =
            record.Tables.find(kQueueTablePairs[i].Live);
        if (rows != record.Tables.end()) {
            parked += ParkCopiedRows(db, kQueueTablePairs[i], rows->second, 0, record.Target);
        }
    }
    SetMeta(db, kToldPrefix + record.Token, "1");
    txn.commit();
    LOG_WARN("LocalCacheQueueCopy: %lld queued change(s) were copied to '%s', which cannot say whether they were sent; "
             "they are in the failed list",
             static_cast<long long>(parked), record.Target.c_str());
}

} // namespace

StatementLimit::StatementLimit(SQLite::Database& db, int budgetMs, const std::atomic<bool>* abort)
    : db_(db), budget_(budgetMs), abort_(abort) {
    Restart();
    sqlite3_progress_handler(db_.getHandle(), 4096, Check, this);
}

StatementLimit::~StatementLimit() { sqlite3_progress_handler(db_.getHandle(), 0, nullptr, nullptr); }

void StatementLimit::Restart() { deadline_ = std::chrono::steady_clock::now() + budget_; }

int StatementLimit::Check(void* self) {
    const StatementLimit& limit = *static_cast<const StatementLimit*>(self);
    const bool aborted = limit.abort_ != nullptr && limit.abort_->load(std::memory_order_acquire);
    return aborted || std::chrono::steady_clock::now() >= limit.deadline_ ? 1 : 0;
}

DurableCommits::DurableCommits(SQLite::Database& db) : db_(db) { db_.exec("PRAGMA synchronous = FULL"); }

DurableCommits::~DurableCommits() {
    try {
        db_.exec("PRAGMA synchronous = NORMAL");
    } catch (const std::exception& ex) {
        LOG_WARN("LocalCacheQueueCopy: synchronous stays FULL for this session: %s", ex.what());
    }
}

void BindColumn(SQLite::Statement& insert, int index, const SQLite::Column& column) {
    if (column.isNull()) {
        insert.bind(index);
    } else if (column.isInteger()) {
        insert.bind(index, static_cast<std::int64_t>(column.getInt64()));
    } else if (column.isFloat()) {
        insert.bind(index, column.getDouble());
    } else if (column.isBlob()) {
        insert.bind(index, column.getBlob(), column.getBytes());
    } else {
        insert.bind(index, column.getString());
    }
}

bool IsPlainTable(SQLite::Database& db, const std::string& table) {
    SQLite::Statement q(db, "SELECT 1 FROM main.sqlite_master WHERE type = 'table' AND name = ? AND rootpage > 0 "
                            "AND sql LIKE 'CREATE TABLE %'");
    q.bind(1, table);
    return q.executeStep();
}

namespace {

/// A number, a string or NULL: anything else a column default can be is an expression.
bool IsLiteral(const std::string& value) {
    if (value == "NULL") {
        return true;
    }
    if (value.size() >= 2 && value.front() == '\'' && value.back() == '\'') {
        for (std::size_t i = 1; i + 1 < value.size(); ++i) {
            if (value[i] == '\'' && (++i + 1 >= value.size() || value[i] != '\'')) {
                return false; // the string ends here, and something follows
            }
        }
        return true;
    }
    return !value.empty() && value.find_first_not_of("0123456789", value[0] == '-' ? 1 : 0) == std::string::npos;
}

/// True when the statement has a word that no table of the cache uses. Whole words: comments and brackets between them
/// change nothing, and a column may be called `has_merge_conflict`.
bool HasForeignWord(const std::string& sql) {
    static const char* const kWords[] = {"check",      "collate", "conflict", "generated",
                                         "references", "strict",  "without"};
    std::string word;
    for (std::size_t i = 0; i <= sql.size(); ++i) {
        const unsigned char c = i < sql.size() ? static_cast<unsigned char>(sql[i]) : ' ';
        if (std::isalnum(c) || c == '_') {
            word += static_cast<char>(std::tolower(c));
            continue;
        }
        for (const char* const foreign : kWords) {
            if (word == foreign) {
                return true;
            }
        }
        word.clear();
    }
    return false;
}

/// True for a lower-case name, as all of the cache's are: SQLite finds `Cache_Meta` for `cache_meta`, a comparison of
/// names does not.
bool IsCacheName(const std::string& name) {
    return !name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
}

/// True when the columns or indexes of `table` do more than hold values.
bool HoldsForeignColumns(SQLite::Database& db, const std::string& table) {
    std::vector<std::string> names;
    std::vector<std::string> keys;
    SQLite::Statement columns(db, "PRAGMA main.table_xinfo(" + table + ")");
    while (columns.executeStep()) {
        const SQLite::Column fallback = columns.getColumn(4);
        if (columns.getColumn(6).getInt() != 0 || (!fallback.isNull() && !IsLiteral(fallback.getString()))) {
            return true; // hidden or computed, or its default is an expression
        }
        names.push_back(columns.getColumn(1).getString());
        if (columns.getColumn(5).getInt() != 0) {
            keys.push_back(names.back());
        }
    }
    if (table == "cache_meta" &&
        (names != std::vector<std::string>{"key", "value"} || keys != std::vector<std::string>{"key"})) {
        return true; // a receipt could not be stored in it
    }
    if (names.empty()) {
        return true;
    }
    std::vector<std::string> indexes;
    SQLite::Statement list(db, "PRAGMA main.index_list(" + table + ")");
    while (list.executeStep()) {
        const bool primary = list.getColumn(3).getString() == "pk";
        if ((!primary && list.getColumn(2).getInt() != 0) || list.getColumn(4).getInt() != 0) {
            return true; // it refuses rows, or has a condition
        }
        indexes.push_back(list.getColumn(1).getString());
    }
    for (const std::string& index : indexes) {
        if (!IsCacheName(index)) {
            return true;
        }
        SQLite::Statement parts(db, "PRAGMA main.index_xinfo(" + index + ")");
        while (parts.executeStep()) {
            if (parts.getColumn(1).getInt() < -1 || parts.getColumn(4).getString() != "BINARY") {
                return true; // an expression, or an order of its own
            }
        }
    }
    return false;
}

} // namespace

bool HoldsForeignSchema(SQLite::Database& db) {
    // What the cache's own schema uses is accepted, and nothing else: SQLite evaluates defaults, conditions, index
    // expressions and conflict rules on every later write, some of them in one step that no limit can end.
    constexpr std::size_t kMaxTables = 200;
    constexpr int kMaxSqlBytes = 64 * 1024;
    std::vector<std::string> tables;
    SQLite::Statement entries(db, "SELECT type, name, rootpage, length(CAST(sql AS BLOB)), substr(sql, 1, 65536) "
                                  "FROM main.sqlite_master WHERE 1");
    while (entries.executeStep()) {
        const std::string type = entries.getColumn(0).getString();
        const std::string name = entries.getColumn(1).getString();
        const std::string sql = entries.getColumn(4).getString();
        const bool table = type == "table" && sql.compare(0, 13, "CREATE TABLE ") == 0 && !HasForeignWord(sql);
        const bool index = type == "index" && (sql.empty() || sql.compare(0, 13, "CREATE INDEX ") == 0);
        if ((!table && !index) || entries.getColumn(2).getInt64() <= 0 ||
            // SQLite stops reading a statement at a NUL. The text read here is then shorter, or holds it if it is a
            // blob.
            sql.find('\0') != std::string::npos || entries.getColumn(3).getInt64() > kMaxSqlBytes ||
            entries.getColumn(3).getInt64() != static_cast<std::int64_t>(sql.size()) || !IsCacheName(name) ||
            tables.size() >= kMaxTables) {
            return true;
        }
        if (table) {
            tables.push_back(name);
        }
    }
    return std::any_of(tables.begin(), tables.end(),
                       [&db](const std::string& table) { return HoldsForeignColumns(db, table); }) ||
           LocalCacheManager::HasOtherTableShapes(db);
}

bool queue_detail::MayBeSideFile(fs::file_type type, bool onWindows) {
    return type == fs::file_type::not_found || type == fs::file_type::regular ||
           (onWindows && type == fs::file_type::none);
}

bool WalBesideEmptyDatabase(const std::string& dbPath) {
    std::error_code ec;
    const std::uintmax_t bytes = fs::file_size(fs::u8path(dbPath), ec);
    if (!ec && bytes > 0) {
        return false;
    }
    const fs::path wal = fs::u8path(dbPath + "-wal");
    if (fs::symlink_status(wal, ec).type() == fs::file_type::not_found) {
        return false;
    }
    const std::uintmax_t walBytes = fs::file_size(wal, ec);
    return ec || walBytes > 0;
}

bool JournalNamesAnotherFile(const std::string& dbPath) {
    static const unsigned char kJournalMagic[8] = {0xd9, 0xd5, 0x05, 0xf9, 0x20, 0xa1, 0x63, 0xd7};
    std::error_code ec;
    fs::path main = fs::u8path(dbPath);
    if (fs::is_symlink(fs::symlink_status(main, ec))) {
        const fs::path real = fs::canonical(main, ec); // SQLite keeps the journal beside the real file
        main = ec ? main : real;
    }
#if defined(_WIN32)
    constexpr bool kOnWindows = true;
#else
    constexpr bool kOnWindows = false;
#endif
    for (const char* const suffix : {"-wal", "-shm"}) {
        if (!queue_detail::MayBeSideFile(fs::symlink_status(fs::u8path(main.u8string() + suffix), ec).type(),
                                         kOnWindows)) {
            return true;
        }
    }
    const fs::path journal = fs::u8path(main.u8string() + "-journal");
    const fs::file_type type = fs::symlink_status(journal, ec).type();
    if (type == fs::file_type::not_found) {
        return false;
    }
    if (type != fs::file_type::regular) {
        return true; // a link, a pipe: SQLite never makes one
    }
    fs::ifstream in(journal, std::ios::binary);
    if (!in.is_open()) {
        return true; // it cannot be told, so it is not trusted
    }
    unsigned char tail[sizeof(kJournalMagic)] = {};
    in.seekg(-static_cast<std::streamoff>(sizeof(tail)), std::ios::end);
    in.read(reinterpret_cast<char*>(tail), sizeof(tail));
    return in.good() && std::equal(tail, tail + sizeof(tail), kJournalMagic);
}

bool HoldsImpossibleQueueIds(SQLite::Database& db) {
    const std::string outside = " NOT BETWEEN 1 AND " + std::to_string(kMaxImportedQueueId);
    const bool sequences = IsPlainTable(db, "sqlite_sequence");
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const QueueTablePair& pair = kQueueTablePairs[i];
        const char* const ids[][2] = {{pair.Live, "id"}, {pair.Dead, "original_id"}, {pair.Dead, "dead_id"}};
        for (std::size_t k = 0; k < sizeof(ids) / sizeof(ids[0]); ++k) {
            const std::string table = ids[k][0];
            const std::string column = ids[k][1];
            if (!IsPlainTable(db, table) || !Contains(ColumnNames(db, table), column)) {
                continue;
            }
            SQLite::Statement q(db, "SELECT 1 FROM main." + table + " WHERE " + column + outside + " LIMIT 1");
            if (q.executeStep()) {
                return true;
            }
        }
        if (sequences) {
            SQLite::Statement q(db,
                                "SELECT 1 FROM main.sqlite_sequence WHERE name IN (?, ?) AND seq NOT BETWEEN 0 AND " +
                                    std::to_string(kMaxImportedQueueId) + " LIMIT 1");
            q.bind(1, pair.Live);
            q.bind(2, pair.Dead);
            if (q.executeStep()) {
                return true;
            }
        }
    }
    return false;
}

std::map<std::string, CopiedQueueRows> DescribeQueueRows(SQLite::Database& db, const QueueIdShifts& shifts) {
    std::map<std::string, CopiedQueueRows> tables;
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const QueueTablePair& pair = kQueueTablePairs[i];
        const QueueIdShifts::const_iterator by = shifts.find(pair.Live);
        const std::int64_t shift = by == shifts.end() ? 0 : by->second;
        CopiedQueueRows rows;
        bool datedAll = true;
        const char* const parts[][2] = {{pair.Live, "id"}, {pair.Dead, "original_id"}};
        for (std::size_t part = 0; part < sizeof(parts) / sizeof(parts[0]); ++part) {
            const std::string table = parts[part][0];
            const std::string id = parts[part][1];
            if (!IsPlainTable(db, table)) {
                continue;
            }
            const std::vector<std::string> columns = ColumnNames(db, table);
            if (!Contains(columns, id)) {
                continue; // not a queue table of ours
            }
            const bool dated = Contains(columns, "created_at");
            datedAll = datedAll && dated;
            const std::string first = std::to_string(shift);
            SQLite::Statement q(db, "SELECT COALESCE(MAX(" + id + "), " + first + "), " +
                                        (dated ? "COALESCE(MAX(created_at), 0)" : "0") + " FROM " + table + " WHERE " +
                                        id + " > " + first + " AND " + id +
                                        " <= " + std::to_string(shift + kMaxQueueNumber));
            if (q.executeStep()) {
                rows.MaxId = (std::max)(rows.MaxId, static_cast<std::int64_t>(q.getColumn(0).getInt64()) - shift);
                rows.MaxCreatedAt = (std::max)(rows.MaxCreatedAt, static_cast<std::int64_t>(q.getColumn(1).getInt64()));
            }
        }
        if (rows.MaxId > 0) {
            rows.MaxCreatedAt = datedAll ? rows.MaxCreatedAt : 0;
            tables[pair.Live] = rows;
        }
    }
    return tables;
}

void WriteQueueReceipt(SQLite::Database& db, const std::string& token, const QueueIdShifts& shifts) {
    nlohmann::json value = nlohmann::json::object();
    for (QueueIdShifts::const_iterator it = shifts.begin(); it != shifts.end(); ++it) {
        value[it->first] = it->second;
    }
    db.exec("CREATE TABLE IF NOT EXISTS cache_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    SQLite::Statement insert(db, "INSERT OR REPLACE INTO cache_meta (key, value) VALUES (?, ?)");
    insert.bind(1, kQueueReceiptPrefix + token);
    insert.bind(2, value.dump());
    insert.exec();
}

bool ReadQueueReceipt(SQLite::Database& db, const std::string& token, QueueIdShifts& shifts) {
    shifts.clear();
    SQLite::Statement q(db, "SELECT value FROM cache_meta WHERE key = ?");
    q.bind(1, kQueueReceiptPrefix + token);
    if (!q.executeStep()) {
        return false;
    }
    std::string error;
    const nlohmann::json value = json_safe::ParseBounded(q.getColumn(0).getString(), error, 4096);
    if (!error.empty() || !value.is_object()) {
        return false;
    }
    for (nlohmann::json::const_iterator it = value.begin(); it != value.end(); ++it) {
        const std::int64_t shift = it->is_number_integer() ? it->get<std::int64_t>() : -1;
        if (shift < 0 || shift > kMaxQueueNumber) {
            return false; // no receipt of ours
        }
        shifts[it.key()] = shift;
    }
    return true;
}

std::int64_t ParkCopiedRows(SQLite::Database& db, const QueueTablePair& pair, const CopiedQueueRows& rows,
                            std::int64_t shift, const std::string& otherDatabase) {
    const bool dated = Contains(ColumnNames(db, pair.Live), "created_at"); // a copied row keeps its time
    return MoveToFailedList(
        db, pair, CopiedRowsWhere("id", rows, shift, dated),
        "This change was copied to " +
            (otherDatabase.empty() ? std::string("another database") : "the database '" + otherDatabase + "'") +
            " earlier and may have been sent from there. Check the tracker before you restore it.");
}

void DropCopiesNeverMade(std::vector<QueueCopyRecord>& copies, const std::atomic<bool>* abort) {
    const AskingTime time(abort, kAskingBudgetMs);
    for (std::size_t i = copies.size(); i > 0; --i) {
        QueueCopyRecord& record = copies[i - 1];
        if (record.Done) {
            continue;
        }
        bool made = true;
        if (record.Target.empty()) {
            LOG_WARN("LocalCacheQueueCopy: a queue copy names no database that can be asked");
        } else if (IsMissing(record.Target)) {
            made = false;
        } else if (time.LeftMs() > 0 && WhyNotOpened(record.Target) == nullptr) {
            try {
                SQLite::Database target(record.Target, SQLite::OPEN_READONLY, kOtherDatabaseBusyMs);
                const StatementLimit limit(target, time.LeftMs(), abort);
                target.exec("PRAGMA trusted_schema = OFF");
                QueueIdShifts shifts;
                made = IsPlainTable(target, "cache_meta") && ReadQueueReceipt(target, record.Token, shifts);
            } catch (const SQLite::Exception& ex) {
                LOG_WARN("LocalCacheQueueCopy: '%s' cannot say whether it received a queue: %s", record.Target.c_str(),
                         ex.what());
            }
        }
        if (made) {
            record.Done = true;
        } else {
            copies.erase(copies.begin() + static_cast<std::ptrdiff_t>(i - 1));
        }
    }
}

void MarkQueueCopiesSettled(SQLite::Database& db, const std::vector<QueueCopyRecord>& copies) {
    for (const QueueCopyRecord& copy : copies) {
        SetMeta(db, kSettledPrefix + copy.Token, "1");
    }
}

namespace {

enum class CopyVerdict {
    NeverMade, ///< the rows never left; an older copy may still count
    Settled,
    MustStay ///< rows brought back could not be removed over there yet
};

/// Settles the rows one record speaks about.
CopyVerdict ResolveOneCopy(SQLite::Database& db, const std::string& dbPath, const QueueCopyRecord& copy,
                           const AskingTime& time) {
    if (HasMeta(db, kSettledPrefix + copy.Token)) {
        return CopyVerdict::Settled;
    }
    // Set when an earlier open brought the rows back but could not remove them over there: they are this file's own
    // again, whatever the other database says now.
    const bool taken = HasMeta(db, kTakenBackPrefix + copy.Token);
    OtherDatabase other = OpenOtherDatabase(copy, dbPath, time);
    if (time.Aborted()) {
        throw std::runtime_error("the open was aborted"); // no answer: the record stays for the next open
    }
    if (other.Side == OtherSide::NeverPublished && !taken) {
        return CopyVerdict::NeverMade;
    }
    bool lent = false;
    if (other.Side == OtherSide::Open) {
        try {
            const StatementLimit limit(*other.Db, kOtherDatabaseBudgetMs, time.Abort);
            TakeQueueBack(db, copy, other, dbPath, lent);
            return CopyVerdict::Settled;
        } catch (const SQLite::Exception& ex) {
            LOG_WARN("LocalCacheQueueCopy: bringing the queue back from '%s' stopped: %s", copy.Target.c_str(),
                     ex.what());
        }
    }
    if (time.Aborted()) {
        throw std::runtime_error("the open was aborted");
    }
    if (HasMeta(db, kTakenBackPrefix + copy.Token)) {
        return IsMissing(copy.Target) ? CopyVerdict::Settled : CopyVerdict::MustStay;
    }
    if (lent) {
        WithdrawTakeBack(copy, other);
    }
    const bool sentFromThere = other.Side == OtherSide::InUse;
    other.Db.reset();
    if (sentFromThere) {
        LeaveQueueThere(db, copy);
    } else {
        ParkAll(db, copy);
    }
    return CopyVerdict::Settled;
}

/// Settles the newest copy that was made, and the older ones it continues. False when the records must stay.
bool ResolveCopiesInOrder(SQLite::Database& db, const std::string& dbPath, const std::vector<QueueCopyRecord>& copies,
                          const std::atomic<bool>* abort, int askingBudgetMs) {
    const AskingTime time(abort, askingBudgetMs);
    bool settled = true;
    for (const QueueCopyRecord& copy : copies) {
        const CopyVerdict verdict = ResolveOneCopy(db, dbPath, copy, time);
        settled = settled && verdict != CopyVerdict::MustStay;
        if (verdict != CopyVerdict::NeverMade && !copy.Continues) {
            break;
        }
    }
    return settled;
}

} // namespace

void ResolveQueueCopies(SQLite::Database& db, const std::string& dbPath, const std::vector<std::string>& held,
                        const std::atomic<bool>* abort, int askingBudgetMs) {
    std::vector<QueueCopyRecord> copies;
    if (!ReadQueueCopies(dbPath, copies)) {
        // Going on would send the copied rows a second time.
        throw std::runtime_error("the record of queued changes copied to another database could not be read ('" +
                                 QueueCopiedPath(dbPath) + "')");
    }
    std::vector<QueueCopyRecord> kept;
    std::vector<QueueCopyRecord> open;
    for (const QueueCopyRecord& copy : copies) {
        (Contains(held, copy.Token) ? kept : open).push_back(copy);
    }
    if (open.empty()) {
        return;
    }
    const DurableCommits durable(db);
    if (!ResolveCopiesInOrder(db, dbPath, open, abort, askingBudgetMs)) {
        return;
    }
    std::string error;
    if (!WriteQueueCopies(dbPath, kept, error)) {
        // The rows are settled, and doing it again changes nothing.
        LOG_WARN("LocalCacheQueueCopy: a settled record stays beside '%s': %s", dbPath.c_str(), error.c_str());
    }
}

namespace {

enum class Lender { TookThem, LeftThem, Unknown };

/// Asks the database that began to take rows back whether it has them.
Lender AskTaker(const std::string& taker, const std::string& token, const std::string& dbPath, const AskingTime& time) {
    std::vector<QueueCopyRecord> copies;
    if (time.LeftMs() == 0 || !IsFollowableTarget(taker, dbPath) || WhyNotOpened(taker) != nullptr ||
        !ReadQueueCopies(taker, copies)) {
        return Lender::Unknown;
    }
    std::error_code ec;
    if (fs::equivalent(fs::u8path(taker), fs::u8path(dbPath), ec)) {
        return Lender::Unknown; // the file itself under another name, which this caller may hold
    }
    try {
        SQLite::Database db(taker, SQLite::OPEN_READONLY, kOtherDatabaseBusyMs);
        const StatementLimit limit(db, time.LeftMs(), time.Abort);
        db.exec("PRAGMA trusted_schema = OFF");
        if (IsPlainTable(db, "cache_meta") && HasMeta(db, kTakenBackPrefix + token)) {
            return Lender::TookThem;
        }
    } catch (const SQLite::Exception& ex) {
        if (IsBusy(ex)) {
            throw;
        }
        LOG_WARN("LocalCacheQueueCopy: '%s' cannot say whether it took a queue back: %s", taker.c_str(), ex.what());
        return Lender::Unknown;
    }
    // Its record still being there shows that it is the same database, stopped before it stored the rows.
    return std::any_of(copies.begin(), copies.end(),
                       [&token](const QueueCopyRecord& copy) { return copy.Token == token; })
               ? Lender::LeftThem
               : Lender::Unknown;
}

/// Adds the rows of table `live` that a lent marker names, unless its numbers are not ones this app writes.
void ReadLentRange(const nlohmann::json& range, const char* live, QueueCopyRecord& record, QueueIdShifts& shifts) {
    const auto number = [&range](const char* key, std::int64_t missing) {
        const nlohmann::json::const_iterator it = range.find(key);
        return it != range.end() && it->is_number_integer() ? it->get<std::int64_t>() : missing;
    };
    const std::int64_t shift = number("shift", -1);
    const std::int64_t maxId = number("max_id", -1);
    const std::int64_t afterId = number("after_id", 0);
    const bool ours = shift >= 0 && shift <= kMaxQueueNumber && afterId >= 0 && afterId <= maxId && maxId > 0 &&
                      maxId <= kMaxQueueNumber;
    if (!ours) {
        return;
    }
    shifts[live] = shift;
    record.Tables[live].AfterId = afterId;
    record.Tables[live].MaxId = maxId;
}

} // namespace

void ForgetRowFixes(SQLite::Database& db) {
    if (!IsPlainTable(db, "cache_meta")) {
        return; // older than the steps
    }
    for (const char* const flag : kRowFixFlags) {
        DeleteMeta(db, flag);
    }
}

void DropLentMarkers(SQLite::Database& db) {
    if (IsPlainTable(db, "cache_meta")) {
        std::string end = kLentPrefix;
        ++end[end.size() - 1]; // the range MetaWithPrefix reads
        SQLite::Statement drop(db, "DELETE FROM cache_meta WHERE key >= ? AND key < ?");
        drop.bind(1, kLentPrefix);
        drop.bind(2, end);
        drop.exec();
    }
}

void ResolveLentQueues(SQLite::Database& db, const std::string& dbPath, const std::atomic<bool>* abort) {
    if (!IsPlainTable(db, "cache_meta")) {
        return;
    }
    const AskingTime time(abort, kAskingBudgetMs);
    const std::map<std::string, std::string> lent = MetaWithPrefix(db, kLentPrefix);
    if (lent.size() >= kMaxMarkers) {
        // Not this app's. Believed a part at a time, the later ones would speak about rows queued since.
        LOG_WARN("LocalCacheQueueCopy: '%s' holds too many markers of lent rows; none is used", dbPath.c_str());
        DropLentMarkers(db);
        return;
    }
    for (std::map<std::string, std::string>::const_iterator it = lent.begin(); it != lent.end(); ++it) {
        std::string error;
        const nlohmann::json value = json_safe::ParseBounded(it->second, error, 64u * 1024u);
        std::string taker;
        QueueCopyRecord record;
        QueueIdShifts shifts;
        if (error.empty() && value.is_object() && value.count("to") != 0 && value["to"].is_string() &&
            value.count("tables") != 0 && value["tables"].is_object()) {
            taker = DecodeLedgerPath(value["to"].get<std::string>());
            const nlohmann::json& tables = value["tables"];
            for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
                const nlohmann::json::const_iterator range = tables.find(kQueueTablePairs[i].Live);
                if (range == tables.end() || !range->is_object()) {
                    continue;
                }
                ReadLentRange(*range, kQueueTablePairs[i].Live, record, shifts);
            }
        }
        const Lender answer = AskTaker(taker, it->first, dbPath, time);
        if (time.Aborted()) {
            throw std::runtime_error("the open was aborted"); // no answer: the marker stays for the next open
        }
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        for (std::size_t i = 0; answer != Lender::LeftThem && i < kQueueTablePairCount; ++i) {
            const QueueTablePair& pair = kQueueTablePairs[i];
            const CopiedQueueRows* const rows = RowsOf(record, pair.Live);
            if (rows == nullptr || !IsPlainTable(db, pair.Live)) {
                continue;
            }
            if (answer == Lender::TookThem) {
                db.exec(std::string("DELETE FROM ") + pair.Live + " WHERE " +
                        CopiedRowsWhere("id", *rows, shifts[pair.Live], false));
                DropFailedRows(db, pair, rows, shifts[pair.Live], false);
            } else {
                (void)ParkCopiedRows(db, pair, *rows, shifts[pair.Live],
                                     IsFollowableTarget(taker, dbPath) ? taker : "");
            }
        }
        DeleteMeta(db, kLentPrefix + it->first);
        if (answer == Lender::TookThem) {
            DeleteMeta(db, kSourcePrefix + it->first); // they are its own again: there is nothing to tell it
        }
        txn.commit();
        LOG_WARN("LocalCacheQueueCopy: a queue '%s' was taking back when it stopped: %s", taker.c_str(),
                 answer == Lender::TookThem   ? "it has the rows"
                 : answer == Lender::LeftThem ? "the rows stay here"
                                              : "it cannot say; they are in the failed list");
    }
}

DatabaseFingerprint FingerprintOf(const std::string& path) {
    DatabaseFingerprint print;
    const char* const suffixes[] = {"", "-wal", "-journal"};
    for (std::size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        std::error_code ec;
        const fs::path file = fs::u8path(path + suffixes[i]);
        const std::uintmax_t bytes = fs::file_size(file, ec);
        // Merely reading a WAL-mode file makes an empty WAL: that is the same as none.
        const bool empty = ec || bytes == 0;
        print.Values.push_back(empty ? 0 : static_cast<std::int64_t>(bytes));
        const fs::file_time_type written = fs::last_write_time(file, ec);
        print.Values.push_back(empty || ec ? 0 : static_cast<std::int64_t>(written.time_since_epoch().count()));
    }
    return print;
}

SoleUse::SoleUse(Key, std::unique_ptr<SQLite::Database> db, sqlite3_file* file) : db_(std::move(db)), file_(file) {}

SoleUse::~SoleUse() { (void)file_->pMethods->xUnlock(file_, SQLITE_LOCK_NONE); }

SoleUse::Result SoleUse::TryAcquire(const std::string& path, int waitMs, std::unique_ptr<SoleUse>& out) {
    std::unique_ptr<SQLite::Database> db;
    sqlite3_file* file = nullptr;
    try {
        db = std::make_unique<SQLite::Database>(path, SQLite::OPEN_READWRITE);
    } catch (const SQLite::Exception& ex) {
        LOG_WARN("LocalCacheQueueCopy: '%s' cannot be opened to lock it: %s", path.c_str(), ex.what());
        return Result::Unavailable;
    }
    if (sqlite3_file_control(db->getHandle(), "main", SQLITE_FCNTL_FILE_POINTER, &file) != SQLITE_OK ||
        file == nullptr || file->pMethods == nullptr) {
        return Result::Unavailable;
    }
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    for (;;) {
        int rc = file->pMethods->xLock(file, SQLITE_LOCK_SHARED);
        if (rc == SQLITE_OK) {
            rc = file->pMethods->xLock(file, SQLITE_LOCK_EXCLUSIVE);
        }
        if (rc == SQLITE_OK) {
            out = std::make_unique<SoleUse>(Key(), std::move(db), file);
            return Result::Held;
        }
        (void)file->pMethods->xUnlock(file, SQLITE_LOCK_NONE);
        if ((rc & 0xff) != SQLITE_BUSY) {
            return Result::Unavailable;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return Result::InUse;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

} // namespace persistence
} // namespace smatchet
