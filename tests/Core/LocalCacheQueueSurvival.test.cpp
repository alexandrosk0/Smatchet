// The stop-state table of docs/plans/active/local-cache-queue-survival.md, one case per row, on real SQLite files:
// wherever a cache move or a repair stops, a queued write is sent from exactly one place, or waits in the failed list.

#include <doctest/doctest.h>

#include "Logger.h"
#include "Persistence/LocalCacheLocationMigration.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "../support/LocalCacheManagerTestAccess.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <chrono>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace smatchet::persistence;

namespace {

namespace fs = ghc::filesystem;
using Access = LocalCacheManagerTestAccess;

const char* const kSite = "Jira@test#1";
const char* const kLive = "SELECT COUNT(*) FROM pending_creates";
const char* const kDead = "SELECT COUNT(*) FROM pending_creates_dead";

struct TempDir {
    fs::path Path;
    TempDir() {
        static std::atomic<int> counter{0};
        Path = fs::temp_directory_path() /
               ("smatchet_survival_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                "_" + std::to_string(counter.fetch_add(1)));
        fs::create_directories(Path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(Path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    std::string File(const std::string& name) const { return (Path / name).string(); }
    std::vector<std::string> Matching(const std::string& part) const {
        std::vector<std::string> names;
        for (fs::directory_iterator it(Path); it != fs::directory_iterator(); ++it) {
            const std::string name = it->path().filename().string();
            if (name.find(part) != std::string::npos) {
                names.push_back(name);
            }
        }
        return names;
    }
};

void Write(const std::string& path, const std::string& bytes) {
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    out << bytes;
    REQUIRE(out.good());
}

/// A real cache file with `rows` queued creates.
void MakeCache(const std::string& path, int rows) {
    LocalCacheManager cache(path);
    for (int i = 0; i < rows; ++i) {
        REQUIRE(cache.EnqueuePendingCreate(kSite, "{\"n\":" + std::to_string(i) + "}") > 0);
    }
}

void FailCreate(const std::string& path, std::int64_t id) {
    LocalCacheManager cache(path);
    cache.ArchivePendingCreate(id, "rejected", "no");
}

LegacyCacheImportOptions Quick() {
    LegacyCacheImportOptions options;
    options.BusyBudgetMs = 50;
    return options;
}

LocalCacheManager::OpenOptions Repair() {
    LocalCacheManager::OpenOptions options;
    options.QuarantineExistingFile = true;
    return options;
}

std::size_t OwedCount(const std::string& db) {
    std::vector<OwedQueueSource> owed;
    REQUIRE(ReadOwedQueues(db, owed));
    return owed.size();
}

/// Moves `db` aside as a rebuild does, up to and including the main file. Returns the entry it left.
OwedQueueSource StopAfterMainMoved(const std::string& db) {
    OwedQueueSource source;
    source.Token = NewQueueToken();
    source.Main = db + ".corrupt-1";
    source.Wal = db + "-wal.corrupt-1";
    source.Reason = "test";
    std::string error;
    REQUIRE(WriteOwedQueues(db, {source}, error));
    fs::rename(db, source.Main);
    return source;
}

/// While one lives, no connection to `path` can remove a row of `cache_meta`: a write error at that very statement.
class DenyMetaDeletes {
  public:
    explicit DenyMetaDeletes(const std::string& path) {
        Path() = path;
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(&Install));
    }
    ~DenyMetaDeletes() {
        sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(&Install));
        Path().clear();
    }
    DenyMetaDeletes(const DenyMetaDeletes&) = delete;
    DenyMetaDeletes& operator=(const DenyMetaDeletes&) = delete;

  private:
    static std::string& Path() {
        static std::string path;
        return path;
    }
    static int Install(sqlite3* db, const char**, const struct sqlite3_api_routines*) {
        return sqlite3_set_authorizer(db, &Decide, db);
    }
    static int Decide(void* db, int action, const char* table, const char*, const char*, const char*) {
        if (action != SQLITE_DELETE || std::string(table) != "cache_meta") {
            return SQLITE_OK;
        }
        const char* const file = sqlite3_db_filename(static_cast<sqlite3*>(db), "main");
        std::error_code ec;
        return file != nullptr && *file != '\0' && fs::equivalent(fs::u8path(file), fs::u8path(Path()), ec)
                   ? SQLITE_DENY
                   : SQLITE_OK;
    }
};

/// Overwrites the first page of the index of `cache_meta`; the table itself stays readable.
void DamageMarkerIndex(const std::string& db) {
    long long offset = 0;
    {
        SQLite::Database raw(db, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        offset = (raw.execAndGet("SELECT rootpage FROM sqlite_master WHERE tbl_name = 'cache_meta' AND type = 'index'")
                      .getInt64() -
                  1) *
                 raw.execAndGet("PRAGMA page_size").getInt64();
    }
    {
        std::fstream bytes(db, std::ios::in | std::ios::out | std::ios::binary);
        bytes.seekp(offset);
        bytes << std::string(64, '\x7f');
        REQUIRE(bytes.good());
    }
}

} // namespace

TEST_CASE("queue survival I3: an announced copy that was never published leaves the row in the source") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    LegacyCacheImportOptions options = Quick();
    options.PublishForTest = [](const std::string&, const std::string&) -> int { throw std::runtime_error("killed"); };
    (void)ImportLegacyLocalCacheIfNeeded(target, {source}, options);
    CHECK_FALSE(fs::exists(target));

    SUBCASE("the next start imports it") {
        CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 2);
        CHECK(Access::QueryInt(cache, kDead) == 0);
    }
    SUBCASE("S1: the source itself is opened") {
        LocalCacheManager cache(source);
        CHECK(Access::QueryInt(cache, kLive) == 2);
        CHECK(Access::QueryInt(cache, kDead) == 0);
        CHECK_FALSE(fs::exists(QueueCopiedPath(source)));
    }
}

TEST_CASE("queue survival I5: a WAL left at the target is not replayed over the import (#3067)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    {
        // An earlier database at the target, whose main file was lost while its WAL stayed.
        SQLite::Database earlier(target, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        earlier.exec("PRAGMA journal_mode = WAL");
        earlier.exec("CREATE TABLE earlier (v TEXT)");
        earlier.exec("INSERT INTO earlier VALUES ('x')");
        fs::copy_file(target + "-wal", dir.File("kept"));
    }
    fs::remove(target);
    fs::rename(dir.File("kept"), target + "-wal");

    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager cache(target);
    CHECK_FALSE(cache.RecoveryReport().Rebuilt);
    CHECK(Access::QueryInt(cache, kLive) == 2);
    CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM sqlite_master WHERE name = 'earlier'") == 0);
    CHECK(dir.Matching("-wal.stale-").size() == 1); // kept, not deleted
}

TEST_CASE("queue survival I6: the queue of a cache that was locked during the import arrives later, once (#3064)") {
    TempDir dir;
    const std::string best = dir.File("best.sqlite");
    const std::string locked = dir.File("locked.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(best, 2);
    MakeCache(locked, 3);
    {
        SQLite::Database holder(locked, SQLite::OPEN_READWRITE);
        holder.exec("PRAGMA locking_mode = EXCLUSIVE");
        holder.exec("BEGIN EXCLUSIVE");
        const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {best, locked}, Quick());
        CHECK(r.Kind == LegacyCacheImportKind::Imported);
        CHECK(r.OwedCandidates == std::vector<std::string>{locked});
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 2);
        CHECK(cache.OwedLegacyCaches() == std::vector<std::string>{locked});
        holder.exec("ROLLBACK");
    }
    for (int start = 0; start < 2; ++start) {
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 5);
        CHECK(Access::QueryInt(cache, "SELECT COUNT(DISTINCT id) FROM pending_creates") == 5);
        CHECK(cache.OwedLegacyCaches().empty());
        CHECK_FALSE(cache.RecoveryReport().Rebuilt); // nothing was damaged: no repair notice
    }
    CHECK(OwedCount(target) == 0);
    LocalCacheManager old(locked); // S2: used again, it takes its rows back and the target loses them
    CHECK(Access::QueryInt(old, kLive) == 3);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue survival I6: failed rows of a cache that arrives later go back with it") {
    TempDir dir;
    const std::string best = dir.File("best.sqlite");
    const std::string locked = dir.File("locked.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(best, 2);
    FailCreate(best, 2);
    MakeCache(locked, 3);
    FailCreate(locked, 3);
    {
        SQLite::Database holder(locked, SQLite::OPEN_READWRITE);
        holder.exec("PRAGMA locking_mode = EXCLUSIVE");
        holder.exec("BEGIN EXCLUSIVE");
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {best, locked}, Quick()).Kind ==
                LegacyCacheImportKind::Imported);
        holder.exec("ROLLBACK");
    }
    {
        LocalCacheManager cache(target); // the ids of the late rows are shifted past its own
        CHECK(Access::QueryInt(cache, kLive) == 3);
        CHECK(Access::QueryInt(cache, kDead) == 2);
    }
    {
        LocalCacheManager old(locked);
        CHECK(Access::QueryInt(old, kLive) == 2);
        CHECK(Access::QueryInt(old, kDead) == 1);
        CHECK(Access::QueryInt(old, "SELECT original_id FROM pending_creates_dead") == 3);
    }
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 1);
    CHECK(Access::QueryInt(cache, kDead) == 1);
    CHECK(Access::QueryInt(cache, "SELECT original_id FROM pending_creates_dead") == 2);
}

