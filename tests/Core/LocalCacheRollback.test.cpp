// Going back to an older build and forward again (#3454, #3460), on real SQLite files. The older build is played by its
// own tables, as v0.7.0 made them, and by what it does with them: it sends every row of the live queues, and one of the
// failed list only when the user asks for it.

#include <doctest/doctest.h>

#include "Persistence/LocalCacheLocationMigration.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "../../Source/Core/src/Persistence/LocalCacheQueueCopyInternal.h"
#include "../support/LocalCacheManagerTestAccess.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <future>
#include <ios>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace smatchet::persistence;

namespace {

namespace fs = ghc::filesystem;
using Access = LocalCacheManagerTestAccess;
using Texts = std::vector<std::string>;

const char* const kLive = "SELECT COUNT(*) FROM pending_creates";
const char* const kDead = "SELECT COUNT(*) FROM pending_creates_dead";

struct TempDir {
    fs::path Path;
    TempDir() {
        static std::atomic<int> counter{0};
        Path = fs::temp_directory_path() /
               ("smatchet_rollback_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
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
};

/// The published build v0.7.0 working on its cache file.
class OldBuild {
  public:
    explicit OldBuild(const std::string& path) : db_(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE) {
        db_.exec("PRAGMA journal_mode = WAL");
        db_.exec("CREATE TABLE IF NOT EXISTS pending_field_edits (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                 "issue_key TEXT NOT NULL, field_id TEXT NOT NULL, fields_payload_json TEXT NOT NULL, "
                 "original_rich_value TEXT, original_value TEXT, has_original_value INTEGER NOT NULL DEFAULT 0, "
                 "backend_key TEXT NOT NULL DEFAULT '', attempts INTEGER NOT NULL DEFAULT 0, last_error TEXT, "
                 "created_at INTEGER NOT NULL, has_merge_conflict INTEGER NOT NULL DEFAULT 0, "
                 "conflict_context_json TEXT)");
        db_.exec("CREATE TABLE IF NOT EXISTS pending_field_edits_dead (dead_id INTEGER PRIMARY KEY AUTOINCREMENT, "
                 "original_id INTEGER NOT NULL, issue_key TEXT NOT NULL, field_id TEXT NOT NULL, "
                 "fields_payload_json TEXT NOT NULL, original_rich_value TEXT, original_value TEXT, "
                 "has_original_value INTEGER NOT NULL DEFAULT 0, backend_key TEXT NOT NULL DEFAULT '', "
                 "attempts INTEGER NOT NULL, last_error TEXT, created_at INTEGER NOT NULL, "
                 "archived_at INTEGER NOT NULL, terminal_reason TEXT NOT NULL)");
        db_.exec("CREATE TABLE IF NOT EXISTS pending_creates (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                 "payload TEXT NOT NULL, backend_key TEXT NOT NULL DEFAULT '', attempts INTEGER NOT NULL DEFAULT 0, "
                 "last_error TEXT, created_at INTEGER NOT NULL)");
        db_.exec("CREATE TABLE IF NOT EXISTS pending_creates_dead (dead_id INTEGER PRIMARY KEY AUTOINCREMENT, "
                 "original_id INTEGER NOT NULL, payload TEXT NOT NULL, backend_key TEXT NOT NULL DEFAULT '', "
                 "attempts INTEGER NOT NULL, last_error TEXT, created_at INTEGER NOT NULL, "
                 "archived_at INTEGER NOT NULL, terminal_reason TEXT NOT NULL)");
        db_.exec("CREATE TABLE IF NOT EXISTS cache_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    }
    void QueueCreate(const std::string& title, std::int64_t createdAt = 1700000000) {
        SQLite::Statement insert(
            db_, "INSERT INTO pending_creates (payload, backend_key, created_at) VALUES (?, 'Jira', ?)");
        insert.bind(1, title);
        insert.bind(2, createdAt);
        insert.exec();
    }
    void QueueEdit(const std::string& issue) {
        SQLite::Statement insert(db_, "INSERT INTO pending_field_edits (issue_key, field_id, fields_payload_json, "
                                      "backend_key, created_at) VALUES (?, 'summary', '{}', 'Jira', 1700000000)");
        insert.bind(1, issue);
        insert.exec();
    }
    /// Goes online: sends every queued row, and removes it.
    Texts Send() {
        Texts sent = Column("SELECT payload FROM pending_creates ORDER BY id");
        const Texts edits = Column("SELECT issue_key FROM pending_field_edits ORDER BY id");
        sent.insert(sent.end(), edits.begin(), edits.end());
        db_.exec("DELETE FROM pending_creates");
        db_.exec("DELETE FROM pending_field_edits");
        return sent;
    }
    void SendFirstCreate() { db_.exec("DELETE FROM pending_creates WHERE id = (SELECT MIN(id) FROM pending_creates)"); }
    Texts Failed() {
        Texts failed = Column("SELECT payload FROM pending_creates_dead ORDER BY dead_id");
        const Texts edits = Column("SELECT issue_key FROM pending_field_edits_dead ORDER BY dead_id");
        failed.insert(failed.end(), edits.begin(), edits.end());
        return failed;
    }
    Texts Column(const std::string& sql) {
        Texts values;
        SQLite::Statement q(db_, sql);
        while (q.executeStep()) {
            values.push_back(q.getColumn(0).getString());
        }
        return values;
    }

  private:
    SQLite::Database db_;
};

LegacyCacheImportOptions Quick() {
    LegacyCacheImportOptions options;
    options.BusyBudgetMs = 50;
    return options;
}

/// What the newer build would send now.
Texts Waiting(LocalCacheManager& cache) {
    Texts waiting;
    for (const PendingCreate& row : cache.LoadPendingCreates()) {
        waiting.push_back(row.Payload);
    }
    for (const PendingFieldEditRecord& row : cache.LoadPendingFieldEdits()) {
        waiting.push_back(row.IssueKey);
    }
    return waiting;
}

void SendAll(LocalCacheManager& cache) {
    Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        Access::Conn(cache, guard).exec("DELETE FROM pending_creates");
        Access::Conn(cache, guard).exec("DELETE FROM pending_field_edits");
    });
}

/// Makes every page of the table's tree above the leaves point at one child only, `levels` deep: the file stays small,
/// and a scan visits the leaf about 2^levels times.
void LoopPages(const std::string& path, const std::string& table, int levels) {
    std::uint32_t root = 0;
    std::uint32_t pageSize = 0;
    std::uint32_t pages = 0;
    {
        SQLite::Database raw(path, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA journal_mode = DELETE");
        SQLite::Statement q(raw, "SELECT rootpage FROM sqlite_master WHERE name = ?");
        q.bind(1, table);
        REQUIRE(q.executeStep());
        root = q.getColumn(0).getUInt();
        pageSize = raw.execAndGet("PRAGMA page_size").getUInt();
        pages = raw.execAndGet("PRAGMA page_count").getUInt();
    }
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    std::string leaf(pageSize, '\0');
    file.seekg(static_cast<std::streamoff>(root - 1) * pageSize);
    file.read(&leaf[0], static_cast<std::streamsize>(pageSize));
    const auto put32 = [](std::string& page, std::size_t at, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            page[at + static_cast<std::size_t>(i)] = static_cast<char>((value >> (24 - 8 * i)) & 0xffu);
        }
    };
    const auto writePage = [&](std::uint32_t number, const std::string& page) {
        file.seekp(static_cast<std::streamoff>(number - 1) * pageSize);
        file.write(page.data(), static_cast<std::streamsize>(pageSize));
    };
    // An interior table page with one cell: left child, key 1, and the right-most child.
    const auto interior = [&](std::uint32_t child) {
        std::string page(pageSize, '\0');
        const std::uint32_t cell = pageSize - 5;
        page[0] = 5;
        page[4] = 1;
        page[5] = static_cast<char>((cell >> 8) & 0xffu);
        page[6] = static_cast<char>(cell & 0xffu);
        put32(page, 8, child);
        page[12] = page[5];
        page[13] = page[6];
        put32(page, cell, child);
        page[cell + 4] = 1;
        return page;
    };
    const std::uint32_t last = pages + static_cast<std::uint32_t>(levels);
    writePage(last, leaf);
    for (std::uint32_t page = pages + 1; page < last; ++page) {
        writePage(page, interior(page + 1));
    }
    writePage(root, interior(pages + 1));
    std::string header(4, '\0');
    put32(header, 0, last);
    file.seekp(28);
    file.write(header.data(), 4);
}

struct Upgrade {
    TempDir Dir;
    const std::string Old = Dir.File("old.sqlite");
    const std::string New = Dir.File("new.sqlite");
    Upgrade() {
        OldBuild old(Old);
        old.QueueCreate("one");
        old.QueueCreate("two");
        old.QueueEdit("PROJ-1");
    }
    /// Makes the older file one that cannot be told: every published version has this table.
    void HideFailedList(bool hide) {
        SQLite::Database raw(Old, SQLite::OPEN_READWRITE);
        raw.exec(hide ? "ALTER TABLE pending_creates_dead RENAME TO hidden"
                      : "ALTER TABLE hidden RENAME TO pending_creates_dead");
    }
    void Import() {
        REQUIRE(ImportLegacyLocalCacheIfNeeded(New, {Old}, Quick()).Kind == LegacyCacheImportKind::Imported);
    }
};

} // namespace

TEST_CASE("rollback: an older build does not send what the newer one took over (#3454)") {
    Upgrade up;
    up.Import();
    {
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache) == Texts{"one", "two", "PROJ-1"});
        CHECK(cache.OlderCachesNotTold().empty());
        SendAll(cache);
    }
    {
        OldBuild old(up.Old);
        CHECK(old.Send().empty());
        CHECK(old.Failed() == Texts{"one", "two", "PROJ-1"}); // nothing is deleted: the user can still see them
        const Texts why = old.Column("SELECT last_error FROM pending_creates_dead");
        REQUIRE(why.size() == 2);
        CHECK(why[0].find(up.New) != std::string::npos);
    }
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache).empty());
    CHECK(Access::QueryInt(cache, kDead) == 0);
}

