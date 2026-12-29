// LocalCacheManager's ticket_sync_meta table (docs/plans/active/delta-sync.md § Phases (phase 2)) - the SQLite
// specifics the dual-impl SyncCacheContract cannot see: the table is a separate additive table that
// survives a reopen (the one file-backed case here: a reopen needs the same bytes, which :memory: cannot give), a
// ticket save does not reset it (tickets_v2 is INSERT OR REPLACE), a delete takes the meta with it in the same
// transaction, and the one-time site re-key carries it along.

#include "../support/SqliteMemFixture.h"
#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/TempDbFile.h"

#include "LocalCacheManager.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using smatchet_tests::SqliteMemFixture;
using smatchet_tests::TempDbFile;

namespace {

CachedTicket Row(const std::string& id, const std::string& updated, const std::string& summary = "s") {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    t.fieldValues["updated"] = updated;
    return t;
}

TicketSyncMeta Meta(const std::string& updated, std::vector<std::string> fields, std::int64_t at = 100) {
    TicketSyncMeta m;
    m.RemoteUpdated = updated;
    m.Fields = std::move(fields);
    m.SyncedAtEpochSec = at;
    return m;
}

} // namespace

TEST_SUITE("LocalCacheTicketSyncMeta") {

    TEST_CASE("meta round-trips through a reopen of the cache file") {
        TempDbFile file;
        {
            LocalCacheManager cache(file.Path());
            cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T1")}, {Meta("T1", {"summary", "updated"}, 4242)});
        }
        LocalCacheManager reopened(file.Path());
        const auto meta = reopened.GetTicketSyncMeta("K");
        REQUIRE(meta.size() == 1u);
        const TicketSyncMeta& m = meta.at("A-1");
        CHECK(m.RemoteUpdated == "T1");
        CHECK(m.Fields == std::vector<std::string>{"summary", "updated"});
        CHECK(m.SyncedAtEpochSec == 4242);
    }

    TEST_CASE("a plain ticket save invalidates the meta") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T1")}, {Meta("T1", {"summary", "updated"})});
        REQUIRE(cache.GetTicketSyncMeta("K").count("A-1") == 1u);
        cache.SaveTicket("K", Row("A-1", "T1", "edited locally")); // INSERT OR REPLACE on tickets_v2

        CHECK(cache.GetTicketSyncMeta("K").empty()); // SaveTicket rewrote the row without a version: meta dropped
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T2")}, {Meta("T2", {"summary", "updated"})});
        CHECK(cache.GetTicketSyncMeta("K").count("A-1") == 1u);
    }

    TEST_CASE("SaveTicketKeepingSyncMeta rewrites the row and keeps its meta") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T1")}, {Meta("T1", {"summary", "updated"}, 777)});
        cache.SaveTicketKeepingSyncMeta("K", Row("A-1", "T1", "edited locally"));

        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.fieldValues["summary"] == "edited locally");
        const auto meta = cache.GetTicketSyncMeta("K");
        REQUIRE(meta.count("A-1") == 1u);
        CHECK(meta.at("A-1").RemoteUpdated == "T1");
        CHECK(meta.at("A-1").SyncedAtEpochSec == 777);
    }

    TEST_CASE("SaveTicketKeepingSyncMeta keeps the columns only another pane fetched (#3069)") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        CachedTicket wide = Row("A-1", "T1");
        wide.fieldValues["priority"] = "High";
        wide.fieldValues["comment"] = "old text";
        wide.fieldRichValues["description"] = "<p>d</p>";
        wide.fieldRichValues[kCommentThreadRichKey] = "[old thread]";
        cache.SaveTicketsWithSyncMeta("K", {wide}, {Meta("T1", {"comment", "priority", "summary", "updated"})});

        cache.SaveTicketKeepingSyncMeta("K", Row("A-1", "T1", "edited locally"));
        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.GetFieldValue("summary") == "edited locally");
        CHECK(got.GetFieldValue("priority") == "High");
        CHECK(got.fieldRichValues.count("description") == 1u);
        CHECK(got.fieldRichValues.count(kCommentThreadRichKey) == 1u); // this save said nothing about comments
        CHECK(cache.GetTicketSyncMeta("K").count("A-1") == 1u);

        CachedTicket noComments = Row("A-1", "T1", "edited locally");
        noComments.fieldValues["comment"] = "";
        cache.SaveTicketKeepingSyncMeta("K", noComments);
        CachedTicket after;
        REQUIRE(cache.TryGetTicket("K", "A-1", after));
        CHECK(after.fieldRichValues.count(kCommentThreadRichKey) == 0u); // removed on purpose: the merge keeps it gone
        CHECK(after.fieldRichValues.count("description") == 1u);
        CHECK(after.GetFieldValue("priority") == "High");
    }

    TEST_CASE("SaveTicketKeepingSyncMeta does not bring back the document of a field the edit cleared") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        CachedTicket wide = Row("A-1", "T1");
        wide.fieldValues["description"] = "text";
        wide.fieldRichValues["description"] = "<p>text</p>";
        wide.fieldValues["environment"] = "lab";
        wide.fieldRichValues["environment"] = "<p>lab</p>";
        cache.SaveTicketsWithSyncMeta("K", {wide}, {Meta("T1", {"description", "environment", "summary", "updated"})});

        CachedTicket cleared = Row("A-1", "T1");
        cleared.fieldValues["description"] = ""; // the pane shows this field and not `environment`
        cache.SaveTicketKeepingSyncMeta("K", cleared);
        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.GetFieldValue("description").empty());
        CHECK(got.fieldRichValues.count("description") == 0u);
        CHECK(got.GetFieldValue("environment") == "lab");
        CHECK(got.fieldRichValues.count("environment") == 1u);
    }

    TEST_CASE("SaveTicketKeepingSyncMeta drops meta that names another version than the saved row (#3069)") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string older = "2026-05-01T10:00:00.000+0000";
        const std::string newer = "2026-05-02T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", newer, "new")}, {Meta(newer, {"summary", "updated"})});
        cache.SaveTicketKeepingSyncMeta("K", Row("A-1", older, "edited copy"));
        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.GetFieldValue("summary") == "edited copy");
        CHECK(cache.GetTicketSyncMeta("K").empty()); // refetched by the next delta sync
    }

    TEST_CASE("SaveTicketKeepingSyncMeta drops the meta of another version than the row's own") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        // A sync stored T2 after the edited copy was read at T1.
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T2"), Row("A-2", "T2")},
                                      {Meta("T2", {"summary", "updated"}), Meta("T2", {"summary", "updated"})});
        cache.SaveTicketKeepingSyncMeta("K", Row("A-1", "T1", "edited locally"));

        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.fieldValues["summary"] == "edited locally");
        const auto meta = cache.GetTicketSyncMeta("K");
        CHECK(meta.count("A-1") == 0u); // so the next delta sync fetches T2 again
        CHECK(meta.count("A-2") == 1u);

        // A row without a user edit leaves the other version alone.
        cache.SaveTicketKeepingSyncMeta("K", Row("A-2", "T1", "older, with comments"), /*keepOtherVersion=*/true);
        REQUIRE(cache.TryGetTicket("K", "A-2", got));
        CHECK(got.fieldValues["summary"] != "older, with comments");
        CHECK(cache.GetTicketSyncMeta("K").at("A-2").RemoteUpdated == "T2");
    }

    TEST_CASE("an edit stored again after a sync wrote its row keeps the edit and the columns the sync fetched") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        CachedTicket fetched = Row("A-1", "T1", "before the edit");
        fetched.fieldValues["priority"] = "High"; // a column the editing pane does not show
        cache.SaveTicketsWithSyncMeta("K", {fetched}, {Meta("T1", {"priority", "summary", "updated"})});

        cache.SaveTicketKeepingSyncMeta("K", Row("A-1", "T1", "edited"), /*keepOtherVersion=*/false);
        CachedTicket got;
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.GetFieldValue("summary") == "edited");
        CHECK(got.GetFieldValue("priority") == "High");

        // An enrichment (no user edit) of the same version is stored too, and drops nobody's column either.
        CachedTicket enriched = Row("A-1", "T1", "edited");
        enriched.fieldValues["comment"] = "loaded";
        cache.SaveTicketKeepingSyncMeta("K", enriched, /*keepOtherVersion=*/true);
        REQUIRE(cache.TryGetTicket("K", "A-1", got));
        CHECK(got.GetFieldValue("comment") == "loaded");
        CHECK(got.GetFieldValue("priority") == "High");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").RemoteUpdated == "T1");
    }

    TEST_CASE("DeleteTicket and DeleteTickets remove the meta with the row") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T1"), Row("A-2", "T1"), Row("A-3", "T1")},
                                      {Meta("T1", {"summary"}), Meta("T1", {"summary"}), Meta("T1", {"summary"})});
        cache.DeleteTicket("K", "A-1");
        cache.DeleteTickets("K", {"A-2"});
        const auto meta = cache.GetTicketSyncMeta("K");
        CHECK(meta.size() == 1u);
        CHECK(meta.count("A-3") == 1u);
        CHECK(cache.GetAllTicketIds("K").size() == 1u);
    }

    TEST_CASE("a save without a stamp stores no meta and clears an old one") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "T1")}, {Meta("T1", {"summary"})});
        REQUIRE(cache.GetTicketSyncMeta("K").size() == 1u);
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "")}, {TicketSyncMeta()});
        CHECK(cache.GetTicketSyncMeta("K").empty());
    }

    TEST_CASE("the one-time site re-key carries the meta to the new key") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicketsWithSyncMeta("Jira", {Row("A-1", "T1")}, {Meta("T1", {"summary"})});
        cache.RunOneTimeCacheIdentityRekey({{"Jira", "Jira@acme#abc"}});
        CHECK(cache.GetTicketSyncMeta("Jira").empty());
        CHECK(cache.GetTicketSyncMeta("Jira@acme#abc").count("A-1") == 1u);
    }

    TEST_CASE("GetTicketsByIds returns only the rows that exist") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTickets("K", {Row("A-1", "T1"), Row("A-2", "T1")});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-2", "A-9", "A-1"});
        CHECK(rows.size() == 2u);
    }

    // SaveTicketsWithSyncMeta's version guard (docs/plans/active/delta-sync.md § Review follow-up decisions): a late
    // or reordered save must never roll a stored row back to an older tracker version.
    TEST_CASE("an older row does not overwrite a newer stored one") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string newer = "2026-05-02T10:00:00.000+0000";
        const std::string older = "2026-05-01T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", newer, "new")}, {Meta(newer, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", older, "old")}, {Meta(older, {"summary", "updated"}, 999)});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "new");
        CHECK(rows[0].GetFieldValue("updated") == newer);
        const auto meta = cache.GetTicketSyncMeta("K");
        CHECK(meta.at("A-1").RemoteUpdated == newer);
        CHECK(meta.at("A-1").SyncedAtEpochSec == 100); // the skipped save left the stored meta alone
    }

    TEST_CASE("an older row in a batch is skipped without dropping the rest of the batch") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string newer = "2026-05-02T10:00:00.000+0000";
        const std::string older = "2026-05-01T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", newer, "new")}, {Meta(newer, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", older, "old"), Row("A-2", older, "fresh")},
                                      {Meta(older, {"summary", "updated"}), Meta(older, {"summary", "updated"})});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1", "A-2"});
        REQUIRE(rows.size() == 2u);
        for (const CachedTicket& r : rows) {
            CHECK(r.GetFieldValue("summary") == (r.id == "A-1" ? "new" : "fresh"));
        }
    }

    TEST_CASE("a row at the same version still merges with the stored one") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string v = "2026-05-02T10:00:00.000+0000";
        CachedTicket first = Row("A-1", v, "s1");
        first.fieldValues["status"] = "Open";
        cache.SaveTicketsWithSyncMeta("K", {first}, {Meta(v, {"status", "summary", "updated"})});
        CachedTicket second = Row("A-1", v, "s2");
        second.fieldValues["priority"] = "High";
        cache.SaveTicketsWithSyncMeta("K", {second}, {Meta(v, {"priority", "summary", "updated"})});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "s2");  // incoming wins where it has a value
        CHECK(rows[0].GetFieldValue("status") == "Open"); // the other fetch's column survives
        CHECK(rows[0].GetFieldValue("priority") == "High");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").Fields ==
              std::vector<std::string>{"priority", "status", "summary", "updated"});
    }

    TEST_CASE("a newer row overwrites the stored one") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string older = "2026-05-01T10:00:00.000+0000";
        const std::string newer = "2026-05-02T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", older, "old")}, {Meta(older, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", newer, "new")}, {Meta(newer, {"summary", "updated"})});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "new");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").RemoteUpdated == newer);
    }

    // Wedge repair (docs/plans/active/delta-sync.md § Review follow-up decisions): a stored stamp ahead of the
    // tracker's later real stamps must not block every refetch of the row forever.
    TEST_CASE("a Full sync (overwriteOlder) replaces a row whose stored stamp is later") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string ahead = "2026-05-02T10:00:00.000+0000";
        const std::string real = "2026-05-01T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", ahead, "wedged")}, {Meta(ahead, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", real, "repaired")}, {Meta(real, {"summary", "updated"}, 555)},
                                      /*overwriteOlder=*/true);
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "repaired");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").RemoteUpdated == real);
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").SyncedAtEpochSec == 555);
    }

    TEST_CASE("a Delta save (the default) still refuses an older row") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string ahead = "2026-05-02T10:00:00.000+0000";
        const std::string real = "2026-05-01T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", ahead, "kept")}, {Meta(ahead, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", real, "refused")}, {Meta(real, {"summary", "updated"})},
                                      /*overwriteOlder=*/false);
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "kept");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").RemoteUpdated == ahead);
    }

    TEST_CASE("a stored stamp far in the future does not block a write") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string future = "2999-01-01T00:00:00.000+0000";
        const std::string real = "2026-05-01T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", future, "wedged")}, {Meta(future, {"summary", "updated"})});
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", real, "real")}, {Meta(real, {"summary", "updated"})});
        const std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "real");
        CHECK(cache.GetTicketSyncMeta("K").at("A-1").RemoteUpdated == real);
    }

    TEST_CASE("an unknown or unparsable stamp still writes, so no data is dropped") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::string stored = "2026-05-02T10:00:00.000+0000";
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", stored, "stored")}, {Meta(stored, {"summary", "updated"})});
        // Incoming stamp unparsable: the order is unknown, so the incoming row wins.
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "garbage", "incoming")}, {Meta("garbage", {"summary"})});
        std::vector<CachedTicket> rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "incoming");
        // Stored stamp unparsable: same.
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", stored, "again")}, {Meta(stored, {"summary"})});
        rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "again");
        // Incoming with no stamp at all: written, meta dropped.
        cache.SaveTicketsWithSyncMeta("K", {Row("A-1", "", "nostamp")}, {TicketSyncMeta()});
        rows = cache.GetTicketsByIds("K", {"A-1"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "nostamp");
        CHECK(cache.GetTicketSyncMeta("K").empty());
    }
}