TEST_CASE("queue survival I7: while one session borrows the older file, another one does not import it (#3063)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 1);
    LegacyCacheImportOptions failing = Quick();
    failing.PublishForTest = [](const std::string&, const std::string&) { return EACCES; };
    LegacyCacheImportResult first = ImportLegacyLocalCacheIfNeeded(target, {source}, failing);
    REQUIRE(first.Kind == LegacyCacheImportKind::UseLegacyThisSession);
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Deferred);
    {
        LocalCacheManager::OpenOptions options;
        options.RebuildCorruptFile = false;
        options.KeepAlive = std::move(first.BorrowLease);
        LocalCacheManager borrowed(source, options);
        REQUIRE(borrowed.EnqueuePendingCreate(kSite, "{\"while\":\"borrowed\"}") > 0);
        CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Deferred);
    }
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue survival I8: a damaged only cache still gives up the queue that can be read (#3019)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    int root = 0;
    int pageSize = 0;
    {
        SQLite::Database db(source, SQLite::OPEN_READWRITE);
        root = db.execAndGet("SELECT rootpage FROM sqlite_master WHERE name = 'pending_actions'").getInt();
        pageSize = db.execAndGet("PRAGMA page_size").getInt();
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
    }
    {
        std::fstream f(source.c_str(), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(static_cast<std::streamoff>(root - 1) * pageSize);
        f.put('\x01');
        REQUIRE(f.good());
    }
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
    CHECK(r.Kind == LegacyCacheImportKind::LegacyUnreadable);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
    CHECK(cache.RecoveryReport().Rebuilt);
    CHECK(cache.RecoveryReport().QuarantinedPath == source);
    CHECK(cache.RecoveryReport().IncompleteTables == std::vector<std::string>{"pending_actions"});
    CHECK(fs::exists(source));
}

#if !defined(_WIN32)
TEST_CASE("queue survival I6/I8: a cache that cannot be looked at is owed, not taken for missing (#3065)") {
    if (::geteuid() == 0) {
        MESSAGE("root ignores folder permissions: a symlink loop is used for the unreadable folder instead");
    }
    TempDir dir;
    // A loop makes every look at a path below it fail with ELOOP: an error, and not "no such file".
    REQUIRE(::symlink("loop", dir.File("loop").c_str()) == 0);
    const std::string hidden = dir.File("loop/old.sqlite");
    const std::string target = dir.File("new.sqlite");
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {hidden}, Quick());
    CHECK(r.Kind == LegacyCacheImportKind::LegacyUnreadable);
    CHECK(r.OwedCandidates == std::vector<std::string>{hidden});
    CHECK(OwedCount(target) == 1);

    REQUIRE(::unlink(dir.File("loop").c_str()) == 0); // the folder is reachable again
    fs::create_directories(dir.File("loop"));
    MakeCache(hidden, 2);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
    CHECK(OwedCount(target) == 0);
}
#endif

#if !defined(_WIN32)
namespace {
/// Acts as an ordinary user for the scope: root may write anywhere, so a read-only folder would not be one.
struct OrdinaryUser {
    const uid_t Before = ::geteuid();
    explicit OrdinaryUser(const std::vector<std::string>& own) {
        if (Before == 0) {
            for (const std::string& path : own) {
                REQUIRE(::chown(path.c_str(), 65534, static_cast<gid_t>(-1)) == 0);
            }
            REQUIRE(::seteuid(65534) == 0);
        }
    }
    ~OrdinaryUser() { (void)!::seteuid(Before); }
    OrdinaryUser(const OrdinaryUser&) = delete;
    OrdinaryUser& operator=(const OrdinaryUser&) = delete;
};
} // namespace

TEST_CASE("queue survival: a WAL-mode cache in a read-only folder is imported (#3066)") {
    TempDir dir;
    const std::string folder = dir.File("read only?#%");
    fs::create_directories(folder);
    const std::string source = folder + "/old.sqlite";
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    {
        const OrdinaryUser user({dir.Path.string(), folder, source});
        REQUIRE(::chmod(folder.c_str(), 0555) == 0);
        const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
        CHECK(::chmod(folder.c_str(), 0755) == 0);
        CHECK(r.Kind == LegacyCacheImportKind::Imported);
    }
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}
#endif

TEST_CASE("queue survival I9: when the debt cannot be stored the import is put off") {
    TempDir dir;
    const std::string target = dir.File("new.sqlite");
    const std::string damaged = dir.File("old.sqlite");
    Write(damaged, std::string(4096, 'x'));
    fs::create_directories(OwedQueuesPath(target) + "/in-the-way");
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {damaged}, Quick());
    CHECK(r.Kind == LegacyCacheImportKind::Deferred);
    CHECK_FALSE(fs::exists(target));
}

TEST_CASE("queue survival R1: an abort before the repair moves nothing (#3010)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    std::atomic<bool> abort{true};
    LocalCacheManager::OpenOptions options = Repair();
    options.Abort = &abort;
    CHECK_THROWS(LocalCacheManager(db, options));
    CHECK(dir.Matching(".corrupt-").empty());
    CHECK_FALSE(fs::exists(OwedQueuesPath(db)));
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue survival: a repair that cannot store the debt moves nothing") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    fs::create_directories(OwedQueuesPath(db) + "/in-the-way");
    CHECK_THROWS(LocalCacheManager(db, Repair()));
    CHECK(dir.Matching(".corrupt-").empty());
    CHECK(fs::exists(db));
}

TEST_CASE("queue survival R2: a debt for a file that never moved is dropped") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    const OwedQueueSource source = StopAfterMainMoved(db);
    fs::rename(source.Main, db);
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 2);
    CHECK_FALSE(cache.RecoveryReport().Rebuilt);
    CHECK(OwedCount(db) == 0);
}

