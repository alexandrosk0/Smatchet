// LocalCacheManager's namespace retention (cache-hardening RP-5): the stats the sweep reads, the stamp, and the
// chunked queue-safe purge. The queue tables and the left-view history must come out of every purge byte for byte.

#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/SqliteMemFixture.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

using smatchet_tests::SqliteMemFixture;
using smatchet_tests::TempDbFile;

namespace {

CachedTicket Row(const std::string& id) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = "sum " + id;
    t.fieldRichValues["description"] = "<p>" + id + "</p>";
    return t;
}

TicketSyncMeta Meta() {
    TicketSyncMeta m;
    m.RemoteUpdated = "2026-01-01T00:00:00.000+0000";
    m.Fields = {"summary"};
    m.SyncedAtEpochSec = 100;
    return m;
}

void SeedNamespace(LocalCacheManager& cache, const std::string& key, int tickets) {
    std::vector<CachedTicket> rows;
    std::vector<TicketSyncMeta> metas;
    for (int i = 0; i < tickets; ++i) {
        rows.push_back(Row("T-" + std::to_string(i)));
        metas.push_back(Meta());
    }
    cache.SaveTicketsWithSyncMeta(key, rows, metas);
    cache.UpsertLookup(key, "users", "all", "{\"v\":1}");
    cache.UpsertLookup(key, "projects", "all", "{\"v\":2}");
}

int Count(LocalCacheManager& cache, const std::string& table, const std::string& key) {
    const std::string sql = "SELECT COUNT(*) FROM " + table + " WHERE backend_key = '" + key + "'";
    return LocalCacheManagerTestAccess::QueryInt(cache, sql.c_str());
}

const std::function<bool()> kNeverStop = []() { return false; };
const std::function<bool(const std::string&)> kNeverLive = [](const std::string&) { return false; };

const char* const kCacheTables[] = {"tickets_v2", "ticket_field_values_v2", "ticket_field_rich_values_v2",
                                    "ticket_sync_meta", "lookup_cache"};

} // namespace

