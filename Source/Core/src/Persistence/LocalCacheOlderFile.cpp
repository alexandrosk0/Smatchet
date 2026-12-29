// LocalCacheOlderFile — what this app does to a cache file an older version of it may still use: it tells the file
// which rows were taken from it, and finds the rows that version queued later (declared in LocalCacheQueueCopy.h; the
// states are in docs/plans/active/local-cache-queue-survival.md § Going back to an older version).

#include "Persistence/LocalCacheQueueCopy.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Persistence/LocalCacheDbPathPure.h"
#include "Persistence/LocalCacheLocationMigration.h" // IsReadOnlyFolder
#include "LocalCacheQueueCopyInternal.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace smatchet {
namespace persistence {

namespace fs = ghc::filesystem;
using namespace queue_detail;

void WriteQueueSource(SQLite::Database& db, const QueueCopyRecord& copy, const std::string& sourcePath) {
    QueueCopyRecord made = copy;
    made.Done = true; // read only where the rows are
    nlohmann::json note = nlohmann::json::object();
    note["from"] = EncodeLedgerPath(sourcePath);
    note["copy"] = EncodeQueueCopy(made);
    SetMeta(db, kSourcePrefix + copy.Token, note.dump());
}

namespace {

struct QueueSourceNote {
    std::string Path;
    QueueCopyRecord Copy;
};

/// The notes of WriteQueueSource, by token. One that is none of ours has an empty path.
std::map<std::string, QueueSourceNote> ReadQueueSources(SQLite::Database& db, const std::string& dbPath) {
    std::map<std::string, QueueSourceNote> notes;
    const std::map<std::string, std::string> stored = MetaWithPrefix(db, kSourcePrefix);
    for (std::map<std::string, std::string>::const_iterator it = stored.begin(); it != stored.end(); ++it) {
        QueueSourceNote& note = notes[it->first];
        std::string error;
        const nlohmann::json value = json_safe::ParseBounded(it->second, error, 64u * 1024u);
        if (error.empty() && value.is_object() && value.count("from") != 0 && value["from"].is_string() &&
            value.count("copy") != 0 && value["copy"].is_string() &&
            DecodeQueueCopy(value["copy"].get<std::string>(), dbPath, note.Copy) && note.Copy.Token == it->first) {
            note.Path = DecodeLedgerPath(value["from"].get<std::string>());
        }
    }
    return notes;
}

/// The ids of the rows of one copy in `db` that the older file does not list any more, or lists with another time (the
/// file was made anew, and its ids with it): a build that did not know about the copy dealt with them there.
std::vector<std::int64_t> RowsDealtWithThere(SQLite::Database& db, SQLite::Database& older, const QueueTablePair& pair,
                                             const CopiedQueueRows& rows, std::int64_t shift) {
    std::vector<std::int64_t> gone;
    const bool dated =
        Contains(ColumnNames(db, pair.Live), "created_at") && Contains(ColumnNames(older, pair.Live), "created_at");
    const std::string created = dated ? "created_at" : "0";
    std::unique_ptr<SQLite::Statement> theirs;
    if (IsPlainTable(older, pair.Live)) {
        theirs = std::make_unique<SQLite::Statement>(older, std::string("SELECT 1 FROM ") + pair.Live +
                                                                " WHERE id = ? AND " + created + " = ?");
    }
    SQLite::Statement ours(db, "SELECT id, " + created + " FROM " + pair.Live + " WHERE " +
                                   CopiedRowsWhere("id", rows, shift, dated));
    while (ours.executeStep()) {
        const std::int64_t id = ours.getColumn(0).getInt64();
        bool listed = false;
        if (theirs) {
            theirs->reset();
            theirs->bind(1, id - shift);
            theirs->bind(2, static_cast<std::int64_t>(ours.getColumn(1).getInt64()));
            listed = theirs->executeStep();
        }
        if (!listed) {
            gone.push_back(id);
        }
    }
    return gone;
}

/// The ids of a table's copied rows moved by this much. A copy of the whole file kept them and lists no table.
std::int64_t ShiftOf(const QueueIdShifts& shifts, const char* live) {
    const QueueIdShifts::const_iterator found = shifts.find(live);
    return found == shifts.end() ? 0 : found->second;
}

/// True while a row of the copy, which `db` has a receipt for, can still be sent from `db`.
bool HoldsRowsOf(SQLite::Database& db, const QueueCopyRecord& record, const QueueIdShifts& shifts) {
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const char* const live = kQueueTablePairs[i].Live;
        const CopiedQueueRows* const rows = RowsOf(record, live);
        if (rows != nullptr && IsPlainTable(db, live)) {
            SQLite::Statement q(db, std::string("SELECT 1 FROM ") + live + " WHERE " +
                                        CopiedRowsWhere("id", *rows, ShiftOf(shifts, live), false) + " LIMIT 1");
            if (q.executeStep()) {
                return true;
            }
        }
    }
    return false;
}

/// Leaves the record of a made copy beside the older file, whether or not one could be left there before.
void RecordBeside(const std::string& path, const QueueCopyRecord& record) {
    std::vector<QueueCopyRecord> copies;
    if (!ReadQueueCopies(path, copies)) {
        throw std::runtime_error("the record of its copies cannot be read");
    }
    const std::vector<QueueCopyRecord>::iterator found = std::find_if(
        copies.begin(), copies.end(), [&record](const QueueCopyRecord& copy) { return copy.Token == record.Token; });
    if (found != copies.end() && found->Done) {
        return;
    }
    if (found == copies.end()) {
        copies.insert(copies.begin(), record);
    } else {
        found->Done = true;
    }
    std::string error;
    if (!WriteQueueCopies(path, copies, error)) {
        throw std::runtime_error("the record of its copies cannot be written: " + error);
    }
}

/// Moves the copied rows in the older file to its failed list. No build sends those by itself, and one that is older
/// than the copy records does not know them. Everything that can fail over there comes first: a file that cannot be
/// changed must not cost a row here.
void HandOver(SQLite::Database& db, const std::string& dbPath, OlderFile& file, const QueueCopyRecord& record,
              const std::string& note) {
    file.Restart(); // the questions asked since it was opened do not count
    SQLite::Database& older = file.Db();
    SQLite::Transaction change(older, SQLite::TransactionBehavior::EXCLUSIVE);
    older.exec("CREATE TABLE IF NOT EXISTS cache_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    if (HasMeta(older, kToldPrefix + record.Token)) {
        return;
    }
    QueueIdShifts shifts;
    if (!ReadQueueReceipt(db, record.Token, shifts)) {
        throw std::runtime_error("this database cannot prove that it has the rows");
    }
    RecordBeside(file.Path, record);
    std::map<std::size_t, std::vector<std::int64_t>> dealtWith;
    std::int64_t moved = 0;
    for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
        const QueueTablePair& pair = kQueueTablePairs[i];
        const CopiedQueueRows* const rows = RowsOf(record, pair.Live);
        if (rows == nullptr) {
            continue;
        }
        dealtWith[i] = RowsDealtWithThere(db, older, pair, *rows, ShiftOf(shifts, pair.Live));
        if (!IsPlainTable(older, pair.Live)) {
            continue;
        }
        if (!IsPlainTable(older, pair.Dead)) {
            throw std::runtime_error("it has no failed list"); // every published version makes one
        }
        const bool dated = Contains(ColumnNames(older, pair.Live), "created_at");
        moved += MoveToFailedList(older, pair, CopiedRowsWhere("id", *rows, 0, dated), note);
    }
    SetMeta(older, kToldPrefix + record.Token, "1");
    std::size_t parked = 0;
    try {
        // Before the commit over there: repeated after a stop in between, this finds nothing new.
        const DurableCommits durable(db);
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        for (std::map<std::size_t, std::vector<std::int64_t>>::const_iterator it = dealtWith.begin();
             it != dealtWith.end(); ++it) {
            for (const std::int64_t id : it->second) {
                (void)MoveToFailedList(db, kQueueTablePairs[it->first], "id = " + std::to_string(id),
                                       "An older version of Smatchet worked on this change in '" + file.Path +
                                           "' and may have sent it. Check the tracker before you restore it.");
            }
            parked += it->second.size();
        }
        txn.commit();
    } catch (const SQLite::Exception& ex) {
        throw OwnDatabaseError(std::string("this database cannot be changed: ") + ex.what(), ex.getErrorCode());
    }
    change.commit();
    LOG_INFO("LocalCacheQueueCopy: '%s' lists %lld change(s) now in '%s' as moved; %zu had been dealt with there",
             file.Path.c_str(), static_cast<long long>(moved), dbPath.c_str(), parked);
}