TEST_CASE("rollback: a create that was being sent keeps its claim when its row moves to the newer database") {
    const char* const claimed = "SELECT COUNT(*) FROM pending_creates WHERE claimed_at <> 0 AND claimed_by <> ''";
    Upgrade up;
    {
        LocalCacheManager used(up.Old); // a build that knows claims stopped during the send
        REQUIRE(used.ClaimPendingCreate(1));
    }
    SUBCASE("an import") { up.Import(); }
    SUBCASE("a take-over the user asked for") {
        LocalCacheManager cache(up.New);
        REQUIRE(cache.TakeOverOlderQueues({up.Old}, "").Rows == 3);
    }
    SUBCASE("an import, then a repair") {
        up.Import();
        LocalCacheManager::OpenOptions repair;
        repair.QuarantineExistingFile = true;
        LocalCacheManager cache(up.New, repair);
    }
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache) == Texts{"one", "two", "PROJ-1"});
    CHECK(Access::QueryInt(cache, claimed) == 1);
    CHECK_FALSE(cache.ClaimPendingCreate(cache.LoadPendingCreates().front().Id)); // so it is never sent as a new one
}

TEST_CASE("rollback: stopped after the copy was published, before the older file was told") {
    Upgrade up;
    up.Import(); // the process ends here: the new file was never opened

    SUBCASE("the next start tells it") {
        { LocalCacheManager cache(up.New); }
        OldBuild old(up.Old);
        CHECK(old.Send().empty());
    }
    SUBCASE("what an older build sent meanwhile is not sent again, and the user sees it") {
        { OldBuild(up.Old).SendFirstCreate(); }
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache) == Texts{"two", "PROJ-1"});
        CHECK(Access::QueryInt(cache, kDead) == 1);
        CHECK(OldBuild(up.Old).Send().empty());
    }
    SUBCASE("an older build made its file anew meanwhile") {
        fs::remove(up.Old);
        {
            OldBuild old(up.Old);
            old.QueueCreate("new one", 1800000000); // has the id of "one"
        }
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache).empty()); // nobody can say what became of the three
        CHECK(Access::QueryInt(cache, kDead) == 2);
        CHECK(OldBuild(up.Old).Send() == Texts{"new one"});
    }
    SUBCASE("an older build that is running now is asked first") {
        const OldBuild old(up.Old);
        CHECK_THROWS(LocalCacheManager(up.New)); // both would send the same rows
    }
    SUBCASE("the older file was deleted: the copy is all there is") {
        fs::remove(up.Old);
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache).size() == 3);
        CHECK(cache.OlderCachesNotTold().empty());
    }
}

TEST_CASE("rollback: an older file that cannot be changed is reported") {
    Upgrade up;
    up.Import();
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE); // not a cache of ours any more: it is not written to
        raw.exec("CREATE VIEW planted AS SELECT 1");
    }
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache).size() == 3);
    CHECK(cache.OlderCachesNotTold() == Texts{up.Old});
}

TEST_CASE("rollback: the newer build using the older file again takes back what is not sent yet (#3018)") {
    Upgrade up;
    up.Import();
    {
        LocalCacheManager cache(up.New);
        cache.DeletePendingCreate(1); // sent
    }
    SUBCASE("the other database is there") {
        LocalCacheManager cache(up.Old);
        CHECK(Waiting(cache) == Texts{"two", "PROJ-1"});
        CHECK(Access::QueryInt(cache, kDead) == 0);
    }
    SUBCASE("the other database is gone: the user decides") {
        fs::remove(up.New);
        LocalCacheManager cache(up.Old);
        CHECK(Waiting(cache).empty());
        CHECK(Access::QueryInt(cache, kDead) == 2);
    }
}

TEST_CASE("rollback: what an older build queued later is reported, and taken over on request, once (#3460)") {
    Upgrade up;
    up.Import();
    {
        LocalCacheManager cache(up.New);
        CHECK(cache.FindOlderQueues({up.Old, up.New, up.Dir.File("missing.sqlite")}).empty());
        CHECK(cache.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) > 0);
        cache.DeletePendingCreate(1); // sent
    }
    {
        OldBuild old(up.Old);
        old.QueueCreate("three");
        old.QueueEdit("PROJ-2");
        LocalCacheManager cache(up.New);
        CHECK(cache.FindOlderQueues({up.Old}).empty()); // that build is running and sends them itself
    }
    {
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache) == Texts{"two", "PROJ-1"}); // nothing is taken without asking
        const std::vector<OlderQueue> found = cache.FindOlderQueues({up.Old});
        REQUIRE(found.size() == 1);
        CHECK(found[0].Path == up.Old);
        CHECK(found[0].Rows == 2);

        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "moved to {path}");
        CHECK(taken.Rows == 2);
        CHECK(taken.InUse.empty());
        CHECK(taken.Unreadable.empty());
        CHECK(taken.NotTold.empty());
        CHECK(Waiting(cache) == Texts{"two", "three", "PROJ-1", "PROJ-2"});
        CHECK(Access::QueryInt(cache, kDead) == 0); // and not the rows the older file lists as moved
        CHECK(cache.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) == 2); // else nothing would send them
        CHECK(cache.FindOlderQueues({up.Old}).empty());
        CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 0); // a second click
        CHECK(Waiting(cache).size() == 4);
    }
    {
        OldBuild old(up.Old);
        CHECK(old.Column("SELECT last_error FROM pending_creates_dead ORDER BY dead_id").back() ==
              "moved to " + up.New);
        CHECK(old.Send().empty());
        CHECK(old.Failed() == Texts{"one", "two", "three", "PROJ-1", "PROJ-2"});
        old.QueueCreate("four"); // back once more
    }
    {
        LocalCacheManager cache(up.New);
        CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 1);
        CHECK(Waiting(cache) == Texts{"two", "three", "four", "PROJ-1", "PROJ-2"});
    }
    SUBCASE("the newer build on the older file gets the rows of every copy back") {
        {
            LocalCacheManager cache(up.Old);
            CHECK(Waiting(cache) == Texts{"two", "three", "four", "PROJ-1", "PROJ-2"});
            CHECK(Access::QueryInt(cache, kDead) == 0);
        }
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache).empty());
        CHECK(cache.OlderCachesNotTold().empty());
    }
    SUBCASE("without the newer database they wait for the user") {
        fs::remove(up.New);
        LocalCacheManager cache(up.Old);
        CHECK(Waiting(cache).empty());
        CHECK(Access::QueryInt(cache, kDead) == 4);
    }
}

