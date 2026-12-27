// The cache database's format version (PRAGMA user_version) and what an open does to a file that has none, has
// today's, or has a newer one. The rule these cases pin: opening a cache file never costs the user a row, whatever its
// stamp says, and never rebuilds a healthy file.
//
// The legacy-shaped file is written with a raw connection in the shape an early build left on disk (no backend_key
// column on the queue, no v2 ticket tables), so the open has real additive work to do on it.

#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"
#include "Persistence/CacheFormatVersionPure.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <sqlite3.h> // sqlite3_busy_handler: the deterministic lock hand-over in the race case

#include <exception>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = ghc::filesystem;

using smatchet::persistence::CacheFormatStamp;
using smatchet::persistence::DecideCacheFormatStamp;
using smatchet::persistence::kCacheFormatVersion;

// The decision is constexpr, so its table is checked by the compiler.
static_assert(kCacheFormatVersion == 1, "a bump needs an approved plan (Persistence AGENTS.md)");
static_assert(DecideCacheFormatStamp(0) == CacheFormatStamp::Stamp, "an unstamped file is stamped");
static_assert(DecideCacheFormatStamp(-1) == CacheFormatStamp::Stamp, "a value no build writes is not trusted");
static_assert(DecideCacheFormatStamp(kCacheFormatVersion) == CacheFormatStamp::Current, "today's stamp is kept");
static_assert(DecideCacheFormatStamp(kCacheFormatVersion + 1) == CacheFormatStamp::NewerOnDisk, "never lowered");
static_assert(DecideCacheFormatStamp(2147483647) == CacheFormatStamp::NewerOnDisk, "never lowered");

void SeedLegacyShapedCache(const std::string& path, int userVersion) {
    SQLite::Database db(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("CREATE TABLE tickets (id TEXT PRIMARY KEY)");
    db.exec("CREATE TABLE ticket_field_values (ticket_id TEXT NOT NULL, field_key TEXT NOT NULL, field_value TEXT, "
            "PRIMARY KEY(ticket_id, field_key))");
    db.exec("CREATE TABLE pending_creates (id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
            "attempts INTEGER NOT NULL DEFAULT 0, last_error TEXT, created_at INTEGER NOT NULL)");
    db.exec("CREATE TABLE cache_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    db.exec("INSERT INTO tickets (id) VALUES ('OLD-1'), ('OLD-2')");
    db.exec("INSERT INTO ticket_field_values VALUES ('OLD-1', 'summary', 'First old ticket')");
    db.exec("INSERT INTO pending_creates (payload, attempts, last_error, created_at) "
            "VALUES ('{\"summary\":\"queued before the upgrade\"}', 2, 'offline', 1700000000)");
    db.exec("INSERT INTO cache_meta (key, value) VALUES ('some_flag_v1', '1')");
    if (userVersion != 0) {
        db.exec("PRAGMA user_version = " + std::to_string(userVersion));
    }
}

int UserVersionOnDisk(const std::string& path) {
    SQLite::Database db(path, SQLite::OPEN_READONLY);
    return db.execAndGet("PRAGMA user_version").getInt();
}

/// One text result of `sql`, read through a separate read-only connection.
std::string QueryText(const std::string& path, const char* sql) {
    SQLite::Database db(path, SQLite::OPEN_READONLY);
    SQLite::Statement q(db, sql);
    return q.executeStep() ? q.getColumn(0).getString() : std::string("<no row>");
}

/// True when a `<db>.corrupt-<ts>` file sits beside the database: the open moved the file aside and rebuilt it.
bool WasQuarantined(const std::string& path) {
    const fs::path file(path);
    const std::string prefix = file.filename().string() + ".corrupt-";
    std::error_code ec;
    bool found = false;
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().compare(0, prefix.size(), prefix) == 0) {
            found = true;
        }
    }
    REQUIRE_MESSAGE(!ec, "the database's directory could not be listed: " << ec.message());
    return found;
}

/// Removes what a rebuild left beside the database, which TempDbFile does not know about.
void RemoveQuarantined(const std::string& path) {
    const fs::path file(path);
    const std::string prefix = file.filename().string() + ".corrupt-";
    std::vector<fs::path> doomed;
    std::error_code ec;
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().compare(0, prefix.size(), prefix) == 0) {
            doomed.push_back(it->path());
        }
    }
    for (const fs::path& victim : doomed) {
        fs::remove(victim, ec);
    }
}

/// A busy handler that lets the other connection commit the first time the waiting one finds the file locked.
struct CommitOnBusy {
    SQLite::Database* Other;
    int Calls;

    static int OnBusy(void* self, int) {
        CommitOnBusy& state = *static_cast<CommitOnBusy*>(self);
        if (++state.Calls > 1) {
            return 0; // give up: the test then fails on its checks instead of hanging
        }
        try {
            state.Other->exec("COMMIT");
        } catch (const std::exception&) {
            return 0; // must not throw through SQLite's C frames
        }
        return 1;
    }
};