TEST_SUITE("LocalCacheRetention") {

    TEST_CASE("stats list every namespace once, with its stamp and whether the queues hold it") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "KeyA", 3);
        SeedNamespace(fx.Ref(), "KeyB", 1);
        fx.Ref().EnqueuePendingCreate("KeyB", "{\"summary\":\"queued\"}");
        fx.Ref().StampCacheNamespacesSeen({"KeyA", "OnlyStamped", ""}, 1234);

        const std::vector<smatchet::persistence::CacheNamespaceStat> stats = fx.Ref().LoadCacheNamespaceStats();
        REQUIRE(stats.size() == 3u); // KeyA, KeyB, OnlyStamped (the empty key is never stamped)
        const auto find = [&](const std::string& key) {
            for (const auto& s : stats) {
                if (s.BackendKey == key) {
                    return s;
                }
            }
            return smatchet::persistence::CacheNamespaceStat();
        };
        CHECK(find("KeyA").Seen);
        CHECK(find("KeyA").LastSeenAtSec == 1234);
        CHECK_FALSE(find("KeyA").HasQueuedRows);
        CHECK_FALSE(find("KeyB").Seen);
        CHECK(find("KeyB").HasQueuedRows);
        CHECK(find("OnlyStamped").Seen);
    }

    TEST_CASE("stamping again moves the time; many namespaces are found without scanning every row") {
        SqliteMemFixture fx;
        for (int i = 0; i < 12; ++i) {
            SeedNamespace(fx.Ref(), "K" + std::to_string(i), 2);
        }
        fx.Ref().StampCacheNamespacesSeen({"K3"}, 10);
        fx.Ref().StampCacheNamespacesSeen({"K3"}, 20);
        const auto stats = fx.Ref().LoadCacheNamespaceStats();
        CHECK(stats.size() == 12u);
        for (const auto& s : stats) {
            if (s.BackendKey == "K3") {
                CHECK(s.LastSeenAtSec == 20);
            }
        }
    }

    TEST_CASE("a purge removes only the target namespace's cache rows and its stamp") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Old", 7);
        SeedNamespace(fx.Ref(), "Keep", 4);
        fx.Ref().StampCacheNamespacesSeen({"Old", "Keep"}, 1);

        const LocalCacheManager::CachePurgeResult r = fx.Ref().PurgeCacheNamespace("Old", 3, kNeverStop, kNeverLive);
        CHECK(r.Stopped == LocalCacheManager::CachePurgeStop::None);
        CHECK(r.TicketsDeleted == 7u);
        for (const char* table : kCacheTables) {
            CAPTURE(table);
            CHECK(Count(fx.Ref(), table, "Old") == 0);
        }
        CHECK(Count(fx.Ref(), "cache_namespace_seen", "Old") == 0);
        CHECK(Count(fx.Ref(), "tickets_v2", "Keep") == 4);
        CHECK(Count(fx.Ref(), "lookup_cache", "Keep") == 2);
        CHECK(Count(fx.Ref(), "cache_namespace_seen", "Keep") == 1);
        CHECK(LocalCacheManagerTestAccess::QueryInt(fx.Ref(), "SELECT COUNT(*) FROM ticket_sync_meta") == 4);
    }

    TEST_CASE("orphan field rows and saved lookups of a namespace with no ticket are purged too") {
        SqliteMemFixture fx;
        fx.Ref().UpsertLookup("Old", "users", "all", "{}");
        LocalCacheManagerTestAccess::WithGuard(fx.Ref(), [&](const LocalCacheManager::ConnGuard& guard) {
            SQLite::Database& db = LocalCacheManagerTestAccess::Conn(fx.Ref(), guard);
            db.exec("INSERT INTO ticket_field_values_v2 VALUES ('Old', 'GONE-1', 'summary', 'orphan')");
            db.exec("INSERT INTO ticket_sync_meta (backend_key, ticket_id, remote_updated, fields, synced_at) "
                    "VALUES ('Old', 'GONE-1', 'x', 'summary', 1)");
        });
        const auto r = fx.Ref().PurgeCacheNamespace("Old", 1, kNeverStop, kNeverLive);
        CHECK(r.Stopped == LocalCacheManager::CachePurgeStop::None);
        for (const char* table : kCacheTables) {
            CAPTURE(table);
            CHECK(Count(fx.Ref(), table, "Old") == 0);
        }
    }

    TEST_CASE("the queue tables and the left-view history come out of a purge unchanged") {
        TempDbFile file;
        LocalCacheManager cache(file.Path());
        SeedNamespace(cache, "Old", 5);
        // A queue row of ANOTHER backend (the namespace's own queued rows hold it, see the next case) and a
        // left-view row keyed by the namespace itself.
        cache.EnqueuePendingCreate("Other", "{\"summary\":\"queued\"}");
        cache.EnqueuePendingFieldEdit("Other", "X-1", "summary", "{\"f\":1}");
        cache.EnqueuePendingAction("Other", "comment", "X-1", "{}", "pending");
        std::vector<smatchet::LeftViewRecord> departures(1);
        departures[0].issueKey = "OLD-1";
        departures[0].backendKey = "Old";
        cache.CommitLeftViewDepartures(departures, 50, "Old", "view", "[]", 1);
        const auto dump = [&]() {
            std::string out;
            for (const char* table :
                 {"pending_creates", "pending_creates_dead", "pending_field_edits", "pending_field_edits_dead",
                  "pending_actions", "pending_actions_dead", "left_view_history"}) {
                out += table;
                out += '=' +
                       std::to_string(LocalCacheManagerTestAccess::QueryInt(
                           cache, (std::string("SELECT COUNT(*) FROM ") + table).c_str())) +
                       ';';
            }
            return out;
        };
        const std::string before = dump();
        const auto r = cache.PurgeCacheNamespace("Old", 2, kNeverStop, kNeverLive);
        CHECK(r.Stopped == LocalCacheManager::CachePurgeStop::None);
        CHECK(dump() == before);
        CHECK(Count(cache, "left_view_history", "Old") == 1);
    }

    TEST_CASE("a queued write of the namespace stops the purge before it deletes anything") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Old", 5);
        fx.Ref().EnqueuePendingCreate("Old", "{\"summary\":\"queued\"}");
        const auto r = fx.Ref().PurgeCacheNamespace("Old", 2, kNeverStop, kNeverLive);
        CHECK(r.Stopped == LocalCacheManager::CachePurgeStop::QueuedRows);
        CHECK(r.TicketsDeleted == 0u);
        CHECK(Count(fx.Ref(), "tickets_v2", "Old") == 5);
        CHECK(Count(fx.Ref(), "pending_creates", "Old") == 1);
    }

    TEST_CASE("a write queued between two chunks stops the purge there and leaves whole tickets") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Old", 6);
        int asked = 0;
        const auto r = fx.Ref().PurgeCacheNamespace(
            "Old", 2, [&]() { return false; },
            [&](const std::string&) {
                if (++asked == 2) { // the second chunk's check: a user queues an offline create now
                    fx.Ref().EnqueuePendingCreate("Old", "{\"summary\":\"late\"}");
                }
                return false;
            });
        CHECK(r.Stopped == LocalCacheManager::CachePurgeStop::QueuedRows);
        CHECK(r.TicketsDeleted == 2u); // only the first chunk went
        CHECK(Count(fx.Ref(), "tickets_v2", "Old") == 4);
        // Whole tickets only: every remaining ticket still has its field rows and meta.
        CHECK(Count(fx.Ref(), "ticket_field_values_v2", "Old") == 4);
        CHECK(Count(fx.Ref(), "ticket_field_rich_values_v2", "Old") == 4);
        CHECK(Count(fx.Ref(), "ticket_sync_meta", "Old") == 4);
    }

    TEST_CASE("a key that goes live stops the purge; a stop request ends it between chunks") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Old", 5);
        const auto live = fx.Ref().PurgeCacheNamespace("Old", 2, kNeverStop, [](const std::string&) { return true; });
        CHECK(live.Stopped == LocalCacheManager::CachePurgeStop::KeyLive);
        CHECK(Count(fx.Ref(), "tickets_v2", "Old") == 5);

        int chunks = 0;
        const auto stopped = fx.Ref().PurgeCacheNamespace("Old", 2, [&]() { return ++chunks > 1; }, kNeverLive);
        CHECK(stopped.Stopped == LocalCacheManager::CachePurgeStop::Requested);
        CHECK(stopped.TicketsDeleted == 2u);
        // The interrupted purge left whole tickets and the next one finishes it.
        CHECK(Count(fx.Ref(), "ticket_field_values_v2", "Old") == 3);
        const auto rest = fx.Ref().PurgeCacheNamespace("Old", 2, kNeverStop, kNeverLive);
        CHECK(rest.Stopped == LocalCacheManager::CachePurgeStop::None);
        CHECK(Count(fx.Ref(), "tickets_v2", "Old") == 0);
        CHECK(LocalCacheManagerTestAccess::QueryInt(fx.Ref(), "SELECT COUNT(*) FROM tickets_v2") == 0);
    }

    TEST_CASE("the file stays healthy after a purge") {
        TempDbFile file;
        {
            LocalCacheManager cache(file.Path());
            SeedNamespace(cache, "Old", 30);
            SeedNamespace(cache, "Keep", 30);
            cache.PurgeCacheNamespace("Old", 7, kNeverStop, kNeverLive);
            LocalCacheManagerTestAccess::WithGuard(cache, [&](const LocalCacheManager::ConnGuard& guard) {
                SQLite::Statement check(LocalCacheManagerTestAccess::Conn(cache, guard), "PRAGMA integrity_check");
                REQUIRE(check.executeStep());
                CHECK(check.getColumn(0).getString() == "ok");
            });
        }
        LocalCacheManager reopened(file.Path());
        CHECK(Count(reopened, "tickets_v2", "Keep") == 30);
        CHECK(Count(reopened, "tickets_v2", "Old") == 0);
    }

    TEST_CASE("an empty key and a zero chunk purge nothing") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Old", 2);
        CHECK(fx.Ref().PurgeCacheNamespace("", 5, kNeverStop, kNeverLive).TicketsDeleted == 0u);
        CHECK(fx.Ref().PurgeCacheNamespace("Old", 0, kNeverStop, kNeverLive).TicketsDeleted == 0u);
        CHECK(Count(fx.Ref(), "tickets_v2", "Old") == 2);
    }

    TEST_CASE("cache_meta values are read back and overwritten, unlike set-once flags") {
        SqliteMemFixture fx;
        std::string v;
        CHECK_FALSE(fx.Ref().TryGetCacheMetaValue("retention_sweep_last_at", v));
        fx.Ref().SetCacheMetaValue("retention_sweep_last_at", "100");
        REQUIRE(fx.Ref().TryGetCacheMetaValue("retention_sweep_last_at", v));
        CHECK(v == "100");
        fx.Ref().SetCacheMetaValue("retention_sweep_last_at", "200");
        REQUIRE(fx.Ref().TryGetCacheMetaValue("retention_sweep_last_at", v));
        CHECK(v == "200");
    }

    TEST_CASE("the one-time site re-key carries the stamp along") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "Jira", 2);
        fx.Ref().StampCacheNamespacesSeen({"Jira"}, 77);
        fx.Ref().RunOneTimeCacheIdentityRekey({{"Jira", "Jira@acme.example#abc"}});
        CHECK(Count(fx.Ref(), "cache_namespace_seen", "Jira") == 0);
        CHECK(Count(fx.Ref(), "cache_namespace_seen", "Jira@acme.example#abc") == 1);
    }

    TEST_CASE("LocalCacheManager keeps the stored board values of a row fetched without them (#2934)") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        CachedTicket stored = Row("ABC-1");
        stored.fieldValues["pv2.priority"] = "High";
        stored.fieldValues["pv2x"] = "no board field";
        TicketSyncMeta meta;
        meta.RemoteUpdated = "2026-01-01T00:00:00Z";
        cache.SaveTicketsWithSyncMeta("GitHub", {stored}, {meta}, false);

        CachedTicket got;
        CachedTicket renamed = Row("ABC-1");
        renamed.fieldValues["summary"] = "renamed";
        meta.RemoteUpdated = "2026-01-02T00:00:00Z"; // a newer version, so the stored row is replaced
        cache.SaveTicketsWithSyncMeta("GitHub", {renamed}, {meta}, false);
        REQUIRE(cache.TryGetTicket("GitHub", "ABC-1", got));
        CHECK(got.fieldValues["summary"] == "renamed");
        CHECK(got.GetFieldValue("pv2.priority") == "High");
        CHECK(got.fieldValues.count("pv2x") == 0);

        meta.RemoteUpdated = "2026-01-03T00:00:00Z";
        CachedTicket cleared = Row("ABC-1");
        cleared.fieldValues["pv2.priority"] = "";
        cache.SaveTicketsWithSyncMeta("GitHub", {cleared}, {meta}, false);
        REQUIRE(cache.TryGetTicket("GitHub", "ABC-1", got));
        CHECK(got.GetFieldValue("pv2.priority").empty());
    }
}