TEST_CASE("rollback: a take-over leaves a file that is in use alone") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    LocalCacheManager cache(up.New);
    {
        const OldBuild running(up.Old);
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 0);
        CHECK(taken.InUse == Texts{up.Old});
        CHECK(Waiting(cache).empty());
    }
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 3); // closed, and asked again
    CHECK(Waiting(cache).size() == 3);
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: an older build that made its file anew starts its ids again, and is taken over once") {
    Upgrade up;
    up.Import();
    { LocalCacheManager cache(up.New); }
    fs::remove(up.Old); // "Recreate local database" in v0.7.0; the record beside the file stays
    int rows = 1;
    SUBCASE("fewer rows than before") { rows = 1; }
    SUBCASE("as many") { rows = 2; }
    SUBCASE("more") { rows = 4; }
    {
        OldBuild old(up.Old);
        for (int i = 0; i < rows; ++i) {
            old.QueueCreate("again " + std::to_string(i), 1800000000);
        }
    }
    LocalCacheManager cache(up.New);
    REQUIRE(cache.FindOlderQueues({up.Old}).size() == 1);
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == rows);
    CHECK(cache.FindOlderQueues({up.Old}).empty());
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 0);
    CHECK(Waiting(cache).size() == static_cast<std::size_t>(3 + rows));
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: rows taken over get their new site key although a newer build had used the older file") {
    Upgrade up;
    { // borrowed for one session: the one-time steps ran on the older file, and it says so
        LocalCacheManager borrowed(up.Old);
        CHECK(borrowed.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) == 3);
    }
    up.Import();
    { LocalCacheManager cache(up.New); }
    OldBuild(up.Old).QueueCreate("three");
    LocalCacheManager cache(up.New);
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 1);
    CHECK(cache.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) == 1);
}

TEST_CASE("rollback: the one-time project sweep is not run again over changes of this app") {
    const std::string flag = "legacy_project_swept_v1"; // every published version has run it on its own rows
    Upgrade up;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO cache_meta (key, value) VALUES ('" + flag + "', '1')");
    }
    up.Import();
    LocalCacheManager cache(up.New);
    CHECK(cache.HasCacheMetaFlag(flag));
    SUBCASE("after a take-over") { OldBuild(up.Old).QueueCreate("three"); }
    SUBCASE("after a take-over from a file that was never swept") {
        fs::remove(up.Old);
        OldBuild(up.Old).QueueCreate("three", 1800000000);
    }
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 1);
    CHECK(cache.HasCacheMetaFlag(flag));
}

TEST_CASE("rollback: stopped between the two databases while the older file is told") {
    Upgrade up;
    up.Import();
    { OldBuild(up.Old).SendFirstCreate(); }
    SUBCASE("the older file did not take the change") {
        {
            SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
            raw.exec("ALTER TABLE pending_creates_dead RENAME TO hidden"); // it fails there, whatever comes before
        }
        for (int start = 0; start < 2; ++start) {
            LocalCacheManager cache(up.New);
            CHECK(cache.OlderCachesNotTold() == Texts{up.Old});
            CHECK(Waiting(cache).size() == 3); // and costs no row here
        }
        {
            SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
            raw.exec("ALTER TABLE hidden RENAME TO pending_creates_dead");
        }
        LocalCacheManager cache(up.New);
        CHECK(cache.OlderCachesNotTold().empty());
        CHECK(Waiting(cache) == Texts{"two", "PROJ-1"});
        CHECK(Access::QueryInt(cache, kDead) == 1);
        CHECK(OldBuild(up.Old).Send().empty());
    }
    SUBCASE("both did, and only the note is left") {
        std::string note;
        {
            SQLite::Database raw(up.New, SQLite::OPEN_READWRITE);
            note = raw.execAndGet("SELECT value FROM cache_meta WHERE key LIKE 'queue_source:%'").getString();
        }
        { LocalCacheManager cache(up.New); }
        {
            SQLite::Database raw(up.New, SQLite::OPEN_READWRITE);
            SQLite::Statement put(raw, "INSERT INTO cache_meta (key, value) SELECT 'queue_source:' || substr(key, "
                                       "length('queue_carried:') + 1), ? FROM cache_meta WHERE key LIKE "
                                       "'queue_carried:%'");
            put.bind(1, note);
            REQUIRE(put.exec() == 1);
        }
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache) == Texts{"two", "PROJ-1"}); // the emptied list there says nothing about these
        CHECK(Access::QueryInt(cache, kDead) == 1);
        CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_source:%'") == 0);
    }
}

TEST_CASE("rollback: stopped after this database was changed, before the older file was (H2)") {
    Upgrade up;
    up.Import();
    { OldBuild(up.Old).SendFirstCreate(); }
    const std::string before = up.Dir.File("before.sqlite");
    fs::copy_file(up.Old, before);
    std::string token;
    std::string note;
    {
        SQLite::Database raw(up.New, SQLite::OPEN_READWRITE);
        SQLite::Statement q(raw, "SELECT key, value FROM cache_meta WHERE key LIKE 'queue_source:%'");
        REQUIRE(q.executeStep());
        token = q.getColumn(0).getString();
        note = q.getColumn(1).getString();
    }
    { LocalCacheManager cache(up.New); }
    fs::copy_file(before, up.Old, fs::copy_options::overwrite_existing); // its transaction was rolled back
    {
        SQLite::Database raw(up.New, SQLite::OPEN_READWRITE);
        SQLite::Statement put(raw, "INSERT INTO cache_meta (key, value) VALUES (?, ?)");
        put.bind(1, token);
        put.bind(2, note);
        put.exec();
    }
    LocalCacheManager cache(up.New);
    CHECK(cache.OlderCachesNotTold().empty());
    CHECK(Waiting(cache) == Texts{"two", "PROJ-1"});
    CHECK(Access::QueryInt(cache, kDead) == 1); // listed once
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: the statement limit ends a scan without an end, and a restart gives a new budget") {
    Upgrade up;
    LoopPages(up.Old, "pending_creates", 60);
    SQLite::Database raw(up.Old, SQLite::OPEN_READONLY);
    std::atomic<bool> abort{false};
    {
        StatementLimit limit(raw, 50, &abort);
        CHECK_THROWS_AS(raw.execAndGet("SELECT SUM(length(payload)) FROM pending_creates"), SQLite::Exception);
        limit.Restart();
        CHECK(raw.execAndGet("SELECT COUNT(*) FROM cache_meta").getInt() >= 0);
        abort.store(true);
        limit.Restart();
        CHECK_THROWS_AS(raw.execAndGet("SELECT SUM(length(payload)) FROM pending_creates"), SQLite::Exception);
    }
    CHECK(raw.execAndGet("SELECT COUNT(*) FROM cache_meta").getInt() >= 0); // no handler left behind
}

TEST_CASE("rollback: stopped after a take-over, before the older file was told (T2)") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("ALTER TABLE pending_creates_dead RENAME TO hidden");
    }
    {
        LocalCacheManager cache(up.New);
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 3);
        CHECK(taken.NotTold == Texts{up.Old});
        CHECK(cache.FindOlderQueues({up.Old}).empty()); // they are here, and not offered again
    }
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("ALTER TABLE hidden RENAME TO pending_creates_dead");
    }
    LocalCacheManager cache(up.New);
    CHECK(cache.OlderCachesNotTold().empty());
    CHECK(Waiting(cache).size() == 3);
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: a record that could not be left beside the older file is not forgotten") {
    Upgrade up;
    up.Import();
    fs::remove(up.Old + ".queue-copied"); // what an import from a read-only folder leaves
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("ALTER TABLE pending_creates_dead RENAME TO hidden");
    }
    {
        LocalCacheManager cache(up.New);
        CHECK(cache.OlderCachesNotTold() == Texts{up.Old});
        fs::remove(up.Old + ".queue-copied");
        CHECK(cache.FindOlderQueues({up.Old}).empty()); // the three are here
    }
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("ALTER TABLE hidden RENAME TO pending_creates_dead");
    }
    LocalCacheManager cache(up.New);
    CHECK(cache.OlderCachesNotTold().empty());
    CHECK(Waiting(cache).size() == 3);
    CHECK(OldBuild(up.Old).Send().empty());
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(up.Old, copies));
    CHECK(copies.size() == 1);
}