/// True when the record beside the older file knows the copy a note speaks about, whose rows are then the ones `copy`
/// names. In a read-only folder there can be none.
bool BorneOut(const std::string& path, QueueCopyRecord& copy) {
    std::vector<QueueCopyRecord> copies;
    if (!ReadQueueCopies(path, copies)) {
        return false;
    }
    for (const QueueCopyRecord& beside : copies) {
        if (beside.Token == copy.Token) {
            copy = beside;
            return true;
        }
    }
    return IsReadOnlyFolder(path);
}

enum class Told { Yes, No, InUse };

Told TellSource(SQLite::Database& db, const std::string& dbPath, const QueueSourceNote& note, const std::string& text,
                const TellRequest& request) {
    OlderFile* const held = request.Held;
    const std::string& path = note.Path;
    if (held != nullptr && held->Path == path) {
        HandOver(db, dbPath, *held, note.Copy, text);
        return Told::Yes;
    }
    if (IsMissing(path)) {
        // With its folder gone too it may be on a drive that is not connected: asked again at the next open.
        std::error_code ec;
        return fs::exists(fs::u8path(path).parent_path(), ec) ? Told::Yes : Told::No;
    }
    std::unique_ptr<OlderFile> file;
    try {
        file = OlderFile::Open(path, kOtherDatabaseBusyMs, request.Abort);
    } catch (const SQLite::Exception& ex) {
        QueueIdShifts shifts;
        if (IsBusy(ex) && ReadQueueReceipt(db, note.Copy.Token, shifts) && HoldsRowsOf(db, note.Copy, shifts)) {
            return Told::InUse;
        }
        throw;
    }
    HandOver(db, dbPath, *file, note.Copy, text);
    return Told::Yes;
}

} // namespace

