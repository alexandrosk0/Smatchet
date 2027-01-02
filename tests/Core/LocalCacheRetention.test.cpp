// LocalCacheManager's namespace retention (cache-hardening RP-5): the stats the sweep reads, the stamp, and the
// chunked queue-safe purge. The queue tables and the left-view history must come out of every purge byte for byte.

#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/SqliteMemFixture.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "TimeNowPure.h"
#include "Tracker/IssueDraft.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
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

void SetSeen(LocalCacheManager& cache, const std::string& id, std::int64_t seenAt) {
    LocalCacheManagerTestAccess::Exec(cache, ("UPDATE ticket_last_seen SET seen_at = " + std::to_string(seenAt) +
                                              " WHERE backend_key = 'K' AND ticket_id = '" + id + "'")
                                                 .c_str());
}

std::int64_t SeenAt(LocalCacheManager& cache, const std::string& id) {
    return LocalCacheManagerTestAccess::QueryInt(
        cache, ("SELECT seen_at FROM ticket_last_seen WHERE backend_key = 'K' AND ticket_id = '" + id + "'").c_str());
}

constexpr std::int64_t kMaxAge = smatchet::persistence::kCachedRowMaxAgeSec;

const std::function<bool()> kNeverStop = []() { return false; };
const std::function<bool(const std::string&)> kNeverLive = [](const std::string&) { return false; };