TEST_CASE("rollback: a file that cannot be one of ours is not taken for an older queue") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    SUBCASE("a view") {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("CREATE VIEW planted AS SELECT 1");
    }
    SUBCASE("a computed column") {
        fs::remove(up.Old);
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        raw.exec("CREATE TABLE pending_creates (id INTEGER PRIMARY KEY, payload AS (hex(zeroblob(100000000))))");
        raw.exec("INSERT INTO pending_creates (id) VALUES (1)");
    }
    SUBCASE("a constraint") {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("CREATE TABLE planted (v TEXT CHECK (length(v) > 0))");
    }
    SUBCASE("no database") {
        fs::remove(up.Old);
        std::ofstream(up.Old) << std::string(8192, 'x');
    }
    LocalCacheManager cache(up.New);
    const std::vector<OlderQueue> found = cache.FindOlderQueues({up.Old});
    REQUIRE(found.size() == 1);
    CHECK(found[0].Rows == kUnknownRows); // "cannot be read" is not "nothing there"
    const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
    CHECK(taken.Rows == 0);
    CHECK(taken.Unreadable == Texts{up.Old});
    CHECK(Waiting(cache).empty());
}

TEST_CASE("rollback: a table whose pages go round in a circle does not hold up a start") {
    Upgrade up;
    LoopPages(up.Old, "pending_creates", 60);
    const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    { LocalCacheManager cache(up.New); }
    LocalCacheManager cache(up.New);
    const std::vector<OlderQueue> found = cache.FindOlderQueues({up.Old});
    REQUIRE(found.size() == 1);
    CHECK(found[0].Rows == kUnknownRows);
    CHECK(cache.TakeOverOlderQueues({up.Old}, "").Unreadable == Texts{up.Old}); // the check of the copy finds it
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(10));
}

TEST_CASE("rollback: an imported file cannot name further files to be changed") {
    Upgrade up;
    const std::string victim = up.Dir.File("victim.sqlite");
    { OldBuild(victim).QueueCreate("victim's"); }
    {
        QueueCopyRecord copy;
        copy.Token = "planted";
        copy.Target = up.New;
        copy.Tables["pending_creates"].MaxId = 100;
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        WriteQueueSource(raw, copy, victim);
        WriteQueueReceipt(raw, copy.Token, {{"pending_creates", 0}});
    }
    up.Import();
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache).size() == 3);
    CHECK(OldBuild(victim).Send() == Texts{"victim's"});
}

TEST_CASE("rollback: what an older build queued after a borrowed session is imported with its new site key") {
    Upgrade up;
    {
        LocalCacheManager::OpenOptions options;
        options.RebuildCorruptFile = false;
        LocalCacheManager borrowed(up.Old, options);
        CHECK(borrowed.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) == 3); // and the file says it was done
    }
    OldBuild(up.Old).QueueCreate("three");
    up.Import();
    LocalCacheManager cache(up.New);
    CHECK(cache.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@site#1"}}) == 1);
    CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM pending_creates WHERE backend_key = 'Jira'") == 0);
}

TEST_CASE("rollback: several copies one older file was never told about are settled together") {
    Upgrade up;
    up.Import();
    {
        OldBuild old(up.Old);
        old.SendFirstCreate();
        old.QueueCreate("three");
    }
    up.HideFailedList(true);
    {
        LocalCacheManager cache(up.New);
        CHECK(cache.OlderCachesNotTold() == Texts{up.Old});
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 1);
        CHECK(taken.NotTold == Texts{up.Old});
    }
    up.HideFailedList(false);
    SUBCASE("at the next start") {
        LocalCacheManager cache(up.New);
        CHECK(cache.OlderCachesNotTold().empty());
        CHECK(Waiting(cache) == Texts{"two", "three", "PROJ-1"});
        CHECK(Access::QueryInt(cache, kDead) == 1);
    }
    SUBCASE("during a further take-over, which holds the file") {
        OldBuild(up.Old).QueueCreate("four");
        up.HideFailedList(true); // so that the open leaves both notes for the take-over
        LocalCacheManager cache(up.New);
        up.HideFailedList(false);
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 1);
        CHECK(taken.NotTold.empty());
        CHECK(Waiting(cache) == Texts{"two", "three", "four", "PROJ-1"});
        CHECK(Access::QueryInt(cache, kDead) == 1);
    }
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: a take-over that fails for one file keeps what another one gave") {
    Upgrade up;
    const std::string second = up.Dir.File("second.sqlite");
    { OldBuild(second).QueueCreate("refused"); }
    { LocalCacheManager cache(up.New); }
    LocalCacheManager cache(up.New);
    Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        Access::Conn(cache, guard)
            .exec("CREATE TEMP TRIGGER refuse BEFORE INSERT ON main.cache_meta WHEN NEW.key LIKE 'queue_carried:%' AND "
                  "EXISTS (SELECT 1 FROM main.pending_creates WHERE payload = 'refused') "
                  "BEGIN SELECT RAISE(ABORT, 'refused'); END");
    });
    const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old, second}, "");
    CHECK(taken.Rows == 3);
    CHECK(taken.Unreadable == Texts{second});
    CHECK(taken.NotTold.empty());
    CHECK(Waiting(cache) == Texts{"one", "two", "PROJ-1"});
    CHECK(OldBuild(up.Old).Send().empty());
    CHECK(OldBuild(second).Send() == Texts{"refused"}); // still that version's to send
}

TEST_CASE("rollback: rows other databases took before go to the failed list, and only those") {
    Upgrade up;
    up.Import();
    const std::string third = up.Dir.File("third.sqlite");
    {
        LocalCacheManager cache(third);
        REQUIRE(cache.EnqueuePendingCreate("Jira", "own") > 0); // so that the ids of the copied rows move
    }
    SUBCASE("every copy of a chain") {
        OldBuild(up.Old).QueueCreate("three");
        up.HideFailedList(true); // the rows stay live there
        {
            LocalCacheManager cache(up.New);
            CHECK(cache.TakeOverOlderQueues({up.Old}, "").Rows == 1);
        }
        LocalCacheManager cache(third);
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 0);
        CHECK(taken.Parked == 4);
        CHECK(Waiting(cache) == Texts{"own"});
    }
    SUBCASE("not a new row that has the id of an old one") {
        fs::remove(up.Old);
        OldBuild(up.Old).QueueCreate("again", 1800000000);
        LocalCacheManager cache(third);
        const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
        CHECK(taken.Rows == 1);
        CHECK(taken.Parked == 0);
        CHECK(Waiting(cache) == Texts{"own", "again"});
    }
}

TEST_CASE("rollback: a take-back that stopped speaks only about the rows of its own copy") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    LocalCacheManager cache(up.New);
    for (const char* const text : {"one", "two", "three"}) {
        REQUIRE(cache.EnqueuePendingCreate("Jira", text) > 0);
    }
    Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        SQLite::Database& db = Access::Conn(cache, guard);
        db.exec("INSERT INTO cache_meta (key, value) VALUES ('queue_lent:gone', "
                "'{\"to\":\"\",\"tables\":{\"pending_creates\":{\"shift\":0,\"after_id\":2,\"max_id\":3}}}')");
        ResolveLentQueues(db, up.New);
    });
    CHECK(Waiting(cache) == Texts{"one", "two"}); // nobody can say who has the third
    CHECK(Access::QueryInt(cache, kDead) == 1);
}

TEST_CASE("rollback: an import brings no marker along that would later speak about new rows") {
    Upgrade up;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec(
            "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 600) "
            "INSERT INTO cache_meta (key, value) SELECT 'queue_lent:' || i, "
            "'{\"to\":\"\",\"tables\":{\"pending_creates\":{\"shift\":1000,\"max_id\":9007199254740991}}}' FROM n");
    }
    up.Import();
    LocalCacheManager cache(up.New);
    CHECK(Access::QueryInt(cache, "SELECT COUNT(*) FROM cache_meta WHERE key LIKE 'queue_lent:%'") == 0);
    CHECK(Waiting(cache).size() == 3);
}