TEST_CASE("queue survival R3: a repair stopped between the two moves keeps the rows that were only in the WAL") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    {
        LocalCacheManager live(db);
        REQUIRE(live.EnqueuePendingCreate(kSite, "{\"only\":\"in the WAL\"}") > 0);
        fs::copy_file(db, dir.File("main"));
        fs::copy_file(db + "-wal", dir.File("wal"));
    }
    fs::remove(db);
    fs::rename(dir.File("main"), db);
    fs::rename(dir.File("wal"), db + "-wal");
    const OwedQueueSource source = StopAfterMainMoved(db);
    // The start asks the import first: it must leave the unfinished repair alone.
    const std::string old = dir.File("old.sqlite");
    MakeCache(old, 4);
    CHECK(ImportLegacyLocalCacheIfNeeded(db, {old}, Quick()).Kind == LegacyCacheImportKind::NotNeeded);
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 1);
    CHECK(fs::exists(source.Wal));
    CHECK(cache.RecoveryReport().IncompleteTables.empty());
}

TEST_CASE("queue survival R4/R6: an ordinary start settles an unfinished repair, and settles it once (#3060)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    const OwedQueueSource source = StopAfterMainMoved(db);
    {
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, kLive) == 2);
        CHECK(cache.RecoveryReport().SalvagedRows == 2);
    }
    CHECK(OwedCount(db) == 0);
    std::string error;
    REQUIRE(WriteOwedQueues(db, {source}, error)); // R6: stopped before the debt was struck off
    LocalCacheManager again(db);
    CHECK(Access::QueryInt(again, kLive) == 2);
    CHECK(OwedCount(db) == 0);
    CHECK(fs::exists(source.Main)); // never deleted
}

TEST_CASE("queue survival R5: a copy that this database cannot store is undone and tried again") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 3);
    const OwedQueueSource source = StopAfterMainMoved(db);
    MakeCache(dir.File("other.sqlite"), 0);
    fs::create_directories(source.Main + ".salvage/in-the-way"); // the working copy cannot be made
    {
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, kLive) == 0);
        CHECK(cache.RecoveryReport().Rebuilt);
        CHECK_FALSE(cache.RecoveryReport().IncompleteTables.empty());
        REQUIRE(cache.EnqueuePendingCreate(kSite, "{\"new\":1}") == 1); // takes an id the old rows used
    }
    CHECK(OwedCount(db) == 1);
    fs::remove_all(source.Main + ".salvage");
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 4);
    CHECK(Access::QueryInt(cache, "SELECT COUNT(DISTINCT payload) FROM pending_creates") == 4);
    CHECK(OwedCount(db) == 0);
}

TEST_CASE("queue survival R5: a stop inside the copy undoes all of it") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 3);
    (void)StopAfterMainMoved(db);
    MakeCache(dir.File("fresh"), 0);
    {
        SQLite::Database raw(dir.File("fresh"), SQLite::OPEN_READWRITE);
        raw.exec("CREATE TRIGGER refuse BEFORE INSERT ON cache_meta WHEN NEW.key LIKE 'queue_carried%' "
                 "BEGIN SELECT RAISE(FAIL, 'refused'); END"); // after every row went in
    }
    fs::rename(dir.File("fresh"), db);
    {
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, kLive) == 0);
        CHECK(cache.RecoveryReport().IncompleteTables.size() > 1);
        CHECK(OwedCount(db) == 1);
        Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
            Access::Conn(cache, guard).exec("DROP TRIGGER refuse");
        });
    }
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 3);
    CHECK(OwedCount(db) == 0);
}

TEST_CASE("queue survival: a repair leaves a database alone that another session is using") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    LocalCacheManager other(db);
    REQUIRE(other.EnqueuePendingCreate(kSite, "{}") > 0);
    CHECK_THROWS(LocalCacheManager(db, Repair()));
    CHECK(dir.Matching(".corrupt-").empty());
    CHECK(OwedCount(db) == 0);
    REQUIRE(other.EnqueuePendingCreate(kSite, "{}") > 0);
    LocalCacheManager next(db);
    CHECK(Access::QueryInt(next, kLive) == 2);
}

#if !defined(_WIN32) // an open file cannot be renamed there
TEST_CASE("queue survival: a database that is moved aside while it is being opened is not used any more") {
    TempDir dir;
    const std::string path = dir.File("cache.sqlite");
    MakeCache(path, 2);
    std::unique_ptr<LocalCacheManager> repairing;
    LocalCacheManager::OpenOptions options;
    options.BeforeFirstLockForTest = [&] { // another process repairs it, and goes on working
        LocalCacheManager::OpenOptions repair;
        repair.QuarantineExistingFile = true;
        repairing = std::make_unique<LocalCacheManager>(path, repair);
        repairing->DeletePendingCreate(1); // sent
        repairing->EnqueuePendingCreate(kSite, "{\"summary\":\"later\"}");
        Access::QueryInt(*repairing, "PRAGMA wal_checkpoint(TRUNCATE)"); // nothing is left in a WAL both would find
    };
    LocalCacheManager cache(path, options);
    REQUIRE(repairing);
    REQUIRE(dir.Matching(".corrupt-").size() >= 1);
    CHECK(Access::QueryInt(cache, kLive) == 2);
    CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM pending_creates WHERE id = 1") == 0); // it would be sent again
    CHECK(cache.EnqueuePendingCreate(kSite, "{\"summary\":\"from the second session\"}") > 0);
    CHECK(Access::QueryInt(*repairing, kLive) == 3); // both sessions use the same file
    repairing.reset();
    CHECK(Access::QueryInt(cache, kLive) == 3);
}
#endif

TEST_CASE("queue survival: a session that starts between the two moves of a repair keeps what it queues") {
    TempDir dir;
    const std::string path = dir.File("cache.sqlite");
    bool walLeft = false;
    SUBCASE("the damaged database had no WAL") { MakeCache(path, 2); }
    SUBCASE("its newest row is only in the WAL") {
        walLeft = true;
        const std::string live = dir.File("live.sqlite");
        MakeCache(live, 1);
        LocalCacheManager writer(live);
        REQUIRE(writer.EnqueuePendingCreate(kSite, "{\"summary\":\"only in the WAL\"}") > 0);
        fs::copy_file(live, path);
        fs::copy_file(live + "-wal", path + "-wal");
    }
    std::unique_ptr<LocalCacheManager> other;
    LocalCacheManager::OpenOptions options = Repair();
    options.BetweenMovesForTest = [&] {
        other = std::make_unique<LocalCacheManager>(path);
        REQUIRE(other->EnqueuePendingCreate(kSite, "{\"summary\":\"between\"}") > 0);
    };
    LocalCacheManager repaired(path, options);
    REQUIRE(other);
    CHECK(Access::QueryInt(repaired, "SELECT COUNT(*) FROM pending_creates WHERE payload LIKE '%between%'") == 1);
    CHECK(Access::QueryInt(repaired, kLive) == 3);
    CHECK(Access::QueryInt(*other, kLive) == 3);
    CHECK(Access::QueryInt(repaired, "SELECT COUNT(*) FROM pending_creates WHERE payload LIKE '%only in the%'") ==
          (walLeft ? 1 : 0));
    CHECK(OwedCount(path) == 0);
}

TEST_CASE("queue survival: a WAL beside a database that is still empty belongs to another file and is kept") {
    TempDir dir;
    const std::string path = dir.File("cache.sqlite");
    const std::string wal(4096, 'w');
    Write(path, ""); // made by an open that came between the two moves of a repair
    Write(path + "-wal", wal);
    LocalCacheManager cache(path);
    const std::vector<std::string> kept = dir.Matching("-wal.stale-");
    REQUIRE(kept.size() == 1);
    CHECK(fs::file_size(dir.Path / kept[0]) == wal.size()); // SQLite would have deleted it
    CHECK(cache.EnqueuePendingCreate(kSite, "{\"summary\":\"new\"}") > 0);
}

TEST_CASE("queue survival: looking at an older cache keeps a WAL that lies beside an empty file") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    Write(source, ""); // its repair was killed between the two moves, and the open after it as well
    Write(source + "-wal", std::string(4096, 'w'));
    ImportLegacyLocalCacheIfNeeded(dir.File("new.sqlite"), {source}, Quick());
    REQUIRE(fs::exists(source + "-wal"));
    CHECK(fs::file_size(source + "-wal") == 4096);
}