void KeepQueueSources(SQLite::Database& db, const std::vector<std::string>& allowed) {
    if (!IsPlainTable(db, "cache_meta")) {
        return;
    }
    const std::map<std::string, QueueSourceNote> notes = ReadQueueSources(db, std::string());
    SQLite::Transaction txn(db);
    db.exec(std::string("DELETE FROM cache_meta WHERE key LIKE '") + kSourcePrefix + "%'");
    for (std::map<std::string, QueueSourceNote>::const_iterator it = notes.begin(); it != notes.end(); ++it) {
        QueueCopyRecord copy = it->second.Copy;
        if (Contains(allowed, it->second.Path) && BorneOut(it->second.Path, copy)) {
            WriteQueueSource(db, copy, it->second.Path);
        }
    }
    txn.commit();
}

std::vector<QueueCopyRecord> CopiesNotedIn(SQLite::Database& db, const std::string& dbPath, const std::string& path) {
    std::vector<QueueCopyRecord> noted;
    const std::map<std::string, QueueSourceNote> notes = ReadQueueSources(db, dbPath);
    for (std::map<std::string, QueueSourceNote>::const_iterator it = notes.begin(); it != notes.end(); ++it) {
        if (it->second.Path == path) {
            noted.push_back(it->second.Copy);
        }
    }
    return noted;
}

void AddMissingCopies(const std::vector<QueueCopyRecord>& noted, std::vector<QueueCopyRecord>& copies) {
    for (const QueueCopyRecord& note : noted) {
        if (std::none_of(copies.begin(), copies.end(),
                         [&note](const QueueCopyRecord& copy) { return copy.Token == note.Token; })) {
            copies.insert(copies.begin(), note);
        }
    }
}