TEST_CASE("rollback: the first import does not wait for a table that has no end") {
    Upgrade up;
    LoopPages(up.Old, "pending_creates", 60);
    LegacyCacheImportOptions options = Quick();
    options.ReadBudgetMs = 200;
    const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    CHECK(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, options).Kind != LegacyCacheImportKind::Imported);
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
    std::vector<OwedQueueSource> owed;
    REQUIRE(ReadOwedQueues(up.New, owed));
    REQUIRE(owed.size() == 1); // and it is not forgotten
    CHECK(owed[0].Main == up.Old);
}

#if !defined(_WIN32)
TEST_CASE("rollback: a pipe in the place of a journal does not stop an import or a look at the older file") {
    Upgrade up;
    { SQLite::Database(up.Old, SQLite::OPEN_READWRITE).exec("PRAGMA journal_mode = DELETE"); }
    REQUIRE(::mkfifo((up.Old + "-journal").c_str(), 0600) == 0);
    CHECK(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, Quick()).Kind != LegacyCacheImportKind::Imported);
    CHECK(CountUntakenRows(up.New, up.Old, {}, nullptr) == kUnknownRows);
}
#endif

TEST_CASE("rollback: a file changes another one only for rows it can prove to have") {
    Upgrade up;
    const std::string victim = up.Dir.File("victim.sqlite");
    { OldBuild(victim).QueueCreate("victim's"); }
    QueueCopyRecord copy;
    copy.Token = "planted";
    copy.Target = up.Old;
    copy.Tables["pending_creates"].MaxId = 100;
    const auto plant = [&](bool withReceipt) {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        WriteQueueSource(raw, copy, victim);
        if (withReceipt) {
            WriteQueueReceipt(raw, copy.Token, {{"pending_creates", 0}});
        }
    };
    SUBCASE("a borrowed file, whatever it says") {
        plant(true);
        LocalCacheManager::OpenOptions options;
        options.RebuildCorruptFile = false;
        LocalCacheManager borrowed(up.Old, options);
        CHECK(Waiting(borrowed).size() == 3);
    }
    SUBCASE("without a receipt") {
        plant(false);
        LocalCacheManager cache(up.Old);
        CHECK(cache.OlderCachesNotTold() == Texts{victim});
    }
    SUBCASE("an imported note about another older place, which knows nothing of it") {
        plant(true);
        REQUIRE(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old, victim}, Quick()).OpenPath == up.New);
        LocalCacheManager cache(up.New);
        CHECK(Waiting(cache).size() == 3);
    }
    CHECK(OldBuild(victim).Send() == Texts{"victim's"});
    CHECK_FALSE(fs::exists(victim + ".queue-copied"));
}

TEST_CASE("rollback: only a file with the schema of a cache is imported") {
    const std::string slow = "instr(hex(zeroblob(20000000)), hex(zeroblob(5000000))||'1')";
    const std::string create = "DROP TABLE pending_creates; CREATE TABLE pending_creates (";
    const std::string rest = "backend_key TEXT NOT NULL DEFAULT '', attempts INTEGER NOT NULL DEFAULT 0, "
                             "last_error TEXT, created_at INTEGER NOT NULL)";
    const std::vector<std::pair<std::string, std::string>> planted = {
        {"a trigger", "CREATE TRIGGER t AFTER DELETE ON cache_meta BEGIN SELECT 1; END"},
        {"a constraint", "CREATE TABLE other (v TEXT CHECK/**/(length(v) > 0))"},
        {"a computed column", "CREATE TABLE other (v TEXT, w AS (" + slow + ") STORED NOT NULL)"},
        {"a default with an expression", "CREATE TABLE other (v TEXT, w DEFAULT(" + slow + "))"},
        {"a default with a function", "CREATE TABLE other (v TEXT, w DEFAULT CURRENT_TIMESTAMP)"},
        {"an index with an expression", "CREATE INDEX i ON cache_meta (abs(-9223372036854775807 - (key GLOB 'q*')))"},
        {"an index with a condition", "CREATE INDEX i ON cache_meta (key) WHERE length(value) > 0"},
        {"a unique index", "CREATE UNIQUE INDEX i ON pending_creates (id, backend_key)"},
        {"a collation in an index", "CREATE INDEX i ON cache_meta (key COLLATE NOCASE)"},
        {"a collation", "CREATE TABLE other (v TEXT COLLATE NOCASE PRIMARY KEY)"},
        {"a conflict rule", "CREATE TABLE other (v TEXT UNIQUE ON/**/CONFLICT REPLACE)"},
        {"a foreign key", "CREATE TABLE other (v TEXT REFERENCES cache_meta (key))"},
        {"a name in capitals", "DROP TABLE cache_meta; CREATE TABLE Cache_Meta (key TEXT PRIMARY KEY, value TEXT)"},
        {"another key", "DROP TABLE cache_meta; CREATE TABLE cache_meta (key TEXT, value TEXT PRIMARY KEY)"},
        {"other types", "DROP TABLE cache_meta; CREATE TABLE cache_meta (key TEXT PRIMARY KEY, value BLOB NOT NULL)"},
        {"strict types", "CREATE TABLE other (v BLOB) STRICT"},
        {"rows without an id", create + "id INT PRIMARY KEY, payload TEXT NOT NULL, " + rest},
        {"rows without an id, by the order", create + "id INTEGER PRIMARY KEY DESC, payload TEXT NOT NULL, " + rest},
        {"ids given twice", create + "id INTEGER PRIMARY KEY, payload TEXT NOT NULL DEFAULT 'AUTOINCREMENT', " + rest},
        {"a column no write fills", create +
                                        "id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
                                        "more TEXT NOT NULL, " +
                                        rest},
        {"a queue without its rows", create + "id INTEGER PRIMARY KEY AUTOINCREMENT, " + rest},
        {"another default", "DROP TABLE pending_field_edits; CREATE TABLE pending_field_edits (id INTEGER PRIMARY KEY "
                            "AUTOINCREMENT, issue_key TEXT NOT NULL, field_id TEXT NOT NULL, fields_payload_json TEXT "
                            "NOT NULL, created_at INTEGER NOT NULL, attempts INTEGER NOT NULL DEFAULT 0, last_error "
                            "TEXT, has_merge_conflict INTEGER NOT NULL DEFAULT 1)"},
        {"a table that a start would fail on", "CREATE TABLE left_view_history (id INTEGER PRIMARY KEY)"},
        {"a later column in capitals", "ALTER TABLE pending_creates_dead ADD COLUMN Queued_Account TEXT"},
        {"a table with the name of an index", "CREATE TABLE idx_left_view_history_left_at (v TEXT)"},
        {"an index with the name of a table", "CREATE INDEX pending_actions ON cache_meta (value)"},
        {"a word that only ends like the right one", create +
                                                         "id INTEGER PRIMARY KEY, payload TEXT NOT NULL, "
                                                         "x1autoincrement TEXT, " +
                                                         rest},
        {"a word behind the end of the statement",
         create + "id INTEGER PRIMARY KEY, payload TEXT NOT NULL, " + rest +
             "; PRAGMA writable_schema = ON; UPDATE sqlite_master SET sql = sql || char(0) || ' AUTOINCREMENT ' "
             "WHERE name = 'pending_creates'"},
        {"the same, stored as bytes",
         create + "id INTEGER PRIMARY KEY, payload TEXT NOT NULL, " + rest +
             "; PRAGMA writable_schema = ON; UPDATE sqlite_master SET sql = CAST(sql || char(0) || ' AUTOINCREMENT ' "
             "AS BLOB) WHERE name = 'pending_creates'"},
        {"further numbers", "PRAGMA writable_schema = ON; UPDATE sqlite_master SET sql = "
                            "'CREATE TABLE sqlite_sequence(name,seq,more)' WHERE name = 'sqlite_sequence'"},
        {"a further column", "DROP TABLE cache_meta; CREATE TABLE cache_meta (key TEXT PRIMARY KEY, value TEXT, "
                             "more TEXT NOT NULL)"},
    };
    for (const std::pair<std::string, std::string>& one : planted) {
        CAPTURE(one.first);
        Upgrade up;
        { SQLite::Database(up.Old, SQLite::OPEN_READWRITE).exec(one.second); }
        const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
        const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, Quick());
        CHECK(r.Kind != LegacyCacheImportKind::Imported);
        CHECK(r.OpenPath != up.Old); // nor is it used as it is
        CHECK(CountUntakenRows(up.New, up.Old, {}, nullptr) == kUnknownRows);
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
    }
    Upgrade up; // while everything the cache itself makes is accepted
    { LocalCacheManager used(up.Old); }
    SQLite::Database db(up.Old, SQLite::OPEN_READONLY);
    CHECK_FALSE(HoldsForeignSchema(db));
}