TEST_CASE("queue survival: no look at another database costs the WAL that lies beside it while it is empty") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    std::string stray;
    const auto strand = [&stray](const std::string& path) {
        Write(path, "");
        Write(path + "-wal", std::string(4096, 'w'));
        stray = path + "-wal";
    };
    SUBCASE("counting the changes of an older cache") {
        strand(source);
        CHECK(CountUntakenRows(target, source, {}, nullptr) == kUnknownRows);
    }
    SUBCASE("taking over or telling an older cache") {
        strand(source);
        CHECK_THROWS(OlderFile::Open(source, 50, nullptr));
    }
    SUBCASE("using an older cache for a session") {
        strand(source);
        LocalCacheManager::OpenOptions borrowed;
        borrowed.RebuildCorruptFile = false;
        CHECK_THROWS(LocalCacheManager(source, borrowed));
    }
    SUBCASE("asking whether a copy was made") {
        strand(target);
        QueueCopyRecord copy;
        copy.Token = NewQueueToken();
        copy.Target = target;
        copy.Tables["pending_creates"].MaxId = 2;
        std::vector<QueueCopyRecord> copies{copy};
        DropCopiesNeverMade(copies);
        // The WAL may hold the receipt: nobody may take the copy for one never made.
        CHECK(std::count_if(copies.begin(), copies.end(), [](const QueueCopyRecord& c) { return c.Done; }) == 1);
    }
    SUBCASE("asking what became of a copy, for one that was made and for one that may not have been") {
        MakeCache(source, 2);
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        std::vector<QueueCopyRecord> copies;
        REQUIRE(ReadQueueCopies(source, copies));
        REQUIRE(copies.size() == 1);
        SUBCASE("made") {}
        SUBCASE("announced") {
            copies[0].Done = false;
            std::string error;
            REQUIRE(WriteQueueCopies(source, copies, error));
        }
        strand(target);
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 0);
        CHECK(Access::QueryInt(old, kDead) == 2); // the user decides
    }
    SUBCASE("asking the database that began to take rows back") {
        MakeCache(target, 2);
        strand(source);
        {
            SQLite::Database raw(target, SQLite::OPEN_READWRITE);
            SQLite::Statement lent(raw, "INSERT INTO cache_meta (key, value) VALUES ('queue_lent:' || ?, ?)");
            lent.bind(1, NewQueueToken());
            lent.bind(2, "{\"to\":\"" + EncodeLedgerPath(source) +
                             "\",\"tables\":{\"pending_creates\":{\"shift\":0,\"after_id\":0,\"max_id\":2}}}");
            lent.exec();
        }
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 0);
        CHECK(Access::QueryInt(cache, kDead) == 2);
    }
    std::error_code ec;
    CHECK(fs::file_size(stray, ec) == 4096);
}

#if !defined(_WIN32)
namespace {
int g_failingLocks = 0;
/// SQLite's fcntl(2) hook: the next `g_failingLocks` attempts to take a lock fail as on a broken drive.
int FailingFcntl(int fd, int cmd, ...) {
    va_list args;
    va_start(args, cmd);
    void* const arg = va_arg(args, void*);
    va_end(args);
    if (cmd == F_SETLK && g_failingLocks > 0) {
        --g_failingLocks;
        errno = EIO;
        return -1;
    }
    return ::fcntl(fd, cmd, arg);
}
} // namespace

TEST_CASE("queue survival: a lock error does not cost the WAL beside an empty database") {
    TempDir dir;
    const std::string path = dir.File("cache.sqlite");
    Write(path, "");
    Write(path + "-wal", std::string(4096, 'w'));
    sqlite3_vfs* const vfs = sqlite3_vfs_find(nullptr);
    REQUIRE(vfs != nullptr);
    REQUIRE(vfs->xSetSystemCall(vfs, "fcntl", reinterpret_cast<sqlite3_syscall_ptr>(&FailingFcntl)) == SQLITE_OK);
    g_failingLocks = 1;
    CHECK_THROWS(LocalCacheManager(path));
    g_failingLocks = 0;
    CHECK(vfs->xSetSystemCall(vfs, "fcntl", nullptr) == SQLITE_OK);
    CHECK(dir.Matching("-wal").size() == 1);
    CHECK(fs::file_size(path + "-wal") == 4096);
    LocalCacheManager cache(path); // the next open moves it aside
    CHECK(dir.Matching("-wal.stale-").size() == 1);
}
#endif

TEST_CASE("queue survival: damage limited to the markers' index does not lock the user out") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 3);
    DamageMarkerIndex(db);
    for (int start = 0; start < 2; ++start) {
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, kLive) == 3);
    }
    CHECK(OwedCount(db) == 0);
}

TEST_CASE("queue survival: a row that failed over there comes back once") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    {
        LocalCacheManager cache(target);
        cache.ArchivePendingCreate(1, "rejected", "no");
    }
    {
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 1);
        CHECK(Access::QueryInt(old, kDead) == 1);
    }
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 0);
    CHECK(Access::QueryInt(cache, kDead) == 0);
}

TEST_CASE("queue survival: rows that had failed before the copy are never in two failed lists") {
    for (int kind = 0; kind < 3; ++kind) {
        CAPTURE(kind);
        TempDir dir;
        const std::string source = dir.File("old.sqlite");
        const std::string target = dir.File("new.sqlite");
        MakeCache(source, 3);
        int failed = 1;
        if (kind == 0) { // above every row still queued
            FailCreate(source, 3);
        } else if (kind == 1) { // with nothing left queued
            FailCreate(source, 1);
            FailCreate(source, 2);
            FailCreate(source, 3);
            failed = 3;
        } else { // newer than every row still queued
            {
                SQLite::Database raw(source, SQLite::OPEN_READWRITE);
                raw.exec("UPDATE pending_creates SET created_at = created_at + 100 WHERE id = 1");
            }
            FailCreate(source, 1);
        }
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        SUBCASE("going back brings them along") {
            {
                LocalCacheManager old(source);
                CHECK(Access::QueryInt(old, kLive) == 3 - failed);
                CHECK(Access::QueryInt(old, kDead) == failed);
            }
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 0);
            CHECK(Access::QueryInt(cache, kDead) == 0);
            CHECK(cache.EnqueuePendingCreate(kSite, "{}") > 3); // no id is handed out twice
        }
        SUBCASE("they stay with a target that is in use") {
            LocalCacheManager running(target);
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(running, kDead) == failed);
            CHECK(Access::QueryInt(old, kLive) == 0);
            CHECK(Access::QueryInt(old, kDead) == 0);
        }
        SUBCASE("a row restored over there is sent from there only") {
            {
                LocalCacheManager cache(target);
                REQUIRE(cache.RestoreDeadPendingCreate(
                    Access::QueryInt(cache, "SELECT MIN(original_id) FROM pending_creates_dead")));
            }
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(old, kDead) == failed - 1);
            CHECK(Access::QueryInt(old, kLive) == 3 - failed);
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 1);
        }
    }
}

TEST_CASE("queue survival: a database whose journal names another file is not opened for writing") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    const std::string tail = std::string("\xd9\xd5\x05\xf9\x20\xa1\x63\xd7", 8);
    MakeCache(source, 2);
    SUBCASE("the cache itself") {
        Write(source + "-journal", std::string(512, 'x') + tail);
        CHECK_THROWS_AS(LocalCacheManager cache(source), std::exception);
        CHECK(fs::exists(source + "-journal"));
        fs::remove(source + "-journal");
        LocalCacheManager cache(source);
        CHECK(Access::QueryInt(cache, kLive) == 2);
    }
    SUBCASE("the database a queue was copied to") {
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        Write(target + "-journal", std::string(512, 'x') + tail);
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 0);
        CHECK(Access::QueryInt(old, kDead) == 2);
        CHECK(fs::exists(target + "-journal"));
    }
    SUBCASE("an older cache that is owed") {
        OwedQueueSource owed;
        owed.SourceKind = OwedQueueSource::Kind::Legacy;
        owed.Token = NewQueueToken();
        owed.Main = source;
        owed.Reason = "test";
        std::string error;
        REQUIRE(WriteOwedQueues(target, {owed}, error));
        Write(source, "not a database, so its bytes are taken");
        Write(source + "-journal", std::string(512, 'x') + tail);
        LocalCacheManager cache(target);
        CHECK(OwedCount(target) == 1);
    }
    SUBCASE("an ordinary journal does not matter") {
        Write(source + "-journal", tail + std::string(512, 'x'));
        LocalCacheManager cache(source);
        CHECK(Access::QueryInt(cache, kLive) == 2);
    }
}

