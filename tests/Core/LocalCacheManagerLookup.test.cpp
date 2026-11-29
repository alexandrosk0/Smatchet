// LocalCacheManager's ILookupCache half (LocalCacheManager_Lookup.cpp) — the `lookup_cache` table
// behind offline read-side lookups such as the remembered workflow (Quality Pillar 6). In-memory
// cases (SqliteMemFixture): the CRUD round trip, replace-on-upsert and backend/kind namespacing.
// The file-backed cases (restart persistence, an older cache file gaining the table) live in
// LocalCacheManagerLookupPersist.test.cpp.

#include "../support/SqliteMemFixture.h"

#include "ILookupCache.h"
#include "LocalCacheManager.h"

#include <doctest/doctest.h>

#include <map>
#include <string>
#include <vector>

using smatchet_tests::SqliteMemFixture;

namespace {

constexpr const char* kKind = "workflow_transitions";

} // namespace

TEST_SUITE("LocalCacheManagerLookup") {

    TEST_CASE("upsert, get, load and delete round-trip") {
        SqliteMemFixture fx;
        ILookupCache& cache = fx.Ref();

        REQUIRE(cache.UpsertLookup("Jira", kKind, "PROJ|bug|1", R"([{"id":"2","name":"In Progress"}])"));
        REQUIRE(cache.UpsertLookup("Jira", kKind, "PROJ|bug|2", R"([{"id":"3","name":"Done"}])"));

        LookupCacheRow row;
        REQUIRE(cache.TryGetLookup("Jira", kKind, "PROJ|bug|1", row));
        CHECK(row.CacheKey == "PROJ|bug|1");
        CHECK(row.PayloadJson == R"([{"id":"2","name":"In Progress"}])");
        CHECK(row.UpdatedAtEpochSec > 0);
        CHECK(cache.LoadLookups("Jira", kKind).size() == 2);

        CHECK(cache.DeleteLookup("Jira", kKind, "PROJ|bug|1"));
        CHECK_FALSE(cache.TryGetLookup("Jira", kKind, "PROJ|bug|1", row));
        const std::vector<LookupCacheRow> rest = cache.LoadLookups("Jira", kKind);
        REQUIRE(rest.size() == 1);
        CHECK(rest[0].CacheKey == "PROJ|bug|2");
        CHECK(cache.DeleteLookup("Jira", kKind, "missing")); // deleting nothing is not an error
    }

    TEST_CASE("upsert replaces the row for the same key") {
        SqliteMemFixture fx;
        ILookupCache& cache = fx.Ref();
        REQUIRE(cache.UpsertLookup("Jira", kKind, "PROJ|bug|1", "[1]"));
        REQUIRE(cache.UpsertLookup("Jira", kKind, "PROJ|bug|1", "[2]"));

        const std::vector<LookupCacheRow> rows = cache.LoadLookups("Jira", kKind);
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].PayloadJson == "[2]");
    }

    TEST_CASE("backends and kinds are isolated namespaces") {
        SqliteMemFixture fx;
        ILookupCache& cache = fx.Ref();
        REQUIRE(cache.UpsertLookup("Jira", kKind, "K", "[\"jira\"]"));
        REQUIRE(cache.UpsertLookup("Plane", kKind, "K", "[\"plane\"]"));
        REQUIRE(cache.UpsertLookup("Jira", "other_kind", "K", "[\"other\"]"));

        LookupCacheRow row;
        REQUIRE(cache.TryGetLookup("Plane", kKind, "K", row));
        CHECK(row.PayloadJson == "[\"plane\"]");
        CHECK(cache.LoadLookups("Jira", kKind).size() == 1);
        CHECK(cache.LoadLookups("GitHub", kKind).empty());

        REQUIRE(cache.DeleteLookup("Jira", kKind, "K"));
        CHECK(cache.TryGetLookup("Plane", kKind, "K", row));
        CHECK(cache.TryGetLookup("Jira", "other_kind", "K", row));
    }

    // cache-hardening RP-4: the concrete-only pair behind the saved owned id sets (one row per backend key and pane).
    TEST_CASE("ReplaceLookupRowsForCacheKey swaps one cache key's rows across every backend in one step") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        constexpr const char* kOwned = "pane_owned_ids";
        REQUIRE(cache.UpsertLookup("Jira", kOwned, "pane-1", "old-jira"));
        REQUIRE(cache.UpsertLookup("Plane", kOwned, "pane-1", "old-plane"));
        REQUIRE(cache.UpsertLookup("Jira", kOwned, "pane-2", "sibling"));
        REQUIRE(cache.UpsertLookup("Jira", kKind, "pane-1", "other kind, same key"));

        std::map<std::string, std::string> rows;
        rows["GitHub"] = "new-github";
        rows["Jira"] = "new-jira";
        REQUIRE(cache.ReplaceLookupRowsForCacheKey(kOwned, "pane-1", rows));

        const std::vector<LocalCacheManager::BackendLookupRow> all = cache.LoadLookupsAllBackends(kOwned);
        REQUIRE(all.size() == 3u); // ordered by (backend key, cache key)
        CHECK(all[0].BackendKey == "GitHub");
        CHECK(all[0].CacheKey == "pane-1");
        CHECK(all[0].PayloadJson == "new-github");
        CHECK(all[0].UpdatedAtEpochSec > 0);
        CHECK(all[1].BackendKey == "Jira");
        CHECK(all[1].CacheKey == "pane-1");
        CHECK(all[1].PayloadJson == "new-jira");
        CHECK(all[2].CacheKey == "pane-2"); // another pane's row is untouched
        LookupCacheRow row;
        CHECK_FALSE(cache.TryGetLookup("Plane", kOwned, "pane-1", row)); // a backend not in the new set is gone
        REQUIRE(cache.TryGetLookup("Jira", kKind, "pane-1", row));       // another kind is untouched
        CHECK(row.PayloadJson == "other kind, same key");

        // An empty set deletes the key's rows everywhere.
        REQUIRE(cache.ReplaceLookupRowsForCacheKey(kOwned, "pane-1", std::map<std::string, std::string>()));
        const std::vector<LocalCacheManager::BackendLookupRow> rest = cache.LoadLookupsAllBackends(kOwned);
        REQUIRE(rest.size() == 1u);
        CHECK(rest[0].CacheKey == "pane-2");
        CHECK(cache.LoadLookupsAllBackends("nothing_here").empty());
    }

} // TEST_SUITE