/// Opens the file with LocalCacheManager (the constructor only; the app's one-time migrations are separate calls) and
/// checks that every row the legacy-shaped seed wrote is still there with its values.
void OpenAndCheckLegacyRowsSurvive(const std::string& path) {
    {
        LocalCacheManager cache(path);
        CHECK_FALSE(cache.RecoveryReport().Rebuilt);
        CHECK_FALSE(cache.CorruptionSuspected());

        const std::vector<PendingCreate> pending = cache.LoadPendingCreates();
        REQUIRE(pending.size() == 1u);
        CHECK(pending[0].Payload == "{\"summary\":\"queued before the upgrade\"}");
        CHECK(pending[0].Attempts == 2);
        CHECK(pending[0].LastError == "offline");
        CHECK(pending[0].CreatedAtEpochSec == 1700000000);
        CHECK(cache.HasCacheMetaFlag("some_flag_v1"));
    }
    CHECK_FALSE(WasQuarantined(path));
    CHECK(QueryText(path, "SELECT group_concat(id, ',') FROM (SELECT id FROM tickets ORDER BY id)") == "OLD-1,OLD-2");
    CHECK(QueryText(path, "SELECT ticket_id || '|' || field_key || '|' || field_value || '|' || COUNT(*) OVER () "
                          "FROM ticket_field_values") == "OLD-1|summary|First old ticket|1");
    CHECK(QueryText(path, "SELECT COUNT(*) || '|' || MIN(id) FROM pending_creates") == "1|1");
}

} // namespace

TEST_CASE("cache format version: an unstamped legacy-shaped file keeps every row and is stamped by the open") {
    smatchet_tests::TempDbFile file("smatchet_format_legacy_");
    SeedLegacyShapedCache(file.Path(), 0);
    REQUIRE(UserVersionOnDisk(file.Path()) == 0);

    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);

    // A second open finds the same rows and the same stamp: the upgrade is idempotent.
    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);
}

TEST_CASE("cache format version: a file stamped by a newer build keeps every row and its stamp") {
    smatchet_tests::TempDbFile file("smatchet_format_newer_");
    SeedLegacyShapedCache(file.Path(), 7);
    REQUIRE(UserVersionOnDisk(file.Path()) == 7);

    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == 7);
    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == 7);
    {
        LocalCacheManager cache(file.Path());
        CHECK(cache.ReadFormatVersion() == 7);
    }
}

TEST_CASE("cache format version: a negative stamp is replaced and costs no row") {
    smatchet_tests::TempDbFile file("smatchet_format_negative_");
    SeedLegacyShapedCache(file.Path(), -3);
    REQUIRE(UserVersionOnDisk(file.Path()) == -3);

    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);
}

TEST_CASE("cache format version: a new cache file is stamped, and the manager reports the stamp") {
    smatchet_tests::TempDbFile file("smatchet_format_new_");
    {
        LocalCacheManager cache(file.Path());
        CHECK(cache.ReadFormatVersion() == kCacheFormatVersion);
    }
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);
}

TEST_CASE("cache format version: the file rebuilt after a corrupt one is stamped") {
    smatchet_tests::TempDbFile file("smatchet_format_corrupt_");
    {
        std::ofstream out(file.Path(), std::ios::binary | std::ios::trunc);
        REQUIRE(out.good());
        // Longer than a database header and not one, so SQLite reports "file is not a database".
        for (int i = 0; i < 64; ++i) {
            out << "this is not a sqlite database file. ";
        }
        REQUIRE(out.good());
    }
    {
        LocalCacheManager cache(file.Path());
        REQUIRE(cache.RecoveryReport().Rebuilt);
        CHECK(cache.ReadFormatVersion() == kCacheFormatVersion);
    }
    CHECK(WasQuarantined(file.Path()));
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);
    RemoveQuarantined(file.Path());
}

TEST_CASE("cache format version: a stamp that cannot be written fails nothing, and a later open writes it") {
    smatchet_tests::TempDbFile file("smatchet_format_locked_");
    {
        LocalCacheManager cache(file.Path());
        LocalCacheManagerTestAccess::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
            SQLite::Database& db = LocalCacheManagerTestAccess::Conn(cache, guard);
            db.exec("PRAGMA user_version = 0");
            db.setBusyTimeout(50);
        });
        {
            // Another process holding the write lock, as a second Smatchet in the middle of a write would.
            SQLite::Database other(file.Path(), SQLite::OPEN_READWRITE);
            other.exec("BEGIN IMMEDIATE");
            LocalCacheManagerTestAccess::StampFormatVersion(cache);
            CHECK_FALSE(cache.CorruptionSuspected());
            CHECK(cache.ReadFormatVersion() == 0);
            other.exec("ROLLBACK");
        }
        // The cache is still usable on the same connection.
        CHECK(cache.LoadPendingCreates().empty());
    }
    REQUIRE(UserVersionOnDisk(file.Path()) == 0);
    { LocalCacheManager cache(file.Path()); }
    CHECK(UserVersionOnDisk(file.Path()) == kCacheFormatVersion);
}

TEST_CASE("cache format version: a newer stamp written between the read and the write is kept") {
    smatchet_tests::TempDbFile file("smatchet_format_race_");
    LocalCacheManager cache(file.Path());
    SQLite::Database other(file.Path(), SQLite::OPEN_READWRITE);
    CommitOnBusy state{&other, 0};
    LocalCacheManagerTestAccess::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        SQLite::Database& db = LocalCacheManagerTestAccess::Conn(cache, guard);
        db.exec("PRAGMA user_version = 0");
        // The other process has written its newer stamp but not committed: the stamp's first read still sees 0.
        other.exec("BEGIN IMMEDIATE");
        other.exec("PRAGMA user_version = 2");
        // It commits exactly while the stamp waits for the write lock, so only the read under the lock sees 2.
        REQUIRE(sqlite3_busy_handler(db.getHandle(), &CommitOnBusy::OnBusy, &state) == SQLITE_OK);
    });
    LocalCacheManagerTestAccess::StampFormatVersion(cache);
    CHECK(state.Calls == 1);
    CHECK(cache.ReadFormatVersion() == 2);
    LocalCacheManagerTestAccess::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
        sqlite3_busy_handler(LocalCacheManagerTestAccess::Conn(cache, guard).getHandle(), nullptr, nullptr);
    });
}
