// LocalCacheManager's interruptible open (OpenOptions::Abort): an open that is waiting for a lock another connection
// holds gives up promptly once asked to, instead of waiting out the whole busy timeout, and the ordinary busy timeout
// is back when the constructor returns.

#include "LocalCacheManagerTestAccess.h"
#include "TempDbFile.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

TEST_CASE("LocalCacheManager open: an abort ends a wait on a locked file promptly") {
    smatchet_tests::TempDbFile file("smatchet_open_abort_");
    {
        // A first connection creates the file in rollback-journal mode, then holds the exclusive lock.
        SQLite::Database holder(file.Path(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        holder.exec("CREATE TABLE held (a INTEGER)");
        holder.exec("BEGIN EXCLUSIVE");

        std::atomic<bool> abort{false};
        std::atomic<bool> threw{false};
        std::atomic<bool> finished{false};
        std::thread opener([&]() {
            try {
                LocalCacheManager::OpenOptions options;
                options.Abort = &abort;
                LocalCacheManager mgr(file.Path(), options);
            } catch (const std::exception&) {
                threw.store(true);
            }
            finished.store(true);
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK_FALSE(finished.load()); // still waiting on the lock
        const auto raised = std::chrono::steady_clock::now();
        abort.store(true);
        opener.join();
        const long long reactionMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - raised).count();

        CHECK(threw.load());
        CHECK(reactionMs < 2000); // the busy timeout alone would be 5000 ms per attempt
        holder.exec("ROLLBACK");
    }
}

TEST_CASE("LocalCacheManager open: with Abort unset the open succeeds and the busy timeout is restored") {
    smatchet_tests::TempDbFile file("smatchet_open_options_");
    std::atomic<bool> abort{false};
    LocalCacheManager::OpenOptions options;
    options.Abort = &abort;
    LocalCacheManager mgr(file.Path(), options);
    CHECK(LocalCacheManagerTestAccess::QueryInt(mgr, "PRAGMA busy_timeout") == 5000);
    CHECK(mgr.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
}

TEST_CASE("LocalCacheManager open: the one-argument constructor keeps its behaviour") {
    smatchet_tests::TempDbFile file("smatchet_open_plain_");
    LocalCacheManager mgr(file.Path());
    CHECK(LocalCacheManagerTestAccess::QueryInt(mgr, "PRAGMA busy_timeout") == 5000);
}

TEST_CASE("LocalCacheManager open: RebuildCorruptFile=false leaves a corrupt file exactly where and as it was") {
    smatchet_tests::TempDbFile file("smatchet_open_norebuild_");
    const std::string garbage(8192, 'x'); // not a database: SQLite reports NOTADB on the first read
    {
        std::ofstream out(file.Path(), std::ios::binary);
        out << garbage;
    }
    LocalCacheManager::OpenOptions options;
    options.RebuildCorruptFile = false;
    CHECK_THROWS(LocalCacheManager(file.Path(), options));

    {
        // Closed before the default rebuild below: Windows cannot rename a file that is still open.
        std::ifstream in(file.Path(), std::ios::binary);
        const std::string after((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(after == garbage); // not moved aside, not rewritten
    }
    const ghc::filesystem::path dir = ghc::filesystem::path(file.Path()).parent_path();
    const std::string stem = ghc::filesystem::path(file.Path()).filename().string();
    for (ghc::filesystem::directory_iterator it(dir); it != ghc::filesystem::directory_iterator(); ++it) {
        const std::string name = it->path().filename().string();
        CHECK_FALSE((name.compare(0, stem.size(), stem) == 0 && name.find(".corrupt-") != std::string::npos));
    }

    // The default still rebuilds.
    LocalCacheManager rebuilt(file.Path());
    CHECK(rebuilt.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
}

TEST_CASE("LocalCacheManager corruption latch: a corruption code from a write raises it, any other error does not") {
    smatchet_tests::TempDbFile file("smatchet_corruption_latch_");
    LocalCacheManager mgr(file.Path());
    CHECK_FALSE(mgr.CorruptionSuspected());

    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(mgr, SQLITE_CONSTRAINT));
    CHECK_FALSE(mgr.CorruptionSuspected()); // an ordinary failure is not damage

    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(mgr, SQLITE_CORRUPT));
    CHECK(mgr.CorruptionSuspected());
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(mgr, SQLITE_CONSTRAINT));
    CHECK(mgr.CorruptionSuspected()); // a latch: later successes do not clear it
    CHECK(mgr.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
    CHECK(mgr.CorruptionSuspected());
}

TEST_CASE("LocalCacheManager corruption latch: SQLITE_NOTADB raises it too") {
    smatchet_tests::TempDbFile file("smatchet_corruption_latch_notadb_");
    LocalCacheManager mgr(file.Path());
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(mgr, SQLITE_NOTADB));
    CHECK(mgr.CorruptionSuspected());
}

TEST_CASE(
    "LocalCacheManager repair open: QuarantineExistingFile moves a healthy file aside and carries the queue over") {
    smatchet_tests::TempDbFile file("smatchet_repair_open_");
    {
        LocalCacheManager first(file.Path());
        REQUIRE(first.EnqueuePendingCreate("Jira@test#1", "{\"summary\":\"queued before repair\"}") > 0);
    }
    LocalCacheManager::OpenOptions options;
    options.QuarantineExistingFile = true;
    LocalCacheManager repaired(file.Path(), options);

    CHECK(repaired.RecoveryReport().Rebuilt);
    CHECK(repaired.RecoveryReport().SalvageAttempted);
    CHECK(repaired.RecoveryReport().SalvagedRows >= 1);
    CHECK(LocalCacheManagerTestAccess::QueryInt(repaired, "SELECT COUNT(*) FROM pending_creates") == 1);
    CHECK_FALSE(repaired.CorruptionSuspected()); // the new object starts with the latch down

    const ghc::filesystem::path dir = ghc::filesystem::path(file.Path()).parent_path();
    const std::string stem = ghc::filesystem::path(file.Path()).filename().string();
    int quarantined = 0;
    for (ghc::filesystem::directory_iterator it(dir); it != ghc::filesystem::directory_iterator(); ++it) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, stem.size(), stem) == 0 && name.find(".corrupt-") != std::string::npos &&
            name.find("-wal") == std::string::npos && name.find("-shm") == std::string::npos &&
            name.find(".salvage") == std::string::npos) {
            ++quarantined;
        }
    }
    CHECK(quarantined == 1);
}

TEST_CASE("LocalCacheManager repair open: without the option a healthy file is opened as it is") {
    smatchet_tests::TempDbFile file("smatchet_repair_not_requested_");
    {
        LocalCacheManager first(file.Path());
        REQUIRE(first.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
    }
    LocalCacheManager reopened(file.Path());
    CHECK_FALSE(reopened.RecoveryReport().Rebuilt);
    CHECK(LocalCacheManagerTestAccess::QueryInt(reopened, "SELECT COUNT(*) FROM pending_creates") == 1);
}

TEST_CASE("LocalCacheManager repair open: a failure after the move leaves the queue in the moved copy, and a retry "
          "carries it over") {
    smatchet_tests::TempDbFile file("smatchet_repair_fail_after_move_");
    {
        LocalCacheManager first(file.Path());
        REQUIRE(first.EnqueuePendingCreate("Jira@test#1", "{\"summary\":\"stranded unless salvaged\"}") > 0);
    }
    std::string movedTo;
    LocalCacheManager::OpenOptions failing;
    failing.QuarantineExistingFile = true;
    failing.QuarantinedTo = &movedTo;
    failing.FailAfterQuarantineForTest = true;
    CHECK_THROWS(LocalCacheManager(file.Path(), failing));
    REQUIRE_FALSE(movedTo.empty()); // the caller learns where the rows went before it learns the open failed
    CHECK(ghc::filesystem::exists(movedTo));
    CHECK_FALSE(ghc::filesystem::exists(file.Path())); // nothing left at the database path

    LocalCacheManager::OpenOptions retry;
    retry.SalvageFrom = movedTo;
    LocalCacheManager repaired(file.Path(), retry);
    CHECK(repaired.RecoveryReport().Rebuilt);
    CHECK(repaired.RecoveryReport().SalvagedRows >= 1);
    CHECK(LocalCacheManagerTestAccess::QueryInt(repaired, "SELECT COUNT(*) FROM pending_creates") == 1);
}

TEST_CASE("LocalCacheManager repair open: QuarantinedTo names the moved copy on success too") {
    smatchet_tests::TempDbFile file("smatchet_repair_quarantined_to_");
    {
        LocalCacheManager first(file.Path());
        REQUIRE(first.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
    }
    std::string movedTo;
    LocalCacheManager::OpenOptions options;
    options.QuarantineExistingFile = true;
    options.QuarantinedTo = &movedTo;
    LocalCacheManager repaired(file.Path(), options);
    CHECK(movedTo == repaired.RecoveryReport().QuarantinedPath);
    CHECK(ghc::filesystem::exists(movedTo));
}

TEST_CASE("LocalCacheManager corruption latch: a write path with its own catch raises it for a corruption code only") {
    smatchet_tests::TempDbFile file("smatchet_corruption_latch_own_catch_");
    LocalCacheManager mgr(file.Path());
    LocalCacheManagerTestAccess::NoteIfCorruption(mgr, SQLITE_CONSTRAINT);
    LocalCacheManagerTestAccess::NoteIfCorruption(mgr, SQLITE_FULL);
    CHECK_FALSE(mgr.CorruptionSuspected());
    LocalCacheManagerTestAccess::NoteIfCorruption(mgr, SQLITE_CORRUPT);
    CHECK(mgr.CorruptionSuspected());
}

TEST_CASE("LocalCacheManager open: a left-over journal of a transaction over several files is used up (today)") {
    smatchet_tests::TempDbFile file("smatchet_open_journal_");
    {
        LocalCacheManager mgr(file.Path());
        REQUIRE(mgr.EnqueuePendingCreate("Jira@test#1", "{}") > 0);
    }
    const std::string journal = file.Path() + "-journal";
    {
        std::ofstream out(journal.c_str(), std::ios::binary);
        out << std::string(512, 'x') << std::string("\xd9\xd5\x05\xf9\x20\xa1\x63\xd7", 8);
        REQUIRE(out.good());
    }
    LocalCacheManager mgr(file.Path());
    CHECK(LocalCacheManagerTestAccess::QueryInt(mgr, "SELECT COUNT(*) FROM pending_creates") == 1);
    CHECK_FALSE(ghc::filesystem::exists(journal));
}

#if !defined(_WIN32)
TEST_CASE("LocalCacheManager open: a new cache file gets the umask's permissions (today)") {
    smatchet_tests::TempDbFile file("smatchet_open_mode_");
    const mode_t before = ::umask(022);
    { LocalCacheManager mgr(file.Path()); }
    (void)::umask(before);
    struct stat info;
    REQUIRE(::stat(file.Path().c_str(), &info) == 0);
    CHECK((info.st_mode & 0777) == 0644);
}
#endif

TEST_CASE("LocalCacheManager corruption latch: a failed queue read or new create is not noticed (today, #2993)") {
    smatchet_tests::TempDbFile file("smatchet_corruption_latch_queue_");
    const std::vector<const char*> tables = {"pending_creates", "pending_field_edits", "pending_actions"};
    { LocalCacheManager cache(file.Path()); }
    std::vector<long long> offsets;
    {
        SQLite::Database raw(file.Path(), SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const long long pageSize = raw.execAndGet("PRAGMA page_size").getInt64();
        for (const char* table : tables) {
            SQLite::Statement root(raw, "SELECT rootpage FROM sqlite_master WHERE name = ?");
            root.bind(1, table);
            REQUIRE(root.executeStep());
            offsets.push_back((root.getColumn(0).getInt64() - 1) * pageSize);
        }
    }
    LocalCacheManager cache(file.Path());
    REQUIRE_FALSE(cache.CorruptionSuspected());
    {
        std::fstream bytes(file.Path(), std::ios::in | std::ios::out | std::ios::binary);
        const std::string junk(64, '\x7f');
        for (const long long offset : offsets) {
            bytes.seekp(offset);
            bytes.write(junk.data(), static_cast<std::streamsize>(junk.size()));
        }
        REQUIRE(bytes.good());
    }
    LocalCacheManagerTestAccess::WithGuard(cache, [&cache](const LocalCacheManager::ConnGuard& guard) {
        sqlite3_db_release_memory(
            LocalCacheManagerTestAccess::Conn(cache, guard).getHandle()); // pages read by the open
    });
    SUBCASE("create") { CHECK_THROWS(cache.EnqueuePendingCreate("Jira", "{}")); }
    SUBCASE("create, read") { CHECK_THROWS(cache.LoadPendingCreates()); }
    SUBCASE("field edit, read") { CHECK_THROWS(cache.LoadPendingFieldEdits()); }
    SUBCASE("action, read") { CHECK_THROWS(cache.LoadPendingActions()); }
    CHECK_FALSE(cache.CorruptionSuspected());
}

TEST_CASE("LocalCacheManager corruption latch: it is lost when the same file is reopened (today, #3011)") {
    smatchet_tests::TempDbFile file("smatchet_corruption_latch_lost_");
    {
        LocalCacheManager cache(file.Path());
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(cache, SQLITE_CORRUPT));
        REQUIRE(cache.CorruptionSuspected());
    }
    LocalCacheManager cache(file.Path()); // what a repair that failed puts back
    CHECK_FALSE(cache.CorruptionSuspected());
}
