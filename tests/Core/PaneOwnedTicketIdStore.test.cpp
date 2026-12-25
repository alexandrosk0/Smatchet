// PaneOwnedTicketIdStore.test.cpp — the per-pane owned-ticket-id book-keeping behind
// AppController's multi-pane cache scoping (pane-stale-delete-collision F4), pinned at the
// header-only seam because the real AppController cannot be constructed in-process (cpr / SQLite /
// ImGui closure). Three regressions live here:
//
//   * #2049 — a pane that switched tracker kind filed its set under the OLD backend key, and
//             retirement erased the NEW one, leaving an orphan pinning tickets_v2 rows forever.
//   * #2050 — the admit path did a non-atomic read-modify-write, so a PublishOwnedTicketIds
//             landing mid-window was clobbered back to the pre-sync ids.
//   * #2063 — an empty recorded set meant BOTH "never synced" and "forgotten at retirement", and
//             only the first justifies the namespace-wide cold-start fallback; a revived pane
//             therefore re-leaked every sibling pane's rows into its grid.

#include "Sync/PaneOwnedTicketIdStore.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

using smatchet::PaneOwnedTicketIdStore;

namespace {

std::vector<std::string> Sorted(std::vector<std::string> ids) {
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool Contains(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

} // namespace

TEST_CASE("MakeKey joins backend key and pane id unambiguously") {
    CHECK(PaneOwnedTicketIdStore::MakeKey("jira", "pane-1") == std::string("jira\npane-1"));
    // Ordered by backend key first — what lets the retention sweep prefix-scan one namespace.
    CHECK(PaneOwnedTicketIdStore::MakeKey("github", "p") < PaneOwnedTicketIdStore::MakeKey("jira", "a"));
}

TEST_CASE("TryGet distinguishes never-recorded from recorded (issue #2063)") {
    PaneOwnedTicketIdStore store;
    std::vector<std::string> out;
    // Absent: the caller falls back to the whole namespace (the bootstrap cold-start seed).
    CHECK_FALSE(store.TryGet("jira", "pane-1", out));
    CHECK(out.empty());

    store.Set("jira", "pane-1", {"T-1", "T-2"});
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(Sorted(out) == std::vector<std::string>({"T-1", "T-2"}));

    // An empty pane id is never keyable — Set is a no-op and TryGet reports absent.
    store.Set("jira", "", {"T-9"});
    CHECK_FALSE(store.TryGet("jira", "", out));
}

TEST_CASE("Forget tombstones rather than erases, so a revived pane renders empty (issue #2063)") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "pane-1", {"T-1", "T-2"});
    store.Forget("pane-1");

    std::vector<std::string> out;
    // Still PRESENT (true) but empty: "this pane was retired", not "this pane never synced". The
    // refresh therefore filters to nothing instead of seeding from every sibling pane's rows.
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(out.empty());
    // And it pins nothing against a sibling's stale sweep.
    CHECK(store.CollectRetainedByOtherPanes("jira", "pane-2").empty());
}

TEST_CASE("Forget erases across EVERY backend key the pane ever published under (issue #2049)") {
    PaneOwnedTicketIdStore store;
    // The pane synced under Jira, then SwapBackendIfTrackerChanged re-stamped its key to GitHub
    // and it synced again. Two entries exist; retirement reads only the key live at that moment.
    store.Set("jira", "pane-1", {"JIRA-1"});
    store.Set("github", "pane-1", {"GH-1"});
    store.Set("jira", "pane-2", {"JIRA-SIBLING"});

    store.Forget("pane-1"); // keyed on the pane id alone

    // Pre-fix, the "jira" entry survived and pinned JIRA-1 against pane-2's sweep forever.
    CHECK(store.CollectRetainedByOtherPanes("jira", "pane-2").empty());
    CHECK(store.CollectRetainedByOtherPanes("github", "pane-2").empty());
    // The sibling's own set is untouched.
    CHECK(store.CollectRetainedByOtherPanes("jira", "pane-1") == std::vector<std::string>({"JIRA-SIBLING"}));
}

TEST_CASE("Forget matches the pane id exactly, never as a bare suffix") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "ab", {"T-AB"});
    store.Set("jira", "b", {"T-B"});

    store.Forget("b");

    std::vector<std::string> out;
    CHECK(store.TryGet("jira", "b", out));
    CHECK(out.empty());
    // "ab" ends in "b" but the '\n' separator does not line up — it must survive intact.
    CHECK(store.TryGet("jira", "ab", out));
    CHECK(out == std::vector<std::string>({"T-AB"}));
}