// GetTicketsByIds reads whole chunks with IN-list statements (docs/plans/cache-hardening.md RP-1). The cases
// pin its contract at the chunk boundaries: distinct ids in first-occurrence order, missing ids skipped, field values
// and rich values as TryGetTicket reads them, and no row from another backend.
namespace {

std::string IdOf(std::size_t i) { return "ID-" + std::to_string(i); }

CachedTicket RichRow(const std::string& id) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = "sum " + id;
    t.fieldValues["status"] = "Open";
    t.fieldRichValues["description"] = "<p>" + id + "</p>";
    return t;
}

} // namespace

TEST_SUITE("LocalCacheGetTicketsByIds") {

    TEST_CASE("chunk boundaries: 0, 1, 149, 150, 151 and 301 ids read every stored row in the caller's order") {
        SqliteMemFixture fx;
        std::vector<CachedTicket> stored;
        for (std::size_t i = 0; i < 301; ++i) {
            stored.push_back(RichRow(IdOf(i)));
        }
        fx.Ref().SaveTickets("K", stored);
        for (const std::size_t n :
             {std::size_t(0), std::size_t(1), std::size_t(149), std::size_t(150), std::size_t(151), std::size_t(301)}) {
            CAPTURE(n);
            std::vector<std::string> ids;
            // Newest-first order so a result sorted by id could not pass for the caller's order.
            for (std::size_t i = 0; i < n; ++i) {
                ids.push_back(IdOf(n - 1 - i));
            }
            const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", ids);
            REQUIRE(rows.size() == n);
            for (std::size_t i = 0; i < n; ++i) {
                CHECK(rows[i].id == ids[i]);
                CHECK(rows[i].GetFieldValue("summary") == "sum " + ids[i]);
                CHECK(rows[i].fieldRichValues.at("description") == "<p>" + ids[i] + "</p>");
            }
        }
    }

    TEST_CASE("repeated ids come back once, in the order of their first occurrence") {
        SqliteMemFixture fx;
        fx.Ref().SaveTickets("K", {RichRow("A"), RichRow("B"), RichRow("C")});
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", {"B", "A", "B", "C", "A", "B"});
        REQUIRE(rows.size() == 3u);
        CHECK(rows[0].id == "B");
        CHECK(rows[1].id == "A");
        CHECK(rows[2].id == "C");
        // A repeat that straddles a chunk boundary is still read once.
        std::vector<std::string> ids;
        for (std::size_t i = 0; i < 160; ++i) {
            ids.push_back(i % 2 == 0 ? "A" : "B");
        }
        CHECK(fx.Ref().GetTicketsByIds("K", ids).size() == 2u);
    }

    TEST_CASE("missing ids are skipped, also inside a full chunk") {
        SqliteMemFixture fx;
        fx.Ref().SaveTickets("K", {RichRow("A"), RichRow("C")});
        std::vector<std::string> ids;
        for (std::size_t i = 0; i < 200; ++i) {
            ids.push_back(i == 7 ? "A" : (i == 150 ? "C" : "MISSING-" + std::to_string(i)));
        }
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", ids);
        REQUIRE(rows.size() == 2u);
        CHECK(rows[0].id == "A");
        CHECK(rows[1].id == "C");
        CHECK(fx.Ref().GetTicketsByIds("K", {"nope"}).empty());
    }

    TEST_CASE("a ticket with no field rows reads as an empty ticket, not as missing") {
        SqliteMemFixture fx;
        CachedTicket bare;
        bare.id = "BARE";
        fx.Ref().SaveTicket("K", bare);
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", {"BARE"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].fieldValues.empty());
        CHECK(rows[0].fieldRichValues.empty());
    }

    TEST_CASE("a NULL stored field value reads as the empty string, as TryGetTicket reads it") {
        SqliteMemFixture fx;
        fx.Ref().SaveTickets("K", {RichRow("A")});
        LocalCacheManagerTestAccess::WithGuard(fx.Ref(), [&](const LocalCacheManager::ConnGuard& guard) {
            SQLite::Database& db = LocalCacheManagerTestAccess::Conn(fx.Ref(), guard);
            db.exec("UPDATE ticket_field_values_v2 SET field_value = NULL WHERE field_key = 'status'");
            db.exec("UPDATE ticket_field_rich_values_v2 SET field_value = NULL");
        });
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", {"A"});
        REQUIRE(rows.size() == 1u);
        CachedTicket single;
        REQUIRE(fx.Ref().TryGetTicket("K", "A", single));
        CHECK(rows[0].fieldValues == single.fieldValues);
        CHECK(rows[0].fieldRichValues == single.fieldRichValues);
        CHECK(rows[0].fieldValues.at("status").empty());
        CHECK(rows[0].fieldRichValues.at("description").empty());
    }

    TEST_CASE("another backend's rows never leak in, even for the same id") {
        SqliteMemFixture fx;
        CachedTicket other = RichRow("A");
        other.fieldValues["summary"] = "from other backend";
        fx.Ref().SaveTickets("K", {RichRow("A")});
        fx.Ref().SaveTickets("OTHER", {other, RichRow("ONLY-OTHER")});
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", {"A", "ONLY-OTHER"});
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].GetFieldValue("summary") == "sum A");
        CHECK(rows[0].fieldValues.size() == 2u);
    }

    TEST_CASE("every row equals what TryGetTicket returns for the same id") {
        SqliteMemFixture fx;
        std::vector<CachedTicket> stored;
        std::vector<std::string> ids;
        for (std::size_t i = 0; i < 170; ++i) {
            CachedTicket t = RichRow(IdOf(i));
            t.fieldValues["n"] = std::to_string(i);
            stored.push_back(t);
            ids.push_back(t.id);
        }
        fx.Ref().SaveTickets("K", stored);
        const std::vector<CachedTicket> rows = fx.Ref().GetTicketsByIds("K", ids);
        REQUIRE(rows.size() == ids.size());
        for (const CachedTicket& row : rows) {
            CachedTicket single;
            REQUIRE(fx.Ref().TryGetTicket("K", row.id, single));
            CHECK(row.fieldValues == single.fieldValues);
            CHECK(row.fieldRichValues == single.fieldRichValues);
        }
    }

    TEST_CASE("DeleteTickets removes a set larger than one transaction, with its meta, and only that set") {
        SqliteMemFixture fx;
        std::vector<CachedTicket> stored;
        std::vector<TicketSyncMeta> metas;
        std::vector<std::string> stale;
        for (std::size_t i = 0; i < 1201; ++i) {
            stored.push_back(RichRow(IdOf(i)));
            metas.push_back(Meta("T", {"summary"}));
            if (i % 2 == 0) {
                stale.push_back(IdOf(i)); // 601 ids: two transactions
            }
        }
        fx.Ref().SaveTicketsWithSyncMeta("K", stored, metas);
        fx.Ref().SaveTickets("OTHER", {RichRow(IdOf(0))});
        fx.Ref().DeleteTickets("K", stale);
        const std::vector<std::string> left = fx.Ref().GetAllTicketIds("K");
        CHECK(left.size() == 600u);
        CHECK(fx.Ref().GetTicketSyncMeta("K").size() == 600u);
        CHECK(fx.Ref().GetTicketsByIds("K", {IdOf(0), IdOf(2), IdOf(1)}).size() == 1u); // only the odd one is left
        CHECK(fx.Ref().GetTicketsByIds("OTHER", {IdOf(0)}).size() == 1u);               // another backend is untouched
    }
}
