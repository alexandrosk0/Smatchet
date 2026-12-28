// What happens today to queued writes when a cache is imported or repaired: the losses and double sends of #3018,
// #3019, #3060, #3061, #3063-#3067 and #3010. The fixes change these expectations.

#include <doctest/doctest.h>

#include "Persistence/LocalCacheLocationMigration.h"
#include "../support/LocalCacheManagerTestAccess.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace smatchet::persistence;

namespace {

namespace fs = ghc::filesystem;
using Access = LocalCacheManagerTestAccess;

const char* const kSite = "Jira@test#1";
const char* const kLive = "SELECT COUNT(*) FROM pending_creates";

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

#if !defined(_WIN32)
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
#endif

} // namespace

TEST_CASE("queue today: an imported cache that is used again still has its rows, so they are sent twice (#3018)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager old(source);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(old, kLive) == 2);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue today: a WAL left at the target is replayed over the import (#3067)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    {
        SQLite::Database earlier(target, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        earlier.exec("PRAGMA journal_mode = WAL");
        earlier.exec("CREATE TABLE earlier (v TEXT)");
        fs::copy_file(target + "-wal", dir.File("kept"));
    }
    fs::remove(target);
    fs::rename(dir.File("kept"), target + "-wal");
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 0);
}

TEST_CASE("queue today: the queue of a cache that was locked during the import never arrives (#3064)") {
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
        REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {best, locked}, Quick()).Kind ==
                LegacyCacheImportKind::Imported);
        holder.exec("ROLLBACK");
    }
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {best, locked}, Quick()).Kind == LegacyCacheImportKind::NotNeeded);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 2);
}

TEST_CASE("queue today: a cache one session uses in place is imported by another one (#3063)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 1);
    LegacyCacheImportOptions failing = Quick();
    failing.PublishForTest = [](const std::string&, const std::string&) { return EACCES; };
    REQUIRE(ImportLegacyLocalCacheIfNeeded(target, {source}, failing).Kind ==
            LegacyCacheImportKind::UseLegacyThisSession);
    LocalCacheManager borrowed(source);
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::Imported);
    REQUIRE(borrowed.EnqueuePendingCreate(kSite, "{}") > 0);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 1); // the write made meanwhile stays behind
}

TEST_CASE("queue today: a damaged only cache gives up nothing (#3019)") {
    TempDir dir;
    const std::string source = dir.File("old.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    long long offset = 0;
    {
        SQLite::Database db(source, SQLite::OPEN_READWRITE);
        offset = (db.execAndGet("SELECT rootpage FROM sqlite_master WHERE name = 'pending_actions'").getInt64() - 1) *
                 db.execAndGet("PRAGMA page_size").getInt64();
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
    }
    {
        std::fstream f(source.c_str(), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(static_cast<std::streamoff>(offset));
        f.put('\x01');
        REQUIRE(f.good());
    }
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {source}, Quick()).Kind == LegacyCacheImportKind::LegacyUnreadable);
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 0);
    CHECK_FALSE(cache.RecoveryReport().Rebuilt); // and says nothing
}

#if !defined(_WIN32)
TEST_CASE("queue today: a cache that cannot be looked at is taken for missing (#3065)") {
    TempDir dir;
    REQUIRE(::symlink("loop", dir.File("loop").c_str()) == 0); // every look below it fails with ELOOP
    const std::string target = dir.File("new.sqlite");
    CHECK(ImportLegacyLocalCacheIfNeeded(target, {dir.File("loop/old.sqlite")}, Quick()).Kind ==
          LegacyCacheImportKind::CreatedEmpty);
    CHECK(fs::exists(target)); // so no later start looks again
}

TEST_CASE("queue today: a WAL-mode cache in a read-only folder is not imported (#3066)") {
    TempDir dir;
    const std::string folder = dir.File("read only");
    fs::create_directories(folder);
    const std::string source = folder + "/old.sqlite";
    const std::string target = dir.File("new.sqlite");
    MakeCache(source, 2);
    const OrdinaryUser user({dir.Path.string(), folder, source});
    REQUIRE(::chmod(folder.c_str(), 0555) == 0);
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(target, {source}, Quick());
    CHECK(::chmod(folder.c_str(), 0755) == 0);
    CHECK(r.Kind != LegacyCacheImportKind::Imported);
    CHECK_FALSE(fs::exists(target));
}
#endif

TEST_CASE("queue today: one row with an extreme id costs another cache its queue") {
    TempDir dir;
    const std::string best = dir.File("best.sqlite");
    const std::string other = dir.File("other.sqlite");
    const std::string target = dir.File("new.sqlite");
    MakeCache(best, 3);
    MakeCache(other, 2);
    {
        SQLite::Database raw(best, SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO pending_creates (id, payload, created_at) VALUES (9223372036854775806, '{}', 1)");
    }
    (void)ImportLegacyLocalCacheIfNeeded(target, {best, other}, Quick());
    LocalCacheManager cache(target);
    CHECK(Access::QueryInt(cache, kLive) == 4);
}

TEST_CASE("queue today: a repair that is told to stop leaves the queue in the moved file (#3010)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    std::atomic<bool> abort{true};
    LocalCacheManager::OpenOptions options = Repair();
    options.Abort = &abort;
    { LocalCacheManager stopped(db, options); }
    CHECK_FALSE(dir.Matching(".corrupt-").empty());
    LocalCacheManager cache(db); // and the next start does not go back for the queue
    CHECK(Access::QueryInt(cache, kLive) == 0);
}

TEST_CASE("queue today: an ordinary start does not finish a repair that stopped after the move (#3060)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    MakeCache(db, 2);
    fs::rename(db, db + ".corrupt-1");
    LocalCacheManager cache(db);
    CHECK(Access::QueryInt(cache, kLive) == 0);
    CHECK_FALSE(cache.RecoveryReport().Rebuilt);
}

TEST_CASE("queue today: a WAL without its database is destroyed by the next open (#3060)") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    Write(db + "-wal", "the newest rows");
    { LocalCacheManager cache(db); }
    CHECK_FALSE(fs::exists(db + "-wal"));
    CHECK(dir.Matching("-wal").empty()); // nor kept under another name
}

TEST_CASE("queue today: a row lost without an SQLite error is not reported (#3061)") {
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
    CHECK(cache.RecoveryReport().IncompleteTables.empty());
}

#if !defined(_WIN32)
TEST_CASE("queue today: a repair moves a database that another session is using") {
    TempDir dir;
    const std::string db = dir.File("cache.sqlite");
    LocalCacheManager other(db);
    REQUIRE(other.EnqueuePendingCreate(kSite, "{}") > 0);
    LocalCacheManager repaired(db, Repair());
    CHECK_FALSE(dir.Matching(".corrupt-").empty());
    REQUIRE(other.EnqueuePendingCreate(kSite, "{}") > 0); // into the file that was moved aside
    CHECK(Access::QueryInt(repaired, kLive) == 1);
}
#endif