TEST_CASE("queue survival: ids at the end of the range do not cost another cache its queue") {
    for (const char* const id : {"9223372036854775806", "9007199254740991"}) {
        CAPTURE(id);
        TempDir dir;
        const std::string best = dir.File("best.sqlite");
        const std::string other = dir.File("other.sqlite");
        const std::string target = dir.File("new.sqlite");
        MakeCache(best, 3);
        MakeCache(other, 2);
        {
            SQLite::Database raw(best, SQLite::OPEN_READWRITE);
            raw.exec("INSERT INTO pending_creates (id, payload, created_at) VALUES (" + std::string(id) + ", '{}', 1)");
        }
        (void)ImportLegacyLocalCacheIfNeeded(target, {best, other}, Quick());
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 5);
        CHECK(cache.EnqueuePendingCreate(kSite, "{}") > 0);
        CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM pending_creates WHERE id > 1000") == 0);
    }
}

TEST_CASE("queue survival: a database without ids left keeps the other queue owed") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    const std::string late = dir.File("late.sqlite");
    MakeCache(late, 2);
    MakeCache(db, 1);
    {
        SQLite::Database raw(db, SQLite::OPEN_READWRITE);
        SQLite::Statement insert(raw, "INSERT INTO pending_creates (id, payload, created_at) VALUES (?, '{}', 1)");
        insert.bind(1, static_cast<std::int64_t>(kMaxQueueNumber + 1));
        insert.exec();
    }
    OwedQueueSource owed;
    owed.SourceKind = OwedQueueSource::Kind::Legacy;
    owed.Token = NewQueueToken();
    owed.Main = late;
    owed.Reason = "test";
    std::string error;
    REQUIRE(WriteOwedQueues(db, {owed}, error));
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 2); // its own rows only, and nothing half copied
    CHECK(OwedCount(db) == 1);
    CHECK(cache.OwedLegacyCaches() == std::vector<std::string>{late});
}

TEST_CASE("queue survival: one open looks at a bounded number of markers in an imported file") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    const char* const markers = "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_source:%'";
    MakeCache(db, 1);
    {
        SQLite::Database raw(db, SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO cache_meta (key, value) VALUES ('queue_source:long', 'a' || char(0) || printf('%.*c', "
                 "65537, 'x'))");
        raw.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 300) "
                 "INSERT INTO cache_meta (key, value) SELECT 'queue_source:' || i, 'nowhere' FROM n");
    }
    {
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, markers) == 1 + 300 - 256);
    }
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, markers) == 1); // the oversized one is never read
}

TEST_CASE("queue survival: only a table with ordinary schema text is taken for one") {
    SQLite::Database db(":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("CREATE TABLE plain (id INTEGER)");
    CHECK(IsPlainTable(db, "plain"));
    CHECK_FALSE(HoldsForeignSchema(db));
    db.exec("PRAGMA writable_schema = ON");
    db.exec("UPDATE sqlite_master SET sql = 'CREATE' || char(10) || 'VIRTUAL TABLE plain USING other' "
            "WHERE name = 'plain'");
    CHECK_FALSE(IsPlainTable(db, "plain"));
    CHECK(HoldsForeignSchema(db));
}

TEST_CASE("queue survival: schema entries SQLite would accept in any spelling are foreign too") {
    SQLite::Database db(":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("CREATE TABLE plain (id INTEGER)");
    db.exec("CREATE INDEX plain_id ON plain (id)");
    CHECK_FALSE(HoldsForeignSchema(db));
    db.exec("CREATE TRIGGER t AFTER INSERT ON plain BEGIN DELETE FROM plain; END");
    db.exec("PRAGMA writable_schema = ON");
    db.exec("UPDATE sqlite_master SET type = 'Trigger' WHERE name = 't'");
    CHECK(HoldsForeignSchema(db));
}

#if !defined(_WIN32)
TEST_CASE("queue survival: a journal that is no file or cannot be read is not trusted") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    const std::string journal = db + "-journal";
    Write(db, "");
    CHECK_FALSE(JournalNamesAnotherFile(db));
    Write(journal, "");
    CHECK_FALSE(JournalNamesAnotherFile(db));
    {
        const OrdinaryUser user({dir.Path.string(), journal});
        REQUIRE(::chmod(journal.c_str(), 0) == 0);
        CHECK(JournalNamesAnotherFile(db));
    }
    REQUIRE(::unlink(journal.c_str()) == 0);
    REQUIRE(::symlink("elsewhere", journal.c_str()) == 0);
    CHECK(JournalNamesAnotherFile(db));
    CHECK_THROWS_AS(LocalCacheManager cache(db), std::exception);
}

TEST_CASE("queue survival: a new database is readable for its user only") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    LocalCacheManager cache(db);
    struct stat info;
    REQUIRE(::stat(db.c_str(), &info) == 0);
    CHECK((info.st_mode & 0777) == 0600);
}
#endif

TEST_CASE("queue survival: a WAL without its database is never destroyed") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    Write(db + "-wal", "the newest rows");
    SUBCASE("nobody can tell whose it is") {
        fs::create_directories(OwedQueuesPath(db)); // not a file: reads as "not ours"
        LocalCacheManager cache(db);
        CHECK(dir.Matching("-wal.stale-").size() == 1);
    }
    SUBCASE("an older debt whose file was moved whole does not claim it") {
        OwedQueueSource source;
        source.Token = NewQueueToken();
        source.Main = db + ".corrupt-1";
        source.Wal = db + "-wal.corrupt-1";
        MakeCache(source.Main, 1);
        Write(source.Wal, "");
        std::string error;
        REQUIRE(WriteOwedQueues(db, {source}, error));
        LocalCacheManager cache(db);
        CHECK(dir.Matching("-wal.stale-").size() == 1);
        CHECK(Access::QueryInt(cache, kLive) == 1);
    }
}

TEST_CASE("queue survival R7: a row lost without an SQLite error is reported (#3061)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    {
        // The same as a zeroed cell: the record reads as NULLs, which INSERT OR IGNORE drops silently.
        SQLite::Database raw(db, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA writable_schema = ON");
        raw.exec("UPDATE sqlite_master SET sql = replace(sql, 'NOT NULL', '') WHERE name = 'pending_creates'");
        raw.exec("PRAGMA writable_schema = RESET");
        raw.exec("UPDATE pending_creates SET payload = NULL WHERE id = 1");
    }
    LocalCacheManager cache(db, Repair());
    CHECK(Access::QueryInt(cache, kLive) == 1);
    CHECK(cache.RecoveryReport().IncompleteTables == std::vector<std::string>{"pending_creates"});
}