TEST_CASE("Add appends atomically, so a concurrent publish is extended not clobbered (issue #2050)") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "pane-1", {"OLD-1"});

    // Reproduce the racing window exactly: the refresh snapshots the set, a sync worker publishes
    // a fresh roster into the window, and only THEN is the admitted row recorded.
    std::vector<std::string> snapshotTakenEarly;
    CHECK(store.TryGet("jira", "pane-1", snapshotTakenEarly));
    store.Set("jira", "pane-1", {"SYNCED-1", "SYNCED-2"}); // the mid-window PublishOwnedTicketIds
    CHECK(store.Add("jira", "pane-1", "ADMITTED"));

    std::vector<std::string> out;
    CHECK(store.TryGet("jira", "pane-1", out));
    // Pre-fix this wrote back snapshotTakenEarly + ADMITTED, reverting the pane to its pre-sync
    // ids — the freshly-synced rows were then filtered out of the grid and unpinned.
    CHECK(Sorted(out) == std::vector<std::string>({"ADMITTED", "SYNCED-1", "SYNCED-2"}));
    CHECK_FALSE(Contains(out, "OLD-1"));
    CHECK(snapshotTakenEarly == std::vector<std::string>({"OLD-1"})); // the stale copy is never written back
}

TEST_CASE("Add is a no-op on an unrecorded pane and on an id already recorded") {
    PaneOwnedTicketIdStore store;
    std::vector<std::string> out;
    // A pane that has never synced has no set to admit into — creating one here would flip it out
    // of the cold-start fallback on the strength of a single edited row.
    CHECK_FALSE(store.Add("jira", "pane-1", "T-1"));
    CHECK_FALSE(store.TryGet("jira", "pane-1", out));

    store.Set("jira", "pane-1", {"T-1"});
    CHECK_FALSE(store.Add("jira", "pane-1", "T-1")); // already there — no duplicate
    CHECK_FALSE(store.Add("jira", "pane-1", ""));    // empty id is not an id
    CHECK_FALSE(store.Add("jira", "", "T-2"));       // unkeyable pane
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(out == std::vector<std::string>({"T-1"}));

    // A tombstoned (retired-and-revived) pane DOES have a set, so an admit lands in it.
    store.Forget("pane-1");
    CHECK(store.Add("jira", "pane-1", "T-2"));
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(out == std::vector<std::string>({"T-2"}));
}

TEST_CASE("Drop subtracts ids from one pane's set without disturbing the others") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "pane-1", {"T-1", "T-2", "T-3"});
    store.Set("jira", "pane-2", {"T-2"});

    store.Drop("jira", "pane-1", {"T-2", "MISSING"});

    std::vector<std::string> out;
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(out == std::vector<std::string>({"T-1", "T-3"}));
    CHECK(store.TryGet("jira", "pane-2", out));
    CHECK(out == std::vector<std::string>({"T-2"})); // a sibling still retains it
    store.Drop("jira", "pane-1", {});                // empty drop list is a no-op
    CHECK(store.TryGet("jira", "pane-1", out));
    CHECK(out == std::vector<std::string>({"T-1", "T-3"}));
}

TEST_CASE("CollectRetainedByOtherPanes unions siblings only, scoped to one cache namespace") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "pane-1", {"SELF-1"});
    store.Set("jira", "pane-2", {"SIB-1"});
    store.Set("jira", "pane-3", {"SIB-2"});
    store.Set("github", "pane-9", {"OTHER-NS"}); // a different backend-keyed namespace

    const std::vector<std::string> retained = Sorted(store.CollectRetainedByOtherPanes("jira", "pane-1"));
    CHECK(retained == std::vector<std::string>({"SIB-1", "SIB-2"}));
    CHECK_FALSE(Contains(retained, "SELF-1"));   // never self-retaining
    CHECK_FALSE(Contains(retained, "OTHER-NS")); // stale-deletion is scoped by backend key
}

