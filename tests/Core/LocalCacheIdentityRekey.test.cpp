// LocalCacheManager::RunOneTimeCacheIdentityRekey (#2268) — the one-time move from the legacy tracker-kind
// cache keys to the site-and-account keys: tickets, saved lookups and every offline queue follow; queued
// writes keep their ids and payloads; a second run is a no-op.

#include "../support/SqliteMemFixture.h"

#include "LocalCacheManager.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using smatchet_tests::SqliteMemFixture;

namespace {

const char* const kLegacy = "Jira";
const char* const kSite = "Jira@acme.atlassian.net#08168cd80dfd";
const char* const kOtherLegacy = "Plane";
const char* const kKind = "users";

CachedTicket Ticket(const std::string& id, const std::string& summary) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    return t;
}

std::vector<std::pair<std::string, std::string>> JiraToSite() {
    return std::vector<std::pair<std::string, std::string>>{{kLegacy, kSite}};
}

} // namespace

TEST_SUITE("LocalCacheIdentityRekey") {

    TEST_CASE("tickets, lookups and every queue move from the legacy key to the site key") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicket(kLegacy, Ticket("OFF-1", "legacy summary"));
        REQUIRE(cache.UpsertLookup(kLegacy, kKind, "all", "[]"));
        const std::int64_t editId = cache.EnqueuePendingFieldEdit(kLegacy, "OFF-1", "summary", R"({"summary":"x"})");
        const std::int64_t createId = cache.EnqueuePendingCreate(kLegacy, R"({"fields":{}})");
        const std::int64_t actionId =
            cache.EnqueuePendingAction(kLegacy, "comment_add", "OFF-1", R"({"body":"hi","created":1})", "pending");
        REQUIRE(editId > 0);
        REQUIRE(createId > 0);
        REQUIRE(actionId > 0);
        // A row under another tracker's legacy key that has no pair stays where it is.
        cache.SaveTicket(kOtherLegacy, Ticket("PL-1", "plane"));

        CHECK(cache.RunOneTimeCacheIdentityRekey(JiraToSite()) >= 6);

        CHECK(cache.GetAllTickets(kLegacy).empty());
        const std::vector<CachedTicket> moved = cache.GetAllTickets(kSite);
        REQUIRE(moved.size() == 1);
        CHECK(moved[0].id == "OFF-1");
        CHECK(moved[0].GetFieldValue("summary") == "legacy summary");
        LookupCacheRow row;
        CHECK(cache.TryGetLookup(kSite, kKind, "all", row));
        CHECK_FALSE(cache.TryGetLookup(kLegacy, kKind, "all", row));

        const std::vector<PendingFieldEditRecord> edits = cache.LoadPendingFieldEdits();
        REQUIRE(edits.size() == 1);
        CHECK(edits[0].Id == editId);
        CHECK(edits[0].BackendKey == kSite);
        CHECK(edits[0].FieldsPayloadJson == R"({"summary":"x"})");
        const std::vector<PendingCreate> creates = cache.LoadPendingCreates();
        REQUIRE(creates.size() == 1);
        CHECK(creates[0].Id == createId);
        CHECK(creates[0].BackendKey == kSite);
        const std::vector<PendingActionRecord> actions = cache.LoadPendingActions();
        REQUIRE(actions.size() == 1);
        CHECK(actions[0].Id == actionId);
        CHECK(actions[0].BackendKey == kSite);
        CHECK(actions[0].PayloadJson == R"({"body":"hi","created":1})");

        CHECK(cache.GetAllTickets(kOtherLegacy).size() == 1);
    }

    TEST_CASE("dead-letter rows move too, so a restore re-queues under the site key") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const std::int64_t createId = cache.EnqueuePendingCreate(kLegacy, R"({"fields":{}})");
        cache.ArchivePendingCreate(createId, "replay_rejected", "HTTP 400");
        REQUIRE(cache.LoadDeadPendingCreates().size() == 1);

        cache.RunOneTimeCacheIdentityRekey(JiraToSite());

        const std::vector<DeadPendingCreate> dead = cache.LoadDeadPendingCreates();
        REQUIRE(dead.size() == 1);
        CHECK(dead[0].BackendKey == kSite);
    }

    TEST_CASE("a collision keeps the row already under the site key and drops the legacy copy") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicket(kLegacy, Ticket("OFF-1", "legacy"));
        cache.SaveTicket(kSite, Ticket("OFF-1", "site"));

        cache.RunOneTimeCacheIdentityRekey(JiraToSite());

        CHECK(cache.GetAllTickets(kLegacy).empty());
        const std::vector<CachedTicket> site = cache.GetAllTickets(kSite);
        REQUIRE(site.size() == 1);
        CHECK(site[0].GetFieldValue("summary") == "site");
    }

    TEST_CASE("the move runs once per database file") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.RunOneTimeCacheIdentityRekey(JiraToSite());
        // Rows written under the legacy key after the move (none should be) are left alone.
        cache.SaveTicket(kLegacy, Ticket("OFF-2", "late"));
        CHECK(cache.RunOneTimeCacheIdentityRekey(JiraToSite()) == 0);
        CHECK(cache.GetAllTickets(kLegacy).size() == 1);
    }

    TEST_CASE("what an older version queues in the same file afterwards moves too, and nothing else does") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        // Queued for a tracker that had no site when the move ran. Whatever site it gets later is not known to be the
        // one this row was written for.
        REQUIRE(cache.EnqueuePendingCreate(kOtherLegacy, R"({"fields":{"n":0}})") > 0);
        cache.EnqueuePendingCreate(kLegacy, R"({"fields":{"n":1}})");
        CHECK(cache.RunOneTimeCacheIdentityRekey(JiraToSite()) == 1);

        const std::int64_t createId = cache.EnqueuePendingCreate(kLegacy, R"({"fields":{"n":2}})");
        const std::int64_t editId = cache.EnqueuePendingFieldEdit(kLegacy, "OFF-1", "summary", R"({"summary":"x"})");
        const std::int64_t failedId = cache.EnqueuePendingCreate(kLegacy, R"({"fields":{"n":3}})");
        cache.ArchivePendingCreate(failedId, "replay_rejected", "HTTP 400");
        cache.SaveTicket(kLegacy, Ticket("OFF-2", "late")); // cached data: the next sync fetches it

        std::vector<std::pair<std::string, std::string>> pairs = JiraToSite();
        pairs.emplace_back(kOtherLegacy, "Plane@app.plane.so#1");
        CHECK(cache.RunOneTimeCacheIdentityRekey(pairs) == 3);
        CHECK(cache.RunOneTimeCacheIdentityRekey(pairs) == 0);

        const std::vector<PendingCreate> creates = cache.LoadPendingCreates();
        REQUIRE(creates.size() == 3);
        CHECK(creates[0].BackendKey == kOtherLegacy);
        CHECK(creates[1].BackendKey == kSite);
        CHECK(creates[2].Id == createId);
        CHECK(creates[2].BackendKey == kSite);
        const std::vector<PendingFieldEditRecord> edits = cache.LoadPendingFieldEdits();
        REQUIRE(edits.size() == 1);
        CHECK(edits[0].Id == editId);
        CHECK(edits[0].BackendKey == kSite);
        const std::vector<DeadPendingCreate> dead = cache.LoadDeadPendingCreates();
        REQUIRE(dead.size() == 1);
        CHECK(dead[0].BackendKey == kSite);
        CHECK(cache.GetAllTickets(kLegacy).size() == 1);
    }

    TEST_CASE("a row that waited through a start without a site is not given the site of a later one") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.RunOneTimeCacheIdentityRekey(JiraToSite());
        REQUIRE(cache.EnqueuePendingCreate(kLegacy, R"({"fields":{"n":1}})") > 0);
        CHECK(cache.RunOneTimeCacheIdentityRekey(std::vector<std::pair<std::string, std::string>>()) == 0);
        const std::vector<std::pair<std::string, std::string>> other{{kLegacy, "Jira@other.atlassian.net#1"}};
        CHECK(cache.RunOneTimeCacheIdentityRekey(other) == 0);
        const std::vector<PendingCreate> creates = cache.LoadPendingCreates();
        REQUIRE(creates.size() == 1);
        CHECK(creates[0].BackendKey == kLegacy);
    }

    TEST_CASE("an empty list only sets the flag") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicket(kLegacy, Ticket("OFF-1", "legacy"));
        CHECK(cache.RunOneTimeCacheIdentityRekey(std::vector<std::pair<std::string, std::string>>()) == 0);
        CHECK(cache.RunOneTimeCacheIdentityRekey(JiraToSite()) == 0);
        CHECK(cache.GetAllTickets(kLegacy).size() == 1);
    }

    TEST_CASE("pairs that would empty or keep a namespace are skipped") {
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicket(kLegacy, Ticket("OFF-1", "legacy"));
        const std::vector<std::pair<std::string, std::string>> bad{{kLegacy, ""}, {"", kSite}, {kLegacy, kLegacy}};
        CHECK(cache.RunOneTimeCacheIdentityRekey(bad) == 0);
        CHECK(cache.GetAllTickets(kLegacy).size() == 1);
        CHECK(cache.GetAllTickets(kSite).empty());
    }

    TEST_CASE("a queued edit follows its issue to the workspace its address names, and nothing else does") {
        const std::string from = "Linear@api.linear.app/eng";
        const std::string to = from + "#aaaaaaaaaaaa";
        const std::string prefix = "https://linear.app/acme/";
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        const auto cached = [&cache](const std::string& key, const std::string& id, const std::string& url) {
            CachedTicket t = Ticket(id, "s");
            t.fieldValues["url"] = url;
            cache.SaveTicket(key, t);
        };
        const auto edit = [&cache](const std::string& key, const std::string& issue, bool hasBase,
                                   const std::string& richBase = std::string(),
                                   const std::string& account = "a1:acme:me") {
            return cache.EnqueuePendingFieldEdit(key, issue, "title", "{}", richBase, "", hasBase, account);
        };
        cached(from, "ENG-1", prefix + "issue/ENG-1/a");
        cached(from, "ENG-2", "https://linear.app/acme-two/issue/ENG-2/a");
        cached(from, "ENG-3", "https://linear.app/ACME/issue/ENG-3/a");
        cached("Linear@other/eng", "ENG-4", prefix + "issue/ENG-4/a");

        std::vector<std::int64_t> moved;
        moved.push_back(edit(from, "ENG-1", true)); // its base was empty, but it was recorded
        moved.push_back(edit(from, "ENG-1", false, "<p>base</p>"));
        const std::int64_t archived = edit(from, "ENG-1", true);
        cache.ArchivePendingFieldEdit(archived, "max_attempts", "boom");
        std::vector<std::int64_t> stay;
        stay.push_back(edit(from, "ENG-1", false));  // the send could not check for a conflict
        stay.push_back(edit(from, "ENG-2", true));   // another workspace whose name starts the same
        stay.push_back(edit(from, "ENG-3", true));   // not the same address
        stay.push_back(edit(from, "ENG-4", true));   // its ticket is under another key
        stay.push_back(edit(from, "ENG-5", true));   // no ticket
        CachedTicket quoting = Ticket("ENG-6", "s"); // its text names the workspace, its address another one
        quoting.fieldValues["url"] = "https://linear.app/other/issue/ENG-6/a";
        quoting.fieldValues["description"] = prefix + "issue/ENG-1/a";
        cache.SaveTicket(from, quoting);
        stay.push_back(edit(from, "ENG-6", true));
        // The address proves the workspace, not the writer.
        stay.push_back(edit(from, "ENG-1", true, "", "a1:acme:someone else"));
        stay.push_back(edit(from, "ENG-1", true, "", ""));
        moved.push_back(edit(from, "ENG-1", true, "", "my key"));
        const std::vector<std::string> marks = {"a1:acme:me", "my key"};
        // The same issue key in another namespace is another issue: only rows under `from` move.
        const std::int64_t elsewhere = edit("Linear@other/eng", "ENG-1", true);
        const std::int64_t comment = cache.EnqueuePendingAction(from, "comment_add", "ENG-1", "{}", "pending");
        const std::int64_t create = cache.EnqueuePendingCreate(from, "{}");

        // Nothing is proven by an address that names no whole workspace, or for the empty namespace.
        CHECK(cache.AdoptProvenFieldEdits(from, to, "", marks) == 0u);
        CHECK(cache.AdoptProvenFieldEdits(from, to, "/", marks) == 0u);
        CHECK(cache.AdoptProvenFieldEdits(from, to, "https://linear.app/acme", marks) == 0u);
        CHECK(cache.AdoptProvenFieldEdits(from, to, prefix, {}) == 0u);
        CHECK(cache.AdoptProvenFieldEdits("", to, prefix, marks) == 0u);
        CHECK(cache.AdoptProvenFieldEdits(from, "", prefix, marks) == 0u);

        CHECK(cache.AdoptProvenFieldEdits(from, to, prefix, marks) == 4u);
        CHECK(cache.AdoptProvenFieldEdits(from, to, prefix, marks) == 0u); // the second run finds nothing to do

        const std::vector<PendingFieldEditRecord> rows = cache.LoadPendingFieldEdits();
        REQUIRE(rows.size() == moved.size() + stay.size() + 1u);
        for (const PendingFieldEditRecord& row : rows) {
            CAPTURE(row.IssueKey);
            if (row.Id == elsewhere) {
                CHECK(row.BackendKey == "Linear@other/eng");
                continue;
            }
            const bool expected = std::find(moved.begin(), moved.end(), row.Id) != moved.end();
            CHECK(row.BackendKey == (expected ? to : from));
        }
        const std::vector<DeadPendingFieldEdit> dead = cache.LoadDeadPendingFieldEdits();
        REQUIRE(dead.size() == 1u);
        CHECK(dead[0].BackendKey == to);
        REQUIRE(cache.LoadPendingActions().size() == 1u);
        CHECK(cache.LoadPendingActions()[0].Id == comment);
        CHECK(cache.LoadPendingActions()[0].BackendKey == from);
        REQUIRE(cache.LoadPendingCreates().size() == 1u);
        CHECK(cache.LoadPendingCreates()[0].Id == create);
        CHECK(cache.LoadPendingCreates()[0].BackendKey == from);
        CHECK(cache.GetAllTickets(from).size() == 4u); // the tickets stay as the proof
    }

    TEST_CASE("queued writes of one key move whole, live and archived; tickets stay") {
        const std::string from = "Linear@api.linear.app/eng#kbbbbbbbbbbbb";
        const std::string to = "Linear@api.linear.app/eng#aaaaaaaaaaaa";
        SqliteMemFixture fx;
        LocalCacheManager& cache = fx.Ref();
        cache.SaveTicket(from, Ticket("ENG-1", "s"));
        for (int i = 0; i < 2; ++i) { // the first round is archived
            const std::int64_t edit = cache.EnqueuePendingFieldEdit(from, "ENG-1", "title", "{}");
            const std::int64_t action = cache.EnqueuePendingAction(from, "comment_add", "ENG-1", "{}", "pending");
            const std::int64_t create = cache.EnqueuePendingCreate(from, "{}");
            if (i == 0) {
                cache.ArchivePendingFieldEdit(edit, "max_attempts", "boom");
                cache.ArchivePendingAction(action, "max_attempts", "boom");
                cache.ArchivePendingCreate(create, "max_attempts", "boom");
            }
        }
        (void)cache.EnqueuePendingCreate("Linear@api.linear.app/ops", "{}");

        std::vector<smatchet::LeftViewRecord> left(1);
        left[0].backendKey = from;
        left[0].issueKey = "ENG-9";
        REQUIRE(cache.CommitLeftViewDepartures(left, 10, from, "view", "[]", 1));

        CHECK(cache.MoveQueuedRows("", to) == 0u);
        CHECK(cache.MoveQueuedRows(from, "") == 0u);
        CHECK(cache.MoveQueuedRows(from, from) == 0u);
        CHECK(cache.MoveQueuedRows(from, to) == 7u);
        CHECK(cache.MoveQueuedRows(from, to) == 0u);

        CHECK(cache.LoadPendingFieldEdits()[0].BackendKey == to);
        CHECK(cache.LoadPendingActions()[0].BackendKey == to);
        CHECK(cache.LoadPendingCreates()[0].BackendKey == to);
        CHECK(cache.LoadPendingCreates()[1].BackendKey == "Linear@api.linear.app/ops");
        CHECK(cache.LoadDeadPendingFieldEdits()[0].BackendKey == to);
        CHECK(cache.LoadDeadPendingActions()[0].Row.BackendKey == to);
        CHECK(cache.LoadDeadPendingCreates()[0].BackendKey == to);
        REQUIRE(cache.LoadLeftViewRows(10).size() == 1u);
        CHECK(cache.LoadLeftViewRows(10)[0].backendKey == to);
        CHECK(cache.GetAllTickets(from).size() == 1u);
    }
}
