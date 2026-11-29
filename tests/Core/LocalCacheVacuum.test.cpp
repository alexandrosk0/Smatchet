// Incremental auto-vacuum of the local cache (cache-hardening RP-6): a NEW file is created with it, a file that
// already existed keeps its own mode and is never vacuumed, and the step gives free pages back in small bites.

#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/SqliteMemFixture.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet_tests::SqliteMemFixture;
using smatchet_tests::TempDbFile;

namespace {

void SeedAndPurge(LocalCacheManager& cache) {
    std::vector<CachedTicket> rows;
    for (int i = 0; i < 400; ++i) {
        CachedTicket t;
        t.id = "T-" + std::to_string(i);
        t.fieldValues["summary"] = std::string(6000, 'x'); // bulky rows, so the purge frees real pages
        rows.push_back(t);
    }
    cache.SaveTickets("Old", rows);
    cache.PurgeCacheNamespace("Old", 100, []() { return false; }, [](const std::string&) { return false; });
}

int Pragma(LocalCacheManager& cache, const char* name) {
    return LocalCacheManagerTestAccess::QueryInt(cache, (std::string("PRAGMA ") + name).c_str());
}

const std::function<bool()> kNeverStop = []() { return false; };

} // namespace

TEST_SUITE("LocalCacheVacuum") {

    TEST_CASE("a new file is created with incremental auto-vacuum") {
        TempDbFile file;
        LocalCacheManager cache(file.Path());
        CHECK(Pragma(cache, "auto_vacuum") == 2);
    }

    TEST_CASE("a purge leaves free pages and the step hands them all back, never a full vacuum") {
        TempDbFile file;
        LocalCacheManager cache(file.Path());
        SeedAndPurge(cache);
        const int freeBefore = Pragma(cache, "freelist_count");
        REQUIRE(freeBefore > 256); // more than one step's worth
        const std::size_t freed = cache.IncrementalVacuumStep(kNeverStop);
        CHECK(freed == static_cast<std::size_t>(freeBefore));
        CHECK(Pragma(cache, "freelist_count") == 0);
        CHECK(cache.LoadCacheNamespaceStats().empty());
    }

    TEST_CASE("a stop request ends the vacuum between steps") {
        TempDbFile file;
        LocalCacheManager cache(file.Path());
        SeedAndPurge(cache);
        const int freeBefore = Pragma(cache, "freelist_count");
        REQUIRE(freeBefore > 256);
        int asked = 0;
        const std::size_t freed = cache.IncrementalVacuumStep([&]() { return ++asked > 1; });
        CHECK(freed > 0u);
        CHECK(freed <= 256u); // one step, however the pages are laid out
        CHECK(Pragma(cache, "freelist_count") == freeBefore - static_cast<int>(freed));
    }

    TEST_CASE("a file created before this feature keeps its mode and is not vacuumed") {
        TempDbFile file;
        {
            SQLite::Database legacy(file.Path(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
            legacy.exec("CREATE TABLE legacy_marker (id INTEGER)"); // a table exists: auto_vacuum is fixed at 0
        }
        LocalCacheManager cache(file.Path());
        CHECK(Pragma(cache, "auto_vacuum") == 0);
        SeedAndPurge(cache);
        const int freeBefore = Pragma(cache, "freelist_count");
        REQUIRE(freeBefore > 0);
        CHECK(cache.IncrementalVacuumStep(kNeverStop) == 0u);
        CHECK(Pragma(cache, "freelist_count") == freeBefore); // freed pages are reused, not returned
    }

    TEST_CASE("a memory database has nothing to vacuum") {
        SqliteMemFixture fx;
        CHECK(fx.Ref().IncrementalVacuumStep(kNeverStop) == 0u);
    }
}