const char* const kCacheTables[] = {"tickets_v2",       "ticket_field_values_v2", "ticket_field_rich_values_v2",
                                    "ticket_sync_meta", "ticket_last_seen",       "lookup_cache"};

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

    TEST_CASE("rows unseen for 30 days expire whole; the rest stays (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 4);
        SeedNamespace(fx.Ref(), "Other", 1);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        SetSeen(fx.Ref(), "T-0", now - kMaxAge - 1);
        SetSeen(fx.Ref(), "T-1", now - kMaxAge + 60);
        SetSeen(fx.Ref(), "T-2", now + 10 * 24 * 3600); // a clock that has gone back since
        const LocalCacheManager::RowExpiryResult r = fx.Ref().ExpireUnseenTickets("K", now, 100, kNeverStop);
        CHECK(r.TicketsDeleted == 1u);
        CHECK(r.ClocksStarted == 1u);
        CHECK_FALSE(r.Interrupted);
        CHECK(fx.Ref().GetAllTicketIds("K").size() == 3u);
        for (const char* table : {"tickets_v2", "ticket_field_values_v2", "ticket_field_rich_values_v2",
                                  "ticket_sync_meta", "ticket_last_seen"}) {
            CAPTURE(table);
            CHECK(Count(fx.Ref(), table, "K") == 3);
        }
        CHECK(Count(fx.Ref(), "tickets_v2", "Other") == 1); // T-0 of another namespace shares the id, not the fate
        CHECK(Count(fx.Ref(), "lookup_cache", "K") == 2);
        CHECK(SeenAt(fx.Ref(), "T-2") == now);
    }

    TEST_CASE("a cache from an older version loses no row: every clock starts at the first clean-up (#3169)") {
        TempDbFile file;
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        {
            LocalCacheManager cache(file.Path());
            SeedNamespace(cache, "K", 1203); // more than two transactions' worth
            LocalCacheManagerTestAccess::Exec(cache, "DROP TABLE ticket_last_seen");
        }
        LocalCacheManager cache(file.Path()); // the open adds the table
        LocalCacheManager::RowExpiryResult r = cache.ExpireUnseenTickets("K", now, 10000, kNeverStop);
        CHECK(r.ClocksStarted == 1203u);
        CHECK(r.TicketsDeleted == 0u);
        CHECK(cache.GetAllTicketIds("K").size() == 1203u);
        r = cache.ExpireUnseenTickets("K", now + kMaxAge, 10000, kNeverStop);
        CHECK(r.TicketsDeleted == 0u);
        r = cache.ExpireUnseenTickets("K", now + kMaxAge + 1, 10000, kNeverStop);
        CHECK(r.ClocksStarted == 0u);
        CHECK(r.TicketsDeleted == 1203u);
        CHECK(cache.GetAllTicketIds("K").empty());
    }

    TEST_CASE("one clean-up is bounded, and a stop request ends it between transactions (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 1100);
        const std::int64_t later = TimeNowPure::NowUnixSeconds() + kMaxAge + 3600;
        CHECK(fx.Ref().ExpireUnseenTickets("K", later, 700, kNeverStop).TicketsDeleted == 700u);
        CHECK(fx.Ref().GetAllTicketIds("K").size() == 400u);
        CHECK(fx.Ref().ExpireUnseenTickets("K", later, 0, kNeverStop).TicketsDeleted == 0u);
        SeedNamespace(fx.Ref(), "K", 1100);
        int asked = 0;
        const LocalCacheManager::RowExpiryResult r =
            fx.Ref().ExpireUnseenTickets("K", later, 5000, [&]() { return ++asked == 3; });
        CHECK(r.Interrupted);
        CHECK(r.TicketsDeleted == 500u);
    }

    TEST_CASE("no row with a queued offline write expires (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 7);
        fx.Ref().EnqueuePendingFieldEdit("K", "T-0", "summary", "{}");
        fx.Ref().EnqueuePendingAction("K", "comment", "T-1", "{}", "pending");
        IssueDraft draft;
        draft.ExistingIssueKey = "t-2"; // as a user typed it
        fx.Ref().EnqueuePendingCreate("K", IssueDraftHelpers::ToJson(draft));
        fx.Ref().EnqueuePendingFieldEdit("", "T-3", "summary", "{}");      // queued before the queues had a key
        fx.Ref().EnqueuePendingFieldEdit("Other", "T-4", "summary", "{}"); // another site's issue of the same name
        draft.ExistingIssueKey = "T-55";
        fx.Ref().EnqueuePendingCreate("K", IssueDraftHelpers::ToJson(draft)); // not T-5
        const std::int64_t later = TimeNowPure::NowUnixSeconds() + kMaxAge + 3600;
        CHECK(fx.Ref().ExpireUnseenTickets("K", later, 100, kNeverStop).TicketsDeleted == 3u);
        std::vector<std::string> left = fx.Ref().GetAllTicketIds("K");
        std::sort(left.begin(), left.end());
        CHECK(left == std::vector<std::string>{"T-0", "T-1", "T-2", "T-3"});
    }

    TEST_CASE("a row an older version refreshed since is not taken for an old one (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 2);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        SetSeen(fx.Ref(), "T-0", 1);
        SetSeen(fx.Ref(), "T-1", 1);
        LocalCacheManagerTestAccess::Exec(fx.Ref(), ("UPDATE ticket_sync_meta SET synced_at = " +
                                                     std::to_string(now - 60) + " WHERE ticket_id = 'T-1'")
                                                        .c_str());
        CHECK(fx.Ref().ExpireUnseenTickets("K", now, 100, kNeverStop).TicketsDeleted == 1u);
        CHECK(fx.Ref().GetAllTicketIds("K") == std::vector<std::string>{"T-1"});
    }

    TEST_CASE("marking rows as seen moves an old stamp, skips a fresh one and adds no row (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 3);
        SetSeen(fx.Ref(), "T-0", 5000);
        SetSeen(fx.Ref(), "T-1", 90000);
        SetSeen(fx.Ref(), "T-2", 1000000);
        fx.Ref().MarkTicketsSeen("K", {"T-0", "T-1", "T-2", "NOT-CACHED"}, 90100);
        CHECK(SeenAt(fx.Ref(), "T-0") == 90100);
        CHECK(SeenAt(fx.Ref(), "T-1") == 90000); // under an hour old: not worth a write
        CHECK(SeenAt(fx.Ref(), "T-2") == 90100); // from the future
        CHECK(Count(fx.Ref(), "ticket_last_seen", "K") == 3);
    }

    TEST_CASE("a deleted issue's row goes at once, or once its queued write is gone (#3169)") {
        SqliteMemFixture fx;
        SeedNamespace(fx.Ref(), "K", 3);
        const std::int64_t id = fx.Ref().EnqueuePendingFieldEdit("K", "T-1", "summary", "{}");
        CHECK(fx.Ref().DeleteTicketsGoneFromTracker("K", {"T-0", "T-1", "NOT-CACHED"}) == 1u);
        CHECK(fx.Ref().GetAllTicketIds("K").size() == 2u);
        CHECK(fx.Ref().GetTicketSyncMeta("K").count("T-1") == 0u);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        CHECK(fx.Ref().ExpireUnseenTickets("K", now, 100, kNeverStop).TicketsDeleted == 0u);
        fx.Ref().DeletePendingFieldEdit(id);
        CHECK(fx.Ref().ExpireUnseenTickets("K", now, 100, kNeverStop).TicketsDeleted == 1u);
        CHECK(fx.Ref().GetAllTicketIds("K") == std::vector<std::string>{"T-2"});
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

    TEST_CASE("LocalCacheManager keeps the stored parent of a row whose parent was not read") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const auto save = [&cache](const CachedTicket& row, const std::string& version) {
            TicketSyncMeta meta;
            meta.RemoteUpdated = version;
            cache.SaveTicketsWithSyncMeta("Plane", {row}, {meta}, false);
            CachedTicket got;
            REQUIRE(cache.TryGetTicket("Plane", "ABC-1", got));
            return got;
        };
        CachedTicket stored = Row("ABC-1");
        stored.fieldValues["parent"] = "OPS-7";
        stored.fieldValues["labels"] = "bug";
        save(stored, "2026-01-01T00:00:00Z");

        CachedTicket next = Row("ABC-1");
        std::string expected = "OPS-7";
        SUBCASE("not read") { next.ParentNotRead = true; }
        SUBCASE("not read, and the version is not known") {
            next.ParentNotRead = true;
            CHECK(save(next, "").GetFieldValue("parent") == expected);
        }
        SUBCASE("left out: Jira says so that there is none") { expected.clear(); }
        SUBCASE("removed") {
            next.fieldValues["parent"] = "";
            expected.clear();
        }
        const CachedTicket got = save(next, "2026-01-02T00:00:00Z");
        CHECK(got.GetFieldValue("parent") == expected);
        CHECK(got.fieldValues.count("labels") == 0); // no other field is kept
    }
}