TEST_CASE("queue survival S2-S5: an imported cache that is used again never sends a row twice (#3018)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 3);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);

    SUBCASE("S2/S4: what the target sent is gone, what it still holds comes back") {
        {
            LocalCacheManager cache(target);
            Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
                Access::Conn(cache, guard).exec("DELETE FROM pending_creates WHERE id = 1");
            });
        }
        {
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(old, kLive) == 2);
            CHECK(Access::QueryInt(old, "SELECT COUNT(*) FROM pending_creates WHERE id = 1") == 0);
            CHECK(Access::QueryInt(old, kDead) == 0);
        }
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 0);
    }
    SUBCASE("S3: stopped after the rows were taken back, only the removal over there is repeated") {
        std::vector<QueueCopyRecord> copies;
        REQUIRE(ReadQueueCopies(source, copies));
        {
            LocalCacheManager old(source);
        }
        {
            SQLite::Database other(target, SQLite::OPEN_READWRITE); // as if its commit had not happened
            other.exec("INSERT INTO pending_creates (id, payload, created_at) VALUES (2, '{}', 1)");
        }
        std::string error;
        REQUIRE(WriteQueueCopies(source, copies, error));
        {
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(old, kLive) == 3);
        }
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 0);
    }
    SUBCASE("S5: the target is gone, so the rows wait for the user") {
        fs::remove(target);
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 0);
        CHECK(Access::QueryInt(old, kDead) == 3);
        REQUIRE(old.EnqueuePendingCreate(kSite, "{}") > 3);
    }
    SUBCASE("a row queued in the source after the copy stays its own") {
        {
            // An app version that does not know the record used the source meanwhile.
            SQLite::Database raw(source, SQLite::OPEN_READWRITE);
            raw.exec("INSERT INTO pending_creates (payload, created_at) VALUES ('{\"later\":1}', 99999999999)");
        }
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 4);
    }
}

TEST_CASE("queue survival S3: stopped between the two commits, whichever file is opened first") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 3);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    {
        LocalCacheManager cache(target); // sends one row
        Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
            Access::Conn(cache, guard).exec("DELETE FROM pending_creates WHERE id = 1");
        });
    }
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(source, copies));
    REQUIRE(copies.size() == 1);
    const std::string marker =
        "{\"to\":\"" + EncodeLedgerPath(source) + "\",\"tables\":{\"pending_creates\":{\"shift\":0,\"max_id\":3}}}";
    const auto lend = [&]() {
        SQLite::Database raw(target, SQLite::OPEN_READWRITE);
        SQLite::Statement put(raw, "INSERT OR REPLACE INTO cache_meta (key, value) VALUES (?, ?)");
        put.bind(1, "queue_lent:" + copies[0].Token);
        put.bind(2, marker);
        put.exec();
    };
    SUBCASE("before the rows were stored: they stay in the target") {
        lend();
        {
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 2);
            CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_lent:%'") == 0);
        }
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 2);
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 0);
    }
    SUBCASE("after the rows were stored: the target gives them up although it is opened first") {
        fs::copy_file(target, dir.File("kept"));
        {
            LocalCacheManager old(source);
        }
        fs::remove(target);
        fs::rename(dir.File("kept"), target); // as if its last commit had not happened
        lend();
        std::string error;
        REQUIRE(WriteQueueCopies(source, copies, error));
        {
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 0);
            CHECK(Access::QueryInt(cache, kDead) == 0);
        }
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 2);
        CHECK(Access::QueryInt(old, kDead) == 0);
    }
    SUBCASE("after the rows were stored, and the index of the target's markers is damaged") {
        fs::copy_file(target, dir.File("kept"));
        {
            LocalCacheManager old(source);
        }
        fs::remove(target);
        fs::rename(dir.File("kept"), target);
        lend();
        DamageMarkerIndex(target);
        LocalCacheManager cache(target);
        CHECK(cache.RecoveryReport().Rebuilt);
        CHECK(Access::QueryInt(cache, kLive) == 0);
        CHECK(Access::QueryInt(cache, kDead) == 0);
    }
    SUBCASE("the file that was taking them is gone: the user decides") {
        lend();
        fs::remove(source);
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 0);
        CHECK(Access::QueryInt(cache, kDead) == 2);
    }
}

TEST_CASE("queue survival S3c: a write error in the middle of a take-back leaves each row with one owner") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 3);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    {
        LocalCacheManager cache(target);
    }
    {
        SQLite::Database raw(source, SQLite::OPEN_READWRITE); // the second of the three commits fails
        raw.exec("CREATE TRIGGER refuse BEFORE INSERT ON cache_meta WHEN NEW.key LIKE 'queue_taken_back%' "
                 "BEGIN SELECT RAISE(FAIL, 'refused'); END");
    }
    const char* const lent = "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_lent:%'";
    SUBCASE("the other database is told that it keeps them") {
        {
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(old, kLive) == 0);
            CHECK(Access::QueryInt(old, kDead) == 3); // waiting for the user, with the reason
        }
        {
            SQLite::Database raw(target, SQLite::OPEN_READONLY);
            CHECK(raw.execAndGet(lent).getInt() == 0);
        }
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == 3);
        CHECK(Access::QueryInt(cache, kDead) == 0);
    }
    SUBCASE("that cannot be told either: nothing is settled, and the next open does it") {
        {
            const DenyMetaDeletes deny(target);
            CHECK_THROWS(LocalCacheManager(source));
        }
        std::vector<QueueCopyRecord> copies;
        REQUIRE(ReadQueueCopies(source, copies));
        CHECK(copies.size() == 1);
        {
            SQLite::Database raw(target, SQLite::OPEN_READONLY);
            CHECK(raw.execAndGet(lent).getInt() == 1);
        }
        {
            SQLite::Database raw(source, SQLite::OPEN_READWRITE);
            raw.exec("DROP TRIGGER refuse");
        }
        SUBCASE("the source first") {
            LocalCacheManager old(source);
            CHECK(Access::QueryInt(old, kLive) == 3);
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 0);
            CHECK(Access::QueryInt(cache, kDead) == 0);
        }
        SUBCASE("the target first") {
            LocalCacheManager cache(target);
            CHECK(Access::QueryInt(cache, kLive) == 3);
            CHECK(Access::QueryInt(cache, kDead) == 0);
        }
    }
}

TEST_CASE("queue survival I10: an older cache whose repair was cut short is imported, and the user is told") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 5);
    const OwedQueueSource damaged = StopAfterMainMoved(source);
    int queuedSince = 0;
    SUBCASE("stopped before the fresh file was made") {}
    SUBCASE("stopped before the rows were copied back") {
        MakeCache(dir.File("fresh"), 0); // opened at its own place, it would settle the debt
        fs::rename(dir.File("fresh"), source);
    }
    SUBCASE("used since, while the rows could not be copied") {
        fs::create_directories(damaged.Main + ".salvage/in-the-way");
        MakeCache(source, 2);
        fs::remove_all(damaged.Main + ".salvage");
        queuedSince = 2;
    }
    REQUIRE(OwedCount(source) == 1);
    (void)ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
    for (int start = 0; start < 2; ++start) { // at every start, until it is done
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, kLive) == queuedSince);
        const std::vector<OlderQueue> found = cache.FindOlderQueues({source}, nullptr);
        REQUIRE(found.size() == 1);
        CHECK(found[0].Path == source);
        CHECK(found[0].Rows == kUnknownRows);
    }
    CHECK(OwedCount(source) == 1); // an older file may be anybody's: its repair is not finished from here
    CHECK(fs::exists(damaged.Main));
    {
        LocalCacheManager old(source); // the user goes back to it: the repair is finished
        CHECK(Access::QueryInt(old, kLive) == 5 + queuedSince);
        CHECK(Access::QueryInt(old, kDead) == 0);
    }
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 0); // nothing is in both
    const std::vector<OlderQueue> found = cache.FindOlderQueues({source}, nullptr);
    REQUIRE(found.size() == 1);
    CHECK(found[0].Rows == 5 + queuedSince); // and they can be taken over
}