TEST_CASE("TryGetForDisplay gives a retired pane its last ids until its next sync answers (#2980)") {
    smatchet::PaneOwnedTicketIdStore store;
    std::vector<std::string> ids;
    CHECK_FALSE(store.TryGetForDisplay("jira", "pane-1", ids)); // never recorded: a cold start
    store.Set("jira", "pane-1", {"A-1", "A-2"});
    store.Forget("pane-1");
    REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
    CHECK(Sorted(ids) == std::vector<std::string>({"A-1", "A-2"}));
    CHECK(store.CollectRetainedByOtherPanes("jira", "pane-2").empty()); // a retired pane pins nothing (#2049)

    SUBCASE("a row added before the sync joins them, and a dropped one leaves them") {
        REQUIRE(store.Add("jira", "pane-1", "A-3"));
        store.Drop("jira", "pane-1", {"A-1"});
        REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
        CHECK(Sorted(ids) == std::vector<std::string>({"A-2", "A-3"}));
        store.Forget("pane-1"); // hidden again before it synced
        REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
        CHECK(Sorted(ids) == std::vector<std::string>({"A-2", "A-3"}));
    }
    SUBCASE("a row it showed that is saved meanwhile keeps its place") {
        REQUIRE(store.Add("jira", "pane-1", "A-2"));
        REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
        REQUIRE(ids.size() >= 2u); // a cache read ignores the repeat
        CHECK(ids[0] == "A-1");
        CHECK(ids[1] == "A-2");
    }
    SUBCASE("a sync that answers with nothing leaves nothing") {
        store.Set("jira", "pane-1", {});
        REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
        CHECK(ids.empty());
    }
    SUBCASE("a new pane on the recycled id starts cold") {
        store.Erase("pane-1");
        CHECK_FALSE(store.TryGetForDisplay("jira", "pane-1", ids));
        store.Set("jira", "pane-1", {"N-1"});
        REQUIRE(store.TryGetForDisplay("jira", "pane-1", ids));
        CHECK(ids == std::vector<std::string>({"N-1"}));
    }
}

TEST_CASE("Erase removes the tombstone so a RECYCLED pane id starts cold (issue #2075 follow-up)") {
    // GenerateUniquePaneId hands back the lowest unused id, so closing pane-2 and clicking "+"
    // mints "pane-2" again. Retirement leaves a tombstone by design (#2063); without an erase on
    // creation the NEW pane inherits it, TryGet answers "recorded, empty", and the pane is denied
    // its cold-start seed — permanently, if no non-empty full sync ever completes (offline, or
    // tracker down, or the kick discarded by a backend swap).
    smatchet::PaneOwnedTicketIdStore store;
    store.Set("Jira", "pane-2", {"A", "B"});
    store.Forget("pane-2"); // retirement: tombstone, present-but-empty

    std::vector<std::string> ids;
    REQUIRE(store.TryGet("Jira", "pane-2", ids)); // tombstone is present...
    CHECK(ids.empty());                           // ...and empty

    store.Erase("pane-2"); // pane creation on the recycled id
    ids.assign(1, std::string("stale"));
    CHECK_FALSE(store.TryGet("Jira", "pane-2", ids)); // absent => cold start, seed allowed
}

TEST_CASE("Erase spans every backend key the pane used, and touches no other pane") {
    // Same cross-key reasoning as Forget (#2049): a pane that switched tracker kind filed sets
    // under more than one key, and leaving any of them behind reintroduces the shadowing.
    smatchet::PaneOwnedTicketIdStore store;
    store.Set("Jira", "pane-2", {"A"});
    store.Set("GitHub", "pane-2", {"B"});
    store.Set("Jira", "pane-3", {"C"});

    store.Erase("pane-2");

    std::vector<std::string> ids;
    CHECK_FALSE(store.TryGet("Jira", "pane-2", ids));
    CHECK_FALSE(store.TryGet("GitHub", "pane-2", ids));
    REQUIRE(store.TryGet("Jira", "pane-3", ids)); // sibling untouched
    CHECK(ids == std::vector<std::string>{"C"});
}

TEST_CASE("Erase matches the pane id exactly, never as a bare suffix") {
    smatchet::PaneOwnedTicketIdStore store;
    store.Set("Jira", "ab", {"A"});
    store.Erase("b");

    std::vector<std::string> ids;
    REQUIRE(store.TryGet("Jira", "ab", ids)); // "b" must not match "ab"
    CHECK(ids == std::vector<std::string>{"A"});
}