TEST_CASE("rollback: a start that is given up leaves the records of earlier copies as they are") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    std::vector<QueueCopyRecord> copies(40);
    for (std::size_t i = 0; i < copies.size(); ++i) {
        copies[i].Token = "t" + std::to_string(i);
        copies[i].Target = up.Old;
        copies[i].Done = true;
        copies[i].Continues = true;
        copies[i].Tables["pending_creates"].MaxId = 1;
    }
    std::string error;
    REQUIRE(WriteQueueCopies(up.New, copies, error));
    std::atomic<bool> abort{true};
    SQLite::Database db(up.New, SQLite::OPEN_READWRITE);
    CHECK_THROWS_AS(ResolveQueueCopies(db, up.New, {}, &abort), std::runtime_error);
    std::vector<QueueCopyRecord> left;
    REQUIRE(ReadQueueCopies(up.New, left));
    CHECK(left.size() == copies.size()); // asked again at the next open
}

TEST_CASE("rollback: a cache of an older version is accepted after what SQLite and later versions add to it") {
    Upgrade up;
    { // v0.7.0, on a file that began before it had every column
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("DROP TABLE pending_creates_dead");
        raw.exec("CREATE TABLE pending_creates_dead (dead_id INTEGER PRIMARY KEY AUTOINCREMENT, original_id INTEGER "
                 "NOT NULL, payload TEXT NOT NULL, attempts INTEGER NOT NULL, last_error TEXT, created_at INTEGER NOT "
                 "NULL, terminal_reason TEXT NOT NULL)");
        raw.exec("ALTER TABLE pending_creates_dead ADD COLUMN archived_at INTEGER NOT NULL DEFAULT 0");
        raw.exec("CREATE TABLE tickets (id TEXT PRIMARY KEY)");
        raw.exec("CREATE TABLE ticket_field_values (ticket_id TEXT NOT NULL, field_key TEXT NOT NULL, "
                 "field_value TEXT, PRIMARY KEY(ticket_id, field_key))");
        for (const char* const table : {"ticket_field_values_v2", "ticket_field_rich_values_v2"}) {
            raw.exec(std::string("CREATE TABLE ") + table +
                     " (backend_key TEXT NOT NULL, ticket_id TEXT NOT NULL, field_key TEXT NOT NULL, field_value TEXT, "
                     "PRIMARY KEY(backend_key, ticket_id, field_key))");
        }
        raw.exec("CREATE TABLE tickets_v2 (backend_key TEXT NOT NULL, id TEXT NOT NULL, PRIMARY KEY(backend_key, id))");
        raw.exec("CREATE TABLE ticket_field_rich_values (ticket_id TEXT NOT NULL, field_key TEXT NOT NULL, "
                 "field_value TEXT, PRIMARY KEY(ticket_id, field_key))");
        raw.exec("CREATE TABLE ai_chat_messages (id INTEGER PRIMARY KEY AUTOINCREMENT, created_at INTEGER NOT NULL, "
                 "role TEXT NOT NULL, content TEXT NOT NULL, pinned INTEGER NOT NULL DEFAULT 0)");
        raw.exec("CREATE INDEX idx_ai_chat_messages_id_desc ON ai_chat_messages(id DESC)");
        raw.exec("CREATE INDEX idx_pending_creates_dead_archived_at ON pending_creates_dead(archived_at DESC)");
        raw.exec("ALTER TABLE tickets ADD COLUMN seen INTEGER NOT NULL DEFAULT 0");
        raw.exec("ANALYZE");
        raw.exec("VACUUM");
        CHECK_FALSE(HoldsForeignSchema(raw));
    }
    up.Import();
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache).size() == 3);
}

TEST_CASE("rollback: rows whose other database cannot be asked in time wait in the failed list") {
    Upgrade up;
    up.Import();
    { LocalCacheManager cache(up.New); }
    // The new build's own file again, as if its rows had been copied on to another one of its files.
    const std::string next = up.Dir.File("next.sqlite");
    REQUIRE(ImportLegacyLocalCacheIfNeeded(next, {up.New}, Quick()).Kind == LegacyCacheImportKind::Imported);
    {
        SQLite::Database db(up.New, SQLite::OPEN_READWRITE);
        ResolveQueueCopies(db, up.New, {}, nullptr, 0);
        CHECK(db.execAndGet(kLive).getInt() == 0); // sent from here, they would go out twice
        CHECK(db.execAndGet(kDead).getInt() == 2);
    }
    LocalCacheManager other(next);
    CHECK(Waiting(other).size() == 3);
}

namespace {

/// Overwrites the first page of an index; its table stays readable.
void DamageIndex(const std::string& path, const std::string& ofTable) {
    std::int64_t offset = 0;
    {
        SQLite::Database raw(path, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        offset =
            (raw.execAndGet("SELECT rootpage FROM sqlite_master WHERE type = 'index' AND tbl_name = '" + ofTable + "'")
                 .getInt64() -
             1) *
            raw.execAndGet("PRAGMA page_size").getInt64();
    }
    std::fstream bytes(path, std::ios::in | std::ios::out | std::ios::binary);
    bytes.seekp(offset);
    bytes << std::string(64, '\x7f');
    REQUIRE(bytes.good());
}

} // namespace

TEST_CASE("rollback: a take-over that fails because of the app's own database says so and offers a repair") {
    Upgrade up;
    {
        SQLite::Database(up.Old, SQLite::OPEN_READWRITE)
            .exec("INSERT INTO pending_creates_dead (original_id, payload, attempts, created_at, archived_at, "
                  "terminal_reason) VALUES (9, 'failed', 1, 1, 1, 'rejected')");
    }
    { LocalCacheManager cache(up.New); }
    DamageIndex(up.New, "pending_creates_dead");
    LocalCacheManager cache(up.New);
    REQUIRE_FALSE(cache.CorruptionSuspected());
    const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
    CHECK_FALSE(taken.Failed.empty());
    CHECK(taken.Unreadable.empty()); // that file is sound
    CHECK(taken.Rows == 0);
    CHECK(cache.CorruptionSuspected());
    CHECK(Waiting(cache).empty());
    CHECK(OldBuild(up.Old).Send() == Texts{"one", "two", "PROJ-1"}); // nothing was taken from it
}

TEST_CASE("rollback: a start that has to rebuild the app's database still tells the older file") {
    Upgrade up;
    up.Import();
    DamageIndex(up.New, "cache_meta");
    {
        LocalCacheManager cache(up.New);
        CHECK(cache.RecoveryReport().Rebuilt);
        CHECK(cache.OlderCachesNotTold().empty());
        CHECK(Waiting(cache) == Texts{"one", "two", "PROJ-1"});
    }
    CHECK(OldBuild(up.Old).Send().empty());
}

TEST_CASE("rollback: a file whose queue cannot be prepared for the import is not used as it is either") {
    Upgrade up;
    { // more than the time allows, in a schema like any other
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 400000) "
                 "INSERT INTO cache_meta (key, value) SELECT 'queue_lent:' || hex(randomblob(16)), '{}' FROM n");
    }
    LegacyCacheImportOptions options = Quick();
    options.ReadBudgetMs = 60;
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, options);
    CHECK(r.OpenPath == up.New);
    CHECK(r.Kind == LegacyCacheImportKind::LegacyUnreadable);
    CHECK(r.OwedCandidates == Texts{up.Old}); // and it is not forgotten
}