TEST_CASE("queue survival I11: changes that can be counted are offered while a repair is unfinished") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    MakeCache(source, 5);
    const OwedQueueSource damaged = StopAfterMainMoved(source);
    fs::create_directories(damaged.Main + ".salvage/in-the-way");
    MakeCache(source, 2);
    {
        LocalCacheManager cache(dir.File("new.sqlite"));
        std::vector<OlderQueue> found = cache.FindOlderQueues({source}, nullptr);
        REQUIRE(found.size() == 1);
        CHECK(found[0].Rows == 2);
        CHECK(cache.TakeOverOlderQueues({source}, "moved", nullptr).Rows == 2);
        CHECK(Access::QueryInt(cache, kLive) == 2);
        found = cache.FindOlderQueues({source}, nullptr);
        REQUIRE(found.size() == 1);
        CHECK(found[0].Rows == kUnknownRows); // the five are still to come
    }
    fs::remove_all(damaged.Main + ".salvage");
    {
        LocalCacheManager old(source); // finishes the repair, and takes the two back
        CHECK(Access::QueryInt(old, kLive) == 7);
        CHECK(Access::QueryInt(old, kDead) == 0);
    }
    LocalCacheManager cache(dir.File("new.sqlite"));
    CHECK(Access::QueryInt(cache, kLive) == 0);
}

TEST_CASE("queue survival I12: a list beside an older cache makes nobody write, open or name a file") {
    TempDir dir;
    const std::string other = dir.File("other.sqlite");
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(other, 2);
    MakeCache(source, 3);
    OwedQueueSource owed;
    owed.SourceKind = OwedQueueSource::Kind::Legacy;
    owed.Token = NewQueueToken();
    owed.Main = other;
    owed.Reason = "it was locked";
    std::string error;
    REQUIRE(WriteOwedQueues(source, {owed}, error));
    Logger::Instance().Clear();
    const LegacyCacheImportResult result = ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
    CHECK(result.Kind == LegacyCacheImportKind::Imported);
    const std::vector<LogEntry> log = Logger::Instance().GetEntriesSnapshot();
    CHECK(std::any_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find("still owed the queued changes of 1 older cache(s)") != std::string::npos;
    }));
    CHECK(std::none_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find("other.sqlite") != std::string::npos; // the list came with the file
    }));
    CHECK(result.OwedCandidates.empty());
    CHECK(result.OtherCandidates.empty());
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 3);
    CHECK(cache.FindOlderQueues({source}, nullptr).empty());
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(other, copies));
    CHECK(copies.empty());
    CHECK(OwedCount(source) == 1); // the older cache takes that queue over when it is opened itself
}

TEST_CASE("queue survival I12: looking at an older cache with an unfinished repair does not change its files") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    MakeCache(source, 5);
    const OwedQueueSource damaged = StopAfterMainMoved(source);
    MakeCache(dir.File("fresh"), 0);
    fs::rename(dir.File("fresh"), source);
    const auto bytesOf = [](const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const std::string before = bytesOf(source);
    const std::string damagedBefore = bytesOf(damaged.Main);
    REQUIRE_FALSE(before.empty());
    LocalCacheManager cache(dir.File("new.sqlite"));
    REQUIRE(cache.FindOlderQueues({source}, nullptr).size() == 1);
    CHECK(bytesOf(source) == before);
    CHECK(bytesOf(damaged.Main) == damagedBefore);
    CHECK(OwedCount(source) == 1);
}

TEST_CASE("queue survival S2: rows stay with a target that another session is using") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 3);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager running(target);
    LocalCacheManager old(source);
    CHECK(Access::QueryInt(running, kLive) == 3);
    CHECK(Access::QueryInt(old, kLive) == 0);
    CHECK(Access::QueryInt(old, kDead) == 0);
}

TEST_CASE("queue survival: a damaged source whose rows were copied does not bring them back as new") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 3);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    {
        LocalCacheManager cache(target); // sends one row
        Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
            Access::Conn(cache, guard).exec("DELETE FROM pending_creates WHERE id = 1");
        });
    }
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(source, copies));
    OwedQueueSource damaged = StopAfterMainMoved(source);
    damaged.Copies.push_back(copies.at(0).Token);
    std::string error;
    REQUIRE(WriteOwedQueues(source, {damaged}, error));
    fs::create_directories(damaged.Main + ".salvage/in-the-way");
    {
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 0); // nothing yet, and the record is still needed
        REQUIRE(old.EnqueuePendingCreate(kSite, "{\"new\":1}") > 0);
    }
    REQUIRE(ReadQueueCopies(source, copies));
    CHECK(copies.size() == 1);
    fs::remove_all(damaged.Main + ".salvage");
    for (int start = 0; start < 2; ++start) {
        LocalCacheManager old(source);
        CHECK(Access::QueryInt(old, kLive) == 1); // only what was queued since
        CHECK(Access::QueryInt(old, kDead) == 3);
    }
    REQUIRE(ReadQueueCopies(source, copies));
    CHECK(copies.empty());
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue survival I4: a copy stopped before \"done\" is confirmed when it is first opened") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(source, copies));
    REQUIRE(copies.size() == 1);
    copies[0].Done = false;
    std::string error;
    REQUIRE(WriteQueueCopies(source, copies, error));
    {
        LocalCacheManager cache(target);
        CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_source:%'") == 0);
    }
    REQUIRE(ReadQueueCopies(source, copies));
    REQUIRE(copies.size() == 1);
    CHECK(copies[0].Done);
    fs::remove(target); // so this no longer reads as "never made", which would send the rows again
    LocalCacheManager old(source);
    CHECK(Access::QueryInt(old, kLive) == 0);
    CHECK(Access::QueryInt(old, kDead) == 2);
}

TEST_CASE("queue survival: without a record beside the older file nothing is copied") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    fs::create_directories(QueueCopiedPath(source) + "/in-the-way");
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind ==
          LegacyCacheImportKind::UseLegacyThisSession);
    CHECK_FALSE(fs::exists(target));
}

TEST_CASE("queue survival: an interrupted change of a rollback-journal cache is not imported half done") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    {
        LocalCacheManager cache(source);
        for (int i = 0; i < 40; ++i) {
            REQUIRE(cache.EnqueuePendingCreate(kSite, std::string(3000, 'x')) > 0);
        }
    }
    {
        SQLite::Database db(source, SQLite::OPEN_READWRITE);
        SQLite::Statement(db, "PRAGMA journal_mode = DELETE").executeStep();
        db.exec("PRAGMA cache_size = 1"); // pages of the open transaction reach the file
        db.exec("BEGIN");
        db.exec("DELETE FROM pending_creates WHERE id > 1");
        fs::copy_file(source, dir.File("main"));
        fs::copy_file(source + "-journal", dir.File("journal"));
        db.exec("ROLLBACK");
    }
    fs::rename(dir.File("main"), source);
    fs::rename(dir.File("journal"), source + "-journal");
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
    INFO(r.Detail << " kind=" << static_cast<int>(r.Kind) << " owed=" << r.OwedCandidates.size());
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 40);
}

