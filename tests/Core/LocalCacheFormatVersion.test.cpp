// The cache database's format version (PRAGMA user_version) and what an open does to a file that has none, has
// today's, or has a newer one. The rule these cases pin: opening a cache file never costs the user a row, whatever its
// stamp says, and never rebuilds a healthy file.
//
// The legacy-shaped file is written with a raw connection in the shape an early build left on disk (no backend_key
// column on the queue, no v2 ticket tables), so the open has real additive work to do on it.

#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = ghc::filesystem;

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

TEST_CASE("cache format version: an unstamped legacy-shaped file keeps every row through an open") {
    smatchet_tests::TempDbFile file("smatchet_format_legacy_");
    SeedLegacyShapedCache(file.Path(), 0);
    REQUIRE(UserVersionOnDisk(file.Path()) == 0);

    OpenAndCheckLegacyRowsSurvive(file.Path());
    // Characterization of the behaviour before the format version existed: the open leaves the stamp alone.
    CHECK(UserVersionOnDisk(file.Path()) == 0);

    // A second open finds the same rows: nothing about the first one was one-shot.
    OpenAndCheckLegacyRowsSurvive(file.Path());
}

TEST_CASE("cache format version: a file stamped by a newer build keeps every row and its stamp") {
    smatchet_tests::TempDbFile file("smatchet_format_newer_");
    SeedLegacyShapedCache(file.Path(), 7);
    REQUIRE(UserVersionOnDisk(file.Path()) == 7);

    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == 7);
    OpenAndCheckLegacyRowsSurvive(file.Path());
    CHECK(UserVersionOnDisk(file.Path()) == 7);
}

TEST_CASE("cache format version: a new cache file") {
    smatchet_tests::TempDbFile file("smatchet_format_new_");
    { LocalCacheManager cache(file.Path()); }
    // Characterization of the behaviour before the format version existed: a new file is unstamped.
    CHECK(UserVersionOnDisk(file.Path()) == 0);
}