TEST_CASE("rollback: a borrowed file with more markers than this app makes loses them all at once") {
    Upgrade up;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 600) "
                 "INSERT INTO cache_meta (key, value) SELECT 'queue_lent:' || i, "
                 "'{\"to\":\"\",\"tables\":{\"pending_creates\":{\"shift\":0,\"max_id\":1099511627776}}}' FROM n");
    }
    LocalCacheManager::OpenOptions options;
    options.RebuildCorruptFile = false;
    for (int start = 0; start < 3; ++start) {
        LocalCacheManager borrowed(up.Old, options);
        CHECK(Waiting(borrowed).size() == 3u + static_cast<std::size_t>(start)); // what was queued since is still there
        REQUIRE(borrowed.EnqueuePendingCreate("Jira", "later") > 0);
    }
}

TEST_CASE("rollback: a borrowed file that is not a cache is refused, although it was locked when it was looked at") {
    Upgrade up;
    {
        SQLite::Database(up.Old, SQLite::OPEN_READWRITE)
            .exec("CREATE TRIGGER twice AFTER INSERT ON pending_creates WHEN NEW.payload = 'once' BEGIN "
                  "INSERT INTO pending_creates (payload, created_at) VALUES ('again', 1); END");
    }
    LocalCacheManager::OpenOptions options;
    options.RebuildCorruptFile = false;
    CHECK_THROWS_AS(LocalCacheManager(up.Old, options), std::runtime_error);
    CHECK(OldBuild(up.Old).Send() == Texts{"one", "two", "PROJ-1"}); // as it was
}

TEST_CASE("rollback: an older file that SQLite could only read is not used") {
    Upgrade up;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA journal_mode = DELETE");
    }
    {
        std::fstream bytes(up.Old, std::ios::in | std::ios::out | std::ios::binary);
        bytes.seekp(18);
        bytes.put('\x03');
        REQUIRE(bytes.good());
    }
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, Quick());
    CHECK(r.OpenPath == up.New);
    CHECK(r.OwedCandidates == Texts{up.Old});
}

namespace {

std::uint32_t BigEndian(const std::string& bytes, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value = (value << 8) | static_cast<unsigned char>(bytes[at + i]);
    }
    return value;
}
void PutBigEndian(std::string& bytes, std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[at + i] = static_cast<char>((value >> (24 - 8 * i)) & 0xffu);
    }
}

/// Lets a WAL say that the database has `pages` pages: in its last frame and in the header page, if it holds that one.
/// `writeFormat` goes into the header page as well. The checksums, which run through all frames, are made anew.
void ClaimPages(std::string& wal, std::uint32_t pages, char writeFormat = 0) {
    const std::size_t frame = 24 + BigEndian(wal, 8);
    const bool bigEndian = (BigEndian(wal, 0) & 1u) != 0;
    std::uint32_t s0 = BigEndian(wal, 24);
    std::uint32_t s1 = BigEndian(wal, 28);
    const auto word = [&](std::size_t at) {
        const std::uint32_t v = BigEndian(wal, at);
        return bigEndian ? v : (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
    };
    const auto add = [&](std::size_t from, std::size_t to) {
        for (std::size_t at = from; at < to; at += 8) {
            s0 += word(at) + s1;
            s1 += word(at + 4) + s0;
        }
    };
    for (std::size_t at = 32; at + frame <= wal.size(); at += frame) {
        if (pages != 0 && at + 2 * frame > wal.size()) {
            PutBigEndian(wal, at + 4, pages);
        }
        if (BigEndian(wal, at) == 1) {
            if (pages != 0) {
                PutBigEndian(wal, at + 24 + 28, pages);
            }
            if (writeFormat != 0) {
                wal[at + 24 + 18] = writeFormat;
            }
        }
        add(at, at + 8);
        add(at + 24, at + frame);
        PutBigEndian(wal, at + 16, s0);
        PutBigEndian(wal, at + 20, s1);
    }
}

std::string ReadAll(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("rollback: a small file that claims to be a large one is not copied") {
    Upgrade up;
    const std::string planted = up.Dir.File("planted.sqlite");
    std::string main;
    std::string wal;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA journal_mode = DELETE");
        raw.exec("PRAGMA page_size = 65536");
        raw.exec("VACUUM");
        raw.exec("PRAGMA journal_mode = WAL");
        raw.exec("PRAGMA user_version = 1"); // brings the header page into the log
        raw.exec("INSERT INTO cache_meta (key, value) VALUES ('some', 'value')");
        main = ReadAll(up.Old);
        wal = ReadAll(up.Old + "-wal");
    }
    REQUIRE(wal.size() > 56);
    std::uint32_t claimed = 0;
    bool smallPages = false;
    SUBCASE("the true number") { claimed = 0; }
    SUBCASE("a gigabyte") { claimed = 16384; }
    SUBCASE("a page size in the file that is not the one in its log") {
        claimed = 2000;
        smallPages = true;
    }
    if (claimed != 0) {
        ClaimPages(wal, claimed);
        PutBigEndian(main, 28, claimed); // SQLite takes the smaller of the two
    }
    if (smallPages) {
        main[16] = 2; // 512
        main[17] = 0;
    }
    std::ofstream(planted, std::ios::binary) << main;
    std::ofstream(planted + "-wal", std::ios::binary) << wal;
    {
        SQLite::Database raw(planted, SQLite::OPEN_READONLY); // SQLite believes it, or this would prove nothing
        const std::int64_t pages = raw.execAndGet("PRAGMA page_count").getInt64();
        CAPTURE(pages);
        CHECK((claimed == 0 ? pages < 1000 : pages == claimed));
    }
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(up.New, {planted}, Quick());
    CHECK((r.Kind == LegacyCacheImportKind::Imported) == (claimed == 0));
    CHECK(r.OpenPath == up.New);
    if (claimed != 0) { // refused for this, and not only once a gigabyte had been written
        std::vector<OwedQueueSource> owed;
        REQUIRE(ReadOwedQueues(up.New, owed));
        REQUIRE(owed.size() == 1);
        CHECK(owed[0].Reason.find("larger than its files") != std::string::npos);
    }
}

TEST_CASE("rollback: a file that a session fills while it is copied is not taken for one that lies about its size") {
    Upgrade up;
    SQLite::Database session(up.Old, SQLite::OPEN_READWRITE);
    session.exec("PRAGMA journal_mode = WAL");
    session.exec("INSERT INTO cache_meta (key, value) VALUES ('first', hex(zeroblob(1500000)))"); // several steps
    LegacyCacheImportOptions options = Quick();
    int steps = 0;
    options.AtStepForTest = [&](const char* step) {
        if (std::string(step) == "copy" && ++steps == 1) {
            session.exec("INSERT INTO cache_meta (key, value) VALUES ('more', hex(zeroblob(30000000)))");
        }
    };
    bool hadWal = false;
    std::string why;
    const LegacyWorkingCopy copy =
        CopyLegacyCacheForQueues(up.Old, up.Dir.File("working.sqlite"), options, hadWal, why);
    CAPTURE(why);
    REQUIRE(steps > 1);
    CHECK(why.find("larger than its files") == std::string::npos);
    CHECK(copy == LegacyWorkingCopy::Clean);
}

TEST_CASE("rollback: only a file SQLite could have made is taken for a side file") {
    using fs::file_type;
    for (const bool windows : {false, true}) {
        CAPTURE(windows);
        CHECK(queue_detail::MayBeSideFile(file_type::not_found, windows));
        CHECK(queue_detail::MayBeSideFile(file_type::regular, windows));
        CHECK(queue_detail::MayBeSideFile(file_type::none, windows) == windows);
        for (const file_type other : {file_type::fifo, file_type::symlink, file_type::directory, file_type::socket,
                                      file_type::character, file_type::block, file_type::unknown}) {
            CHECK_FALSE(queue_detail::MayBeSideFile(other, windows));
        }
    }
}

TEST_CASE("rollback: a file that only its log makes read-only is not used either") {
    Upgrade up;
    const std::string planted = up.Dir.File("planted.sqlite");
    std::string main;
    std::string wal;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA journal_mode = WAL");
        raw.exec("PRAGMA user_version = 1");
        main = ReadAll(up.Old);
        wal = ReadAll(up.Old + "-wal");
    }
    ClaimPages(wal, 0, '\x03');
    std::ofstream(planted, std::ios::binary) << main;
    std::ofstream(planted + "-wal", std::ios::binary) << wal;
    const LegacyCacheImportResult r = ImportLegacyLocalCacheIfNeeded(up.New, {planted}, Quick());
    CHECK(r.OpenPath == up.New);
    std::vector<OwedQueueSource> owed;
    REQUIRE(ReadOwedQueues(up.New, owed));
    REQUIRE(owed.size() == 1);
    CHECK(owed[0].Reason.find("readonly") != std::string::npos); // SQLite's own word: nothing refused it earlier
}