TEST_CASE("queue survival: a planted record cannot make the app look at other files") {
    TempDir dir;
    CHECK(IsFollowableTarget(dir.File("x.sqlite"), dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget("", dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget("x.sqlite", dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget("../x.sqlite", dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget(dir.File("x\n.sqlite"), dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget(dir.File("x.sqlite") + std::string("\0", 1), dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget("//evil.example/s/x.sqlite", dir.File("y.sqlite")));
    CHECK_FALSE(IsFollowableTarget("//?/C:/x.sqlite", "//?/C:/y.sqlite"));
#if !defined(_WIN32)
    CHECK(IsFollowableTarget("//Files/Me/x.sqlite", "//files/me/y.sqlite")); // a profile kept on a share
    CHECK_FALSE(IsFollowableTarget("//files/other/x.sqlite", "//files/me/y.sqlite"));
#endif

    const std::string db = dir.File("cache.sqlite");
    const std::string victim = dir.File("victim.sqlite");
    MakeCache(db, 2);
    MakeCache(victim, 2);
    Write(QueueCopiedPath(db), "{\"v\":1,\"copies\":[{\"token\":\"t\",\"target\":\"//evil.example/s/x.sqlite\","
                               "\"done\":false,\"tables\":{\"pending_creates\":{\"max_id\":9223372036854775807}}}]}");
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(db, copies));
    REQUIRE(copies.size() == 1);
    CHECK(copies[0].Target.empty());
    CHECK(copies[0].Tables["pending_creates"].MaxId == kMaxQueueNumber);
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 0); // kept for the user to look at, not sent and not lost
    CHECK(Access::QueryInt(cache, kDead) == 2);
}

TEST_CASE("queue survival: a planted debt names only a quarantined file beside the database") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    const std::vector<std::string> suffixes = {"/../victim.sqlite", ".corrupt-1/../victim", ".corrupt-", ".bak",
                                               ".corrupt-1%00"};
    for (const std::string& suffix : suffixes) {
        CAPTURE(suffix);
        Write(OwedQueuesPath(db),
              "{\"v\":1,\"owed\":[{\"kind\":\"quarantine\",\"token\":\"t\",\"suffix\":\"" + suffix + "\"}]}");
        CHECK(OwedCount(db) == 0);
    }
}

TEST_CASE("queue survival: an inherited record speaks only about rows of the file it was beside") {
    TempDir dir;
    const std::string planted = dir.File("planted.sqlite");
    const std::string genuine = dir.File("genuine.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(planted, 1);
    MakeCache(genuine, 3);
    std::string error;
    QueueCopyRecord record;
    record.Token = "t";
    record.Target = dir.File("gone.sqlite");
    record.Done = true;
    record.Tables["pending_creates"].MaxId = kMaxQueueNumber;
    REQUIRE(WriteQueueCopies(planted, {record}, error));
    {
        SQLite::Database holder(genuine, SQLite::OPEN_READWRITE);
        holder.exec("PRAGMA locking_mode = EXCLUSIVE");
        holder.exec("BEGIN EXCLUSIVE");
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {planted, genuine}, Quick()).Kind ==
                LegacyCacheImportKind::Imported);
    }
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 3);
    CHECK(Access::QueryInt(cache, kDead) == 1);
}

TEST_CASE("queue survival: an edit keeps its account and its sent value, and a discarded one is never queued, wherever "
          "they go") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    std::int64_t kept = 0;
    std::int64_t discarded = 0;
    {
        LocalCacheManager old(source);
        PendingFieldEditRecord sent;
        sent.BackendKey = "Linear@x#1";
        sent.IssueKey = "ABC-1";
        sent.FieldId = "summary";
        sent.FieldsPayloadJson = "{}";
        sent.QueuedAccount = "account";
        sent.HasSentDisplayValue = true;
        sent.SentDisplayValue = "New title";
        kept = old.AddPendingFieldEdit(sent);
        discarded = old.EnqueuePendingFieldEdit("Linear@x#1", "ABC-2", "summary", "{}", "", "", false, "account");
        REQUIRE(old.DiscardPendingRow(SyncQueue::FieldEdits, discarded));
    }
    const auto check = [&](LocalCacheManager& cache) {
        const std::vector<PendingFieldEditRecord> live = cache.LoadPendingFieldEdits();
        REQUIRE(live.size() == 1);
        CHECK(live[0].IssueKey == "ABC-1");
        CHECK(live[0].QueuedAccount == "account");
        CHECK(live[0].HasSentDisplayValue);
        CHECK(live[0].SentDisplayValue == "New title");
        const std::vector<DeadPendingFieldEdit> dead = cache.LoadDeadPendingFieldEdits();
        REQUIRE(dead.size() == 1);
        CHECK(dead[0].IssueKey == "ABC-2");
        CHECK(dead[0].TerminalReason == kDiscardedByUserReason);
        CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM pending_field_edits_dead WHERE queued_account = "
                                      "'account'") == 1);
    };
    SUBCASE("a repair") {
        LocalCacheManager cache(source, Repair());
        REQUIRE(cache.RecoveryReport().Rebuilt);
        check(cache);
    }
    SUBCASE("a new location, and back") {
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        {
            LocalCacheManager cache(target);
            check(cache);
        }
        {
            LocalCacheManager old(source);
            check(old);
        }
        LocalCacheManager cache(target);
        CHECK(cache.LoadPendingFieldEdits().empty());
        CHECK(cache.LoadDeadPendingFieldEdits().empty());
    }
    SUBCASE("discarded at the new location") {
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        {
            LocalCacheManager cache(target);
            REQUIRE(cache.DiscardPendingRow(SyncQueue::FieldEdits, cache.LoadPendingFieldEdits().at(0).Id));
        }
        LocalCacheManager old(source);
        CHECK(old.LoadPendingFieldEdits().empty());
        const std::vector<DeadPendingFieldEdit> dead = old.LoadDeadPendingFieldEdits();
        REQUIRE(dead.size() == 2);
        CHECK(dead[0].TerminalReason == kDiscardedByUserReason);
        CHECK(dead[1].TerminalReason == kDiscardedByUserReason);
    }
    SUBCASE("a new location that cannot say what it sent") {
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
        Write(target, std::string(4096, 'x'));
        LocalCacheManager old(source);
        CHECK(old.LoadPendingFieldEdits().empty());
        CHECK(old.LoadDeadPendingFieldEdits().size() == 2);
        REQUIRE(old.RestoreDeadPendingFieldEdit(kept)); // the user checked the tracker
        REQUIRE(old.LoadPendingFieldEdits().size() == 1);
        CHECK(old.LoadPendingFieldEdits()[0].QueuedAccount == "account");
        CHECK(old.LoadPendingFieldEdits()[0].SentDisplayValue == "New title");
    }
}

TEST_CASE("queue survival: column names of an imported file never become SQL") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    MakeCache(source, 1);
    const std::string evil = "\"payload) SELECT 1; --\"";
    {
        SQLite::Database raw(source, SQLite::OPEN_READWRITE);
        raw.exec("ALTER TABLE pending_creates ADD COLUMN " + evil + " TEXT");
        raw.exec("ALTER TABLE pending_creates_dead ADD COLUMN " + evil + " TEXT");
        CopiedQueueRows rows;
        rows.MaxId = 1;
        CHECK(ParkCopiedRows(raw, kQueueTablePairs[0], rows, 0, "") == 1);
    }
    LocalCacheManager cache(source);
    CHECK(Access::QueryInt(cache, kDead) == 1);
}

#if !defined(_WIN32)
TEST_CASE("queue survival: state files and quarantined files of another user are not trusted") {
    if (::geteuid() != 0) {
        MESSAGE("only root can give a file to somebody else");
        return;
    }
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 1);
    OwedQueueSource source;
    source.Token = NewQueueToken();
    source.Main = db + ".corrupt-1";
    source.Wal = db + "-wal.corrupt-1";
    MakeCache(source.Main, 2);
    std::string error;
    REQUIRE(WriteOwedQueues(db, {source}, error));
    std::string theirs;
    SUBCASE("the list") { theirs = OwedQueuesPath(db); }
    SUBCASE("the file it names") { theirs = source.Main; }
    REQUIRE(::chown(theirs.c_str(), 65534, static_cast<gid_t>(-1)) == 0);
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 1);
}
#endif

TEST_CASE("queue survival: state files that are not ours are read as empty and never throw") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    const std::vector<std::string> hostile = {"",
                                              "[",
                                              "{}",
                                              "null",
                                              std::string(5000, '['),
                                              "{\"owed\":[{\"kind\":\"quarantine\",\"main\":\"/../../etc/x\"}]}"};
    for (const std::string& text : hostile) {
        CAPTURE(text.substr(0, 40));
        Write(OwedQueuesPath(db), text);
        Write(QueueCopiedPath(db), text);
        LocalCacheManager cache(db);
        CHECK(Access::QueryInt(cache, kDead) == 0);
    }
}