OlderFile::OlderFile(Key, const std::string& path, std::unique_ptr<SQLite::Database> db, const std::atomic<bool>* abort,
                     int budgetMs)
    : Path(path), db_(std::move(db)), limit_(*db_, budgetMs, abort) {}

OlderFile::~OlderFile() = default;

std::unique_ptr<OlderFile> OlderFile::Open(const std::string& path, int waitMs, const std::atomic<bool>* abort,
                                           int budgetMs) {
    std::error_code ec;
    if (!IsOwnRegularFile(path) || fs::file_size(fs::u8path(path), ec) > kMaxOlderBytes || ec) {
        throw std::runtime_error("it is not a regular file of this user, or too large");
    }
    if (JournalNamesAnotherFile(path)) {
        throw std::runtime_error("a side file of it (-journal, -wal or -shm) is not one that SQLite wrote");
    }
    std::unique_ptr<OlderFile> file = std::make_unique<OlderFile>(
        Key(), path, std::make_unique<SQLite::Database>(path, SQLite::OPEN_READWRITE, waitMs), abort, budgetMs);
    SQLite::Database& db = file->Db();
    db.exec("PRAGMA trusted_schema = OFF");
    // Before the first read, as in OpenOtherDatabase: a session that has the file open may be about to send its queue.
    SQLite::Statement(db, "PRAGMA locking_mode = EXCLUSIVE").executeStep();
    db.exec("PRAGMA synchronous = FULL");
    db.exec("BEGIN EXCLUSIVE");
    if (HoldsForeignSchema(db)) {
        throw std::runtime_error("its tables or indexes are not ones that Smatchet creates");
    }
    db.exec("COMMIT"); // in this locking mode the lock stays until the connection closes
    return file;
}

TellOutcome TellQueueSources(SQLite::Database& db, const std::string& dbPath, const TellRequest& request) {
    std::string text = request.NoteTemplate.empty() ? std::string(kHandedOverNote) : request.NoteTemplate;
    const std::size_t at = text.find("{path}");
    if (at != std::string::npos) {
        text.replace(at, 6, dbPath);
    }
    TellOutcome outcome;
    const std::map<std::string, QueueSourceNote> notes = ReadQueueSources(db, dbPath);
    for (std::map<std::string, QueueSourceNote>::const_iterator it = notes.begin(); it != notes.end(); ++it) {
        const std::string& path = it->second.Path;
        Told told = Told::No;
        if (path.empty() || SameLocalPath(path, dbPath)) {
            told = Told::Yes; // no note this app makes
        } else if (!request.Only.empty() && request.Only != path) {
            told = Told::No;
        } else if (IsFollowableTarget(path, dbPath) || Contains(request.Planned, path)) {
            try {
                told = TellSource(db, dbPath, it->second, text, request);
            } catch (const OwnDatabaseError& ex) {
                outcome.OwnError = ex.Code;
                LOG_ERROR("LocalCacheQueueCopy: '%s' is not told: %s", path.c_str(), ex.what());
            } catch (const std::exception& ex) {
                LOG_WARN("LocalCacheQueueCopy: '%s' still lists changes that are in '%s' now: %s", path.c_str(),
                         dbPath.c_str(), ex.what());
            }
        }
        if (told == Told::Yes) {
            DeleteMeta(db, kSourcePrefix + it->first);
            continue;
        }
        if (told == Told::InUse) {
            outcome.InUse = path;
        }
        if (!Contains(outcome.NotTold, path)) {
            outcome.NotTold.push_back(path);
        }
    }
    return outcome;
}

