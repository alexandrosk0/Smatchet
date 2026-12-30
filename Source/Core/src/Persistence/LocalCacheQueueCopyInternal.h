#pragma once

// LocalCacheQueueCopyInternal — helpers shared by LocalCacheQueueCopy.cpp (rows between two databases that both know
// the copy records) and LocalCacheOlderFile.cpp (older cache files, whose builds do not). For those two files and their
// test only.

#include "Persistence/LocalCacheQueueCopy.h"

#include <ghc/filesystem.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace SQLite {
class Exception;
}

namespace smatchet {
namespace persistence {
namespace queue_detail {

/// In the database rows came back to: they are its own again.
constexpr const char* kTakenBackPrefix = "queue_taken_back:";
/// In the database rows are being taken from: who takes which rows. It must not send them before that is settled.
constexpr const char* kLentPrefix = "queue_lent:";
constexpr const char* kSettledPrefix = "queue_copy_settled:";
constexpr const char* kSourcePrefix = "queue_source:";
/// In a file whose rows were copied: they were moved to its failed list, so that an older build does not send them.
constexpr const char* kToldPrefix = "queue_handed_over:";
constexpr const char* kParkedReason = "copied_to_another_database";
/// How long an open waits for the other database: it is normally not in use, and the start is waiting.
constexpr int kOtherDatabaseBusyMs = 1000;
/// The same for a look at an older cache that nothing depends on.
constexpr int kOlderProbeBusyMs = 100;
constexpr int kOlderProbeBudgetMs = 500;
/// How long the statements on a database that is not the caller's may run. A queue takes milliseconds.
constexpr int kOtherDatabaseBudgetMs = OlderFile::kOlderFileBudgetMs;
constexpr std::uintmax_t kMaxOlderBytes = std::uintmax_t(2) * 1024u * 1024u * 1024u;

/// Whether a side file (-wal, -shm) of this type can be SQLite's: opening a pipe never returns. Windows cannot tell the
/// type (`none`) while the file is being deleted, as at every clean close; a link has its own type there too.
bool MayBeSideFile(ghc::filesystem::file_type type, bool onWindows);

std::vector<std::string> ColumnNames(SQLite::Database& db, const std::string& table);
bool Contains(const std::vector<std::string>& names, const std::string& name);
std::string Join(const std::vector<std::string>& parts);
std::string Quoted(const std::string& name);
/// Names that can be spliced into SQL. A column of any other name is not one of the cache's.
bool IsPlainName(const std::string& name);
/// The condition for a table's copied rows. `idColumn` is `id`, or `original_id` in a dead table.
std::string CopiedRowsWhere(const char* idColumn, const CopiedQueueRows& rows, std::int64_t shift, bool checkCreated);
bool HasMeta(SQLite::Database& db, const std::string& key);
void SetMeta(SQLite::Database& db, const std::string& key, const std::string& value);
void DeleteMeta(SQLite::Database& db, const std::string& key);
/// Every `cache_meta` entry whose key starts with `prefix`, by the rest of its key. Bounded: each one costs file
/// checks, this app leaves one or two, and the file may come from elsewhere.
std::map<std::string, std::string> MetaWithPrefix(SQLite::Database& db, const std::string& prefix);
bool IsMissing(const std::string& path);
bool IsBusy(const SQLite::Exception& ex);
/// The other database is only touched when it is a regular file of the current user.
bool IsOwnRegularFile(const std::string& path);
/// Why the database `path`, which is not the caller's own, must not be opened, not even to read it: SQLite would act on
/// a side file that is not its own, or delete a WAL that may hold the queue of another database. Null when it may be.
const char* WhyNotOpened(const std::string& path);
const CopiedQueueRows* RowsOf(const QueueCopyRecord& record, const char* table);
/// The failed rows go with the live ones: left here too, the user could send both.
void DropFailedRows(SQLite::Database& db, const QueueTablePair& pair, const CopiedQueueRows* rows, std::int64_t shift,
                    bool checkCreated);
/// Moves the rows of `pair` that match `where` to the failed list, with `note` as their error.
std::int64_t MoveToFailedList(SQLite::Database& db, const QueueTablePair& pair, const std::string& where,
                              const std::string& note);

} // namespace queue_detail
} // namespace persistence
} // namespace smatchet
