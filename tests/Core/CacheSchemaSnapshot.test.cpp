// The cache database's schema, pinned as a snapshot: the tables, columns and indexes a NEW cache file gets must equal
// tests/fixtures/cache-schema/schema-v1.txt. A schema change then shows up in review as a diff of that file, next to
// the code that made it, and an accidental one (a renamed column, a dropped index, a changed default) fails here.
//
// The Persistence rule is additive-only: a correct change ADDS lines to the snapshot. A removed or changed line is a
// column or table an existing user's file still has; it needs the versioned step the Persistence AGENTS.md describes.
//
// To accept an intended change, run the test once with SMATCHET_UPDATE_CACHE_SCHEMA_SNAPSHOT=1 (it rewrites the file)
// and commit the diff.

#include "../support/CacheSchemaDump.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

const char* const kSnapshotPath = SMATCHET_TESTS_REPO_ROOT "/tests/fixtures/cache-schema/schema-v1.txt";

std::vector<std::string> ReadSnapshotLines() {
    std::vector<std::string> lines;
    std::ifstream in(kSnapshotPath, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back(); // a checkout with CRLF line endings
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        lines.push_back(line);
    }
    return lines;
}

bool UpdateRequested() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: read-only, test process
#endif
    const char* value = std::getenv("SMATCHET_UPDATE_CACHE_SCHEMA_SNAPSHOT");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return value != nullptr && value[0] == '1';
}

std::vector<std::string> FreshCacheSchema() {
    smatchet_tests::TempDbFile file("smatchet_schema_snapshot_");
    { LocalCacheManager cache(file.Path()); }
    SQLite::Database db(file.Path(), SQLite::OPEN_READONLY);
    return smatchet_tests::DumpCacheSchema(db);
}

/// Tables a build without the matching feature does not create.
std::set<std::string> TablesThisBuildOmits() {
    std::set<std::string> omitted;
#if !defined(SMATCHET_WITH_AI)
    omitted.insert("ai_chat_messages");
#endif
    return omitted;
}

} // namespace

TEST_CASE("cache schema: a new cache file has exactly the tables, columns and indexes of the snapshot") {
    const std::vector<std::string> actual = FreshCacheSchema();
    REQUIRE_FALSE(actual.empty());

    if (UpdateRequested()) {
#if defined(SMATCHET_WITH_AI)
        std::ofstream out(kSnapshotPath, std::ios::binary | std::ios::trunc);
        out << "# The cache database schema a new file gets (tests/Core/CacheSchemaSnapshot.test.cpp).\n"
            << "# Additive-only: a correct change adds lines. Regenerate with\n"
            << "# SMATCHET_UPDATE_CACHE_SCHEMA_SNAPSHOT=1 and commit the diff.\n"
            << smatchet_tests::JoinLines(actual);
        REQUIRE(out.good());
#else
        FAIL("regenerate the snapshot with a build that has SMATCHET_WITH_AI, so it holds every table");
#endif
    }

    const std::vector<std::string> expected =
        smatchet_tests::WithoutTables(ReadSnapshotLines(), TablesThisBuildOmits());
    REQUIRE_MESSAGE(!expected.empty(), "the schema snapshot is missing or empty: " << kSnapshotPath);

    const std::vector<std::string> missing = smatchet_tests::MissingLines(expected, actual);
    const std::vector<std::string> added = smatchet_tests::MissingLines(actual, expected);
    CHECK_MESSAGE(missing.empty(), "the snapshot has lines the schema no longer has (a removed or changed column, "
                                   "table or index is not additive):\n"
                                       << smatchet_tests::JoinLines(missing));
    CHECK_MESSAGE(added.empty(), "the schema has lines the snapshot does not (accept an intended addition with "
                                 "SMATCHET_UPDATE_CACHE_SCHEMA_SNAPSHOT=1):\n"
                                     << smatchet_tests::JoinLines(added));
}

TEST_CASE("cache schema: the dump reads a column added by ALTER TABLE like one in CREATE TABLE") {
    // The property the release-fixture test relies on: an upgraded file and a new one compare equal when their shapes
    // are equal, whatever order the columns were added in.
    smatchet_tests::TempDbFile created("smatchet_schema_dump_a_");
    smatchet_tests::TempDbFile altered("smatchet_schema_dump_b_");
    std::vector<std::string> a;
    std::vector<std::string> b;
    {
        SQLite::Database db(created.Path(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("CREATE TABLE q (id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
                "backend_key TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL)");
        db.exec("CREATE INDEX idx_q_created ON q(created_at DESC)");
        a = smatchet_tests::DumpCacheSchema(db);
    }
    {
        SQLite::Database db(altered.Path(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("CREATE TABLE q (id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
                "created_at INTEGER NOT NULL)");
        db.exec("ALTER TABLE q ADD COLUMN backend_key TEXT NOT NULL DEFAULT ''");
        db.exec("CREATE INDEX idx_q_created ON q(created_at DESC)");
        b = smatchet_tests::DumpCacheSchema(db);
    }
    CHECK(a == b);
    REQUIRE(a.size() == 7u); // the table, its AUTOINCREMENT, four columns, one index; sqlite_sequence is left out
    CHECK(a[0] == "table q");
    CHECK(a[1] == "  autoincrement q");
    CHECK(a[6] == "  index q idx_q_created unique=0 (created_at DESC)");

    // A changed default, a dropped NOT NULL, a dropped AUTOINCREMENT, and an index made partial or given another
    // collation are each a different line.
    smatchet_tests::TempDbFile changed("smatchet_schema_dump_c_");
    SQLite::Database db(changed.Path(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("CREATE TABLE q (id INTEGER PRIMARY KEY, payload TEXT, "
            "backend_key TEXT NOT NULL DEFAULT 'x', created_at INTEGER NOT NULL)");
    db.exec("CREATE INDEX idx_q_created ON q(created_at DESC) WHERE created_at > 0");
    const std::vector<std::string> c = smatchet_tests::DumpCacheSchema(db);
    CHECK(smatchet_tests::MissingLines(a, c).size() == 4u);
    db.exec("CREATE INDEX idx_q_key ON q(backend_key COLLATE NOCASE)");
    const std::vector<std::string> d = smatchet_tests::DumpCacheSchema(db);
    CHECK(std::find(d.begin(), d.end(), "  index q idx_q_created unique=0 (created_at DESC) partial") != d.end());
    CHECK(std::find(d.begin(), d.end(), "  index q idx_q_key unique=0 (backend_key COLLATE NOCASE)") != d.end());
}