std::int64_t CountUntakenRows(const std::string& dbPath, const std::string& path,
                              const std::vector<QueueCopyRecord>& noted, const std::atomic<bool>* abort) {
    if (SameLocalPath(path, dbPath) || IsMissing(path)) {
        return 0;
    }
    std::error_code ec;
    std::vector<QueueCopyRecord> copies;
    if (!IsOwnRegularFile(path) || JournalNamesAnotherFile(path) ||
        fs::file_size(fs::u8path(path), ec) > kMaxOlderBytes || ec || !ReadQueueCopies(path, copies)) {
        return kUnknownRows;
    }
    AddMissingCopies(noted, copies);
    DropCopiesNeverMade(copies, abort);
    std::int64_t untaken = 0;
    try {
        SQLite::Database older(path, SQLite::OPEN_READONLY, kOlderProbeBusyMs);
        const StatementLimit limit(older, kOlderProbeBudgetMs, abort);
        older.exec("PRAGMA trusted_schema = OFF");
        if (HoldsForeignSchema(older)) {
            return kUnknownRows;
        }
        for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
            const char* const live = kQueueTablePairs[i].Live;
            if (!IsPlainTable(older, live)) {
                continue;
            }
            const bool dated = Contains(ColumnNames(older, live), "created_at");
            std::string sql = std::string("SELECT COUNT(*) FROM ") + live + " WHERE 1";
            for (const QueueCopyRecord& copy : copies) {
                const CopiedQueueRows* const rows = RowsOf(copy, live);
                if (rows != nullptr) {
                    sql += " AND NOT (" + CopiedRowsWhere("id", *rows, 0, dated) + ")";
                }
            }
            SQLite::Statement count(older, sql);
            untaken += count.executeStep() ? static_cast<std::int64_t>(count.getColumn(0).getInt64()) : 0;
        }
    } catch (const SQLite::Exception& ex) {
        LOG_WARN("LocalCacheQueueCopy: the older cache '%s' cannot be looked at now: %s", path.c_str(), ex.what());
        return IsBusy(ex) ? 0 : kUnknownRows;
    }
    std::unique_ptr<SoleUse> alone;
    if (untaken > 0 && SoleUse::TryAcquire(path, 0, alone) == SoleUse::Result::InUse) {
        return 0; // the session that has it open sends them
    }
    return untaken;
}

void ForgetRowsTakenBefore(SQLite::Database& db, const std::string& dbPath, SQLite::Database& working,
                           std::vector<QueueCopyRecord>& copies, QueueCopyRecord& record) {
    std::size_t taken = 0;
    bool more = true;
    while (more && taken < copies.size()) {
        const QueueCopyRecord& copy = copies[taken];
        QueueIdShifts shifts;
        if (!SameLocalPath(copy.Target, dbPath) || !ReadQueueReceipt(db, copy.Token, shifts)) {
            break;
        }
        for (std::size_t i = 0; i < kQueueTablePairCount; ++i) {
            const QueueTablePair& pair = kQueueTablePairs[i];
            const CopiedQueueRows* const rows = RowsOf(copy, pair.Live);
            if (rows == nullptr) {
                continue;
            }
            if (IsPlainTable(working, pair.Live)) {
                working.exec(std::string("DELETE FROM ") + pair.Live + " WHERE " +
                             CopiedRowsWhere("id", *rows, 0, Contains(ColumnNames(working, pair.Live), "created_at")));
            }
            DropFailedRows(working, pair, rows, 0, true);
            std::int64_t& after = record.Tables[pair.Live].AfterId;
            after = (std::max)(after, rows->MaxId);
        }
        record.Continues = true;
        more = copy.Continues;
        ++taken;
    }
    for (std::size_t i = 0; record.Continues && i < kQueueTablePairCount; ++i) {
        const char* const live = kQueueTablePairs[i].Live;
        const CopiedQueueRows* const rows = RowsOf(record, live);
        if (rows == nullptr || !IsPlainTable(working, live)) {
            continue;
        }
        SQLite::Statement left(working, std::string("SELECT 1 FROM ") + live +
                                            " WHERE id <= " + std::to_string(rows->AfterId) + " LIMIT 1");
        if (left.executeStep()) {
            // An older build made the file anew, and the ids began again: these rows continue nothing. The record
            // starts at the first id, and the times keep the earlier rows apart.
            record.Continues = false;
            record.Tables.clear();
        }
    }
    if (taken > 0 && !more) {
        copies.clear(); // what came before it was settled when `db` took it
    } else {
        copies.erase(copies.begin(), copies.begin() + static_cast<std::ptrdiff_t>(taken));
    }
}

} // namespace persistence
} // namespace smatchet