TEST_CASE("rollback: a marker that names its own file under another name does not hold up the import") {
    Upgrade up;
    const std::string alias = up.Dir.File("alias.sqlite");
    { // folded into one file, so that the other name shows the same rows
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA journal_mode = DELETE");
        SQLite::Statement lent(raw, "INSERT INTO cache_meta (key, value) VALUES ('queue_lent:own', ?)");
        lent.bind(1, "{\"to\":\"" + EncodeLedgerPath(alias) +
                         "\",\"tables\":{\"pending_creates\":{\"shift\":0,\"max_id\":2}}}");
        lent.exec();
    }
    fs::create_hard_link(up.Old, alias);
    QueueCopyRecord record;
    record.Token = "own";
    record.Target = up.Old;
    std::string error;
    REQUIRE(WriteQueueCopies(alias, {record}, error));
    REQUIRE(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, Quick()).Kind == LegacyCacheImportKind::Imported);
    LocalCacheManager cache(up.New);
    CHECK(Waiting(cache) == Texts{"PROJ-1"});
    CHECK(Access::QueryInt(cache, kDead) == 2); // nobody can say who has them
}

TEST_CASE("rollback: an import that is given up while it prepares the copy leaves everything as it was") {
    Upgrade up;
    std::string at;
    SUBCASE("while it asks other databases") { at = "ask"; }
    SUBCASE("while it stamps the copy") { at = "stamp"; }
    CAPTURE(at);
    std::atomic<bool> abort{false};
    LegacyCacheImportOptions options = Quick();
    options.Abort = &abort;
    std::string last;
    options.AtStepForTest = [&](const char* step) {
        last = step;
        if (at == step) {
            abort = true;
        }
    };
    CHECK(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, options).Kind == LegacyCacheImportKind::Deferred);
    CHECK(last == at); // it went no further
    CHECK_FALSE(fs::exists(up.New));
    CHECK_FALSE(fs::exists(up.Old + ".queue-copied"));
    CHECK(OldBuild(up.Old).Send() == Texts{"one", "two", "PROJ-1"});
}

TEST_CASE("rollback: time spent before an older file is told does not count against telling it") {
    Upgrade up;
    {
        SQLite::Database raw(up.Old, SQLite::OPEN_READWRITE);
        raw.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 4000) INSERT INTO "
                 "pending_creates (payload, backend_key, created_at) SELECT 'p', 'Jira', 1700000000 FROM n");
    }
    up.Import();
    constexpr int kBudgetMs = 1500;
    const std::unique_ptr<OlderFile> file = OlderFile::Open(up.Old, 1000, nullptr, kBudgetMs);
    std::this_thread::sleep_for(std::chrono::milliseconds(kBudgetMs + 100));
    SQLite::Database db(up.New, SQLite::OPEN_READWRITE);
    TellRequest request;
    request.Planned = {up.Old};
    request.Held = file.get();
    CHECK(TellQueueSources(db, up.New, request).NotTold.empty());
    CHECK(file->Db().execAndGet(kLive).getInt() == 0);
}

TEST_CASE("rollback: damage in the app's own database that shows while a start tells the older file offers a repair") {
    Upgrade up;
    up.Import();
    OldBuild(up.Old).SendFirstCreate(); // so that its copy here has to go to the failed list
    {
        SQLite::Database(up.New, SQLite::OPEN_READWRITE)
            .exec("CREATE INDEX idx_pending_creates_dead_archived_at ON pending_creates_dead(archived_at DESC)");
    }
    DamageIndex(up.New, "pending_creates_dead");
    LocalCacheManager cache(up.New);
    CHECK(cache.CorruptionSuspected());
    CHECK(cache.OlderCachesNotTold() == Texts{up.Old});
}

TEST_CASE("rollback: a take-over whose commit fails takes nothing and blames the app's own database") {
    Upgrade up;
    { LocalCacheManager cache(up.New); }
    LocalCacheManager cache(up.New);
    Access::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        SQLite::Database& db = Access::Conn(cache, guard);
        db.exec("PRAGMA foreign_keys = ON");
        db.exec("CREATE TABLE parent (id INTEGER PRIMARY KEY)");
        db.exec("CREATE TABLE child (p INTEGER REFERENCES parent(id) DEFERRABLE INITIALLY DEFERRED)");
        db.exec("CREATE TRIGGER late AFTER INSERT ON pending_creates BEGIN INSERT INTO child VALUES (7); END");
    });
    const LocalCacheManager::TakeOverResult taken = cache.TakeOverOlderQueues({up.Old}, "");
    CHECK_FALSE(taken.Failed.empty());
    CHECK(taken.Unreadable.empty());
    CHECK(taken.Rows == 0);
    CHECK(Waiting(cache).empty());
    std::vector<QueueCopyRecord> copies;
    REQUIRE(ReadQueueCopies(up.Old, copies));
    CHECK(copies.empty()); // the announcement was taken back
    CHECK(OldBuild(up.Old).Send() == Texts{"one", "two", "PROJ-1"});
}

#if !defined(_WIN32)
TEST_CASE("rollback: a pipe in the place of a write-ahead log does not stop a start") {
    Upgrade up;
    { SQLite::Database(up.Old, SQLite::OPEN_READWRITE).exec("PRAGMA journal_mode = WAL"); }
    std::error_code ec;
    fs::remove(up.Old + "-wal", ec);
    REQUIRE(::mkfifo((up.Old + "-wal").c_str(), 0600) == 0);
    CHECK(ImportLegacyLocalCacheIfNeeded(up.New, {up.Old}, Quick()).OpenPath == up.New);
    CHECK(CountUntakenRows(up.New, up.Old, {}, nullptr) == kUnknownRows);
}

TEST_CASE("rollback: a database is not opened when the name of its journal is too long to look at") {
    Upgrade up;
    std::string path = up.Dir.File("");
    while (path.size() + 2 + 10 < 4090) {
        path += "./";
    }
    path += "old.sqlite";
    REQUIRE(fs::is_regular_file(path)); // the file itself can be looked at
    CHECK(JournalNamesAnotherFile(path));
    CHECK_FALSE(JournalNamesAnotherFile(up.Old));
}

TEST_CASE("rollback: side files nobody can use do not make a file look locked") {
    if (::geteuid() == 0) {
        MESSAGE("not run as root: every file can be written then");
        return;
    }
    // Each look takes SQLite ten seconds, so both run at once, each on a file of its own.
    const auto spoil = [](const std::string& path) {
        { SQLite::Database(path, SQLite::OPEN_READWRITE).exec("PRAGMA journal_mode = WAL"); }
        std::ofstream(path + "-wal", std::ios::binary) << std::string(200, 'x');
        std::ofstream(path + "-shm", std::ios::binary) << std::string(32768, '\0'); // SQLite repairs an empty one
        return ::chmod((path + "-shm").c_str(), 0444) == 0;
    };
    Upgrade importing;
    Upgrade copying;
    REQUIRE(spoil(importing.Old));
    REQUIRE(spoil(copying.Old));
    std::future<LegacyCacheImportResult> imported = std::async(std::launch::async, [&importing]() {
        return ImportLegacyLocalCacheIfNeeded(importing.New, {importing.Old}, Quick());
    });
    bool hadWal = false;
    std::string why;
    const LegacyWorkingCopy copy =
        CopyLegacyCacheForQueues(copying.Old, copying.Dir.File("working.sqlite"), Quick(), hadWal, why);
    const LegacyCacheImportResult r = imported.get();
    CHECK(r.OpenPath == importing.New);
    CHECK(r.OwedCandidates == Texts{importing.Old});
    CHECK(copy == LegacyWorkingCopy::Clean); // with NotNow it would be asked again at every start
}
#endif