// cache-hardening RP-4: the restart restore seeds only what the pane does not hold yet, and the persist drain reads a
// pane's whole state across backend keys in one hold.
TEST_CASE("SeedIfAbsent takes a saved set only for a pane with no entry under that key") {
    PaneOwnedTicketIdStore store;
    CHECK(store.SeedIfAbsent("jira", "p1", {"A-1", "A-2"}));
    std::vector<std::string> got;
    REQUIRE(store.TryGet("jira", "p1", got));
    CHECK(Sorted(got) == std::vector<std::string>({"A-1", "A-2"}));

    // A set synced this session is newer than the saved one and wins.
    store.Set("jira", "p2", {"B-9"});
    CHECK_FALSE(store.SeedIfAbsent("jira", "p2", {"B-1"}));
    REQUIRE(store.TryGet("jira", "p2", got));
    CHECK(got == std::vector<std::string>({"B-9"}));

    // So does a retirement tombstone: a retired pane stays empty in-session.
    store.Set("jira", "p3", {"C-1"});
    store.Forget("p3");
    CHECK_FALSE(store.SeedIfAbsent("jira", "p3", {"C-1"}));
    REQUIRE(store.TryGet("jira", "p3", got));
    CHECK(got.empty());

    // Another backend key of the same pane is a separate entry; an empty pane id keys nothing.
    CHECK(store.SeedIfAbsent("github", "p2", {"G-1"}));
    CHECK_FALSE(store.SeedIfAbsent("jira", "", {"X-1"}));
}

TEST_CASE("SnapshotPane returns every backend key of one pane, tombstones included, and nothing of another") {
    PaneOwnedTicketIdStore store;
    store.Set("jira", "p1", {"A-1"});
    store.Set("github", "p1", {"G-1", "G-2"});
    store.Set("jira", "ap1", {"Z-1"}); // "p1" must not match "ap1"
    store.Set("jira", "p2", {"B-1"});

    std::map<std::string, std::vector<std::string>> snap = store.SnapshotPane("p1");
    REQUIRE(snap.size() == 2u);
    CHECK(snap["jira"] == std::vector<std::string>({"A-1"}));
    CHECK(snap["github"] == std::vector<std::string>({"G-1", "G-2"}));

    store.Forget("p1");
    snap = store.SnapshotPane("p1");
    REQUIRE(snap.size() == 2u);
    CHECK(snap["jira"].empty());
    CHECK(snap["github"].empty());

    store.Erase("p1");
    CHECK(store.SnapshotPane("p1").empty());
    CHECK(store.SnapshotPane("").empty());
    CHECK(store.SnapshotPane("ap1").size() == 1u);
}

TEST_CASE("Set and Forget hand over the non-empty set they empty, and only that; Drop never does") {
    PaneOwnedTicketIdStore store;
    std::vector<std::string> emptied;

    store.Set("jira", "p1", {"A-1", "A-2"}, &emptied);
    CHECK(emptied.empty()); // a non-empty Set empties nothing
    store.Set("jira", "p1", {}, &emptied);
    CHECK(emptied == std::vector<std::string>({"A-1", "A-2"}));
    std::vector<std::string> got;
    REQUIRE(store.TryGet("jira", "p1", got));
    CHECK(got.empty()); // still present: an emptied set is a recorded empty set
    emptied.clear();
    store.Set("jira", "p1", {}, &emptied);
    CHECK(emptied.empty()); // already empty: nothing to hand over

    store.Set("jira", "p2", {"B-1", "B-2", "B-3"});
    CHECK_FALSE(store.Drop("jira", "p2", {"B-2"})); // the set is not empty after it
    REQUIRE(store.TryGet("jira", "p2", got));
    CHECK(got == std::vector<std::string>({"B-1", "B-3"})); // order kept
    CHECK(store.Drop("jira", "p2", {"B-3", "B-1", "B-9"})); // the ids the pane must stop claiming: nothing to keep
    REQUIRE(store.TryGet("jira", "p2", got));
    CHECK(got.empty());                               // still present: emptied by the drop, not forgotten
    CHECK_FALSE(store.Drop("jira", "p2", {"B-1"}));   // already empty: this drop emptied nothing
    CHECK_FALSE(store.Drop("jira", "absent", {"X"})); // no entry at all

    store.Set("jira", "p3", {"C-1"});
    store.Set("github", "p3", {"G-1"});
    store.Set("linear", "p3", {});
    std::map<std::string, std::vector<std::string>> forgotten;
    store.Forget("p3", &forgotten);
    REQUIRE(forgotten.size() == 2u); // the empty set under "linear" is not handed over
    CHECK(forgotten["jira"] == std::vector<std::string>({"C-1"}));
    CHECK(forgotten["github"] == std::vector<std::string>({"G-1"}));
    REQUIRE(store.TryGet("jira", "p3", got));
    CHECK(got.empty()); // tombstone
}
