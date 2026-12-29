// ActiveRowMergePure / LocalRefreshGatePure - bucket-A coverage for the apply drain's roster merge (id -> index map
// kept for a whole sync session, version-move reports for cache-served rows) and the ordering gate that stops an
// older local-cache read from replacing a newer one (docs/plans/active/delta-sync.md).

#include <doctest/doctest.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "Sync/ActiveRowMergePure.h"
#include "Sync/LocalRefreshGatePure.h"

using namespace smatchet::sync;

namespace {

CachedTicket Row(const std::string& id, const std::string& updated, const std::string& summary = "s") {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    t.fieldValues["updated"] = updated;
    return t;
}

} // namespace

TEST_CASE("MergeRowsIntoActive: fresh rows replace or append, cache-served rows only when missing or different") {
    std::vector<CachedTicket> active = {Row("A-1", "2024-05-01T10:00:00.000+0000", "old")};
    ActiveRowIndex index;
    std::vector<std::string> moved;

    const bool changed = MergeRowsIntoActive(active, 0, index, {Row("A-1", "2024-05-01T10:00:00.000+0000", "new")},
                                             {Row("A-2", "T", "added"), Row("A-2", "T", "added")}, moved);

    CHECK(changed);
    REQUIRE(active.size() == 2); // the duplicate cache-served row is merged into the first, not appended twice
    CHECK(active[0].fieldValues.at("summary") == "new");
    CHECK(active[1].id == "A-2");

    std::vector<std::string> movedAgain;
    const bool again = MergeRowsIntoActive(active, 0, index, {}, {Row("A-2", "T", "added")}, movedAgain);
    CHECK_FALSE(again); // an identical cache-served row republishes nothing
}

TEST_CASE("MergeRowsIntoActive: a version move is reported for fresh rows AND for cache-served rows") {
    std::vector<CachedTicket> active = {Row("A-1", "2024-05-01T10:00:00.000+0000"),
                                        Row("A-2", "2024-05-01T10:00:00.000+0000"),
                                        Row("A-3", "2024-05-01T10:00:00.000+0000")};
    ActiveRowIndex index;
    std::vector<std::string> moved;

    MergeRowsIntoActive(active, 0, index, {Row("A-1", "2024-05-01T11:00:00.000+0000")},
                        {Row("A-2", "2024-05-01T11:00:00.000+0000"),  // another process already cached the newer copy
                         Row("A-3", "2024-05-01T12:00:00.000+0200")}, // the same instant as held: not a move (and
                        moved);                                       // the text differs, so the row is replaced)

    CHECK(moved == std::vector<std::string>{"A-1", "A-2"});
}

TEST_CASE("MergeRowsIntoActive: a cache-served row provably older than the resident copy never replaces it") {
    std::vector<CachedTicket> active = {Row("A-1", "2024-05-01T12:00:00.000+0000", "resident, newer")};
    ActiveRowIndex index;
    std::vector<std::string> moved;

    const bool changed =
        MergeRowsIntoActive(active, 0, index, {}, {Row("A-1", "2024-05-01T10:00:00.000+0000", "cached, older")}, moved);

    CHECK_FALSE(changed);
    CHECK(active[0].fieldValues.at("summary") == "resident, newer");
    CHECK(moved.empty());
}

TEST_CASE("RowVersionMoved needs two known stamps naming different instants") {
    CHECK_FALSE(RowVersionMoved(Row("A-1", ""), Row("A-1", "T2")));
    CHECK_FALSE(RowVersionMoved(Row("A-1", "T1"), Row("A-1", "")));
    CHECK_FALSE(RowVersionMoved(Row("A-1", "2024-05-01T10:00:00Z"), Row("A-1", "2024-05-01T10:00:00.000+0000")));
    CHECK(RowVersionMoved(Row("A-1", "2024-05-01T10:00:00Z"), Row("A-1", "2024-05-01T10:00:01Z")));
}

TEST_CASE("ActiveRowIndex is built once while the roster stays as the merge left it") {
    std::vector<CachedTicket> active;
    ActiveRowIndex index;
    std::vector<std::string> moved;
    std::uint64_t revision = 0;

    for (int frame = 0; frame < 5; ++frame) {
        std::vector<CachedTicket> rows;
        for (int i = 0; i < 20; ++i) {
            rows.push_back(Row("K-" + std::to_string(frame * 20 + i), "T"));
        }
        MergeRowsIntoActive(active, revision, index, rows, {}, moved);
        ++revision;                // the caller bumps the revision for a change ...
        index.Revision = revision; // ... and records the value its own bump produced
    }

    CHECK(active.size() == 100);
    CHECK(index.Builds == 1);
}

TEST_CASE("ActiveRowIndex rebuilds when the roster changed behind it, and a stale hit never misplaces a row") {
    std::vector<CachedTicket> active = {Row("A-1", "T"), Row("A-2", "T"), Row("A-3", "T")};
    ActiveRowIndex index;
    std::vector<std::string> moved;
    MergeRowsIntoActive(active, 5, index, {}, {Row("A-1", "T")}, moved);
    REQUIRE(index.Builds == 1);

    // Another path replaced the roster wholesale (same size, other order) and bumped the revision.
    active = {Row("A-3", "T"), Row("A-1", "T"), Row("A-9", "T")};
    MergeRowsIntoActive(active, 6, index, {Row("A-9", "T", "fresh")}, {}, moved);
    CHECK(index.Builds == 2);
    CHECK(active.size() == 3); // A-9 replaced in place, not appended
    CHECK(active[2].fieldValues.at("summary") == "fresh");

    // A change the revision did not announce (same revision, same size, other ids): the hit is verified.
    active = {Row("B-1", "T"), Row("B-2", "T"), Row("B-3", "T")};
    index.Revision = 6;
    index.Rows = 3;
    MergeRowsIntoActive(active, 6, index, {Row("A-3", "T", "x")}, {}, moved);
    CHECK(index.Builds == 3);  // A-3 pointed at a row with another id: rebuilt
    CHECK(active.size() == 4); // and A-3 is genuinely new
}

TEST_CASE("ActiveRowIndex::Release drops the map and forces a rebuild") {
    std::vector<CachedTicket> active = {Row("A-1", "T")};
    ActiveRowIndex index;
    std::vector<std::string> moved;
    MergeRowsIntoActive(active, 0, index, {}, {}, moved);
    REQUIRE(index.Valid);
    index.Release();
    CHECK_FALSE(index.Valid);
    CHECK(index.Positions.empty());
    MergeRowsIntoActive(active, 0, index, {}, {}, moved);
    CHECK(index.Builds == 2);
}

TEST_CASE("LocalRefreshGate: a refresh that started earlier never replaces one that started later and landed first") {
    LocalRefreshGate gate;
    const std::uint64_t older = gate.Begin();
    const std::uint64_t newer = gate.Begin();

    CHECK(gate.ClaimWholesale(newer));
    CHECK_FALSE(gate.ClaimWholesale(older));
    const std::uint64_t later = gate.Begin();
    CHECK(gate.ClaimWholesale(later));
}

TEST_CASE("LocalRefreshGate: refreshes that land in start order all apply") {
    LocalRefreshGate gate;
    const std::uint64_t first = gate.Begin();
    const std::uint64_t second = gate.Begin();
    CHECK(gate.ClaimWholesale(first));
    CHECK(gate.ClaimWholesale(second));
}

TEST_CASE("AdmitRowIfMissing: a refresh that lost the race still owes the row its caller just saved") {
    std::vector<CachedTicket> active = {Row("A-1", "T")};
    const std::vector<CachedTicket> read = {Row("A-1", "T0", "older"), Row("A-2", "T", "saved")};

    CHECK(AdmitRowIfMissing(active, read, "A-2"));
    REQUIRE(active.size() == 2);
    CHECK(active[1].id == "A-2");

    CHECK_FALSE(AdmitRowIfMissing(active, read, "A-2")); // already there now
    CHECK_FALSE(AdmitRowIfMissing(active, read, "A-1")); // the newer read's copy stays
    CHECK(active[0].fieldValues.at("summary") == "s");
    CHECK_FALSE(AdmitRowIfMissing(active, read, ""));
    CHECK_FALSE(AdmitRowIfMissing(active, read, "Z-9")); // not in the read either
}

// ---- saved-row overlay (cache-hardening RP-2) -----------------------------------------------------------------

TEST_CASE("LocalRefreshGate overlay: a read that started before a save cannot put the older row back") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();  // the wholesale read starts...
    const std::uint64_t saved = gate.Begin(); // ...then a save lands and is applied
    gate.RecordSavedRow(saved, 7, "K", Row("A-1", "T2", "new"));

    std::vector<CachedTicket> fromRead = {Row("A-1", "T1", "old"), Row("A-2", "T1", "other")};
    REQUIRE(gate.ClaimWholesale(read));
    CHECK(gate.OverlayNewerSavedRows(fromRead, read, 7, "K"));
    REQUIRE(fromRead.size() == 2);
    CHECK(fromRead[0].GetFieldValue("summary") == "new");
    CHECK(fromRead[1].GetFieldValue("summary") == "other"); // the sibling rows the read carries stay
}

TEST_CASE("LocalRefreshGate overlay: a saved row the read left out is appended") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("A-9", "T", "fresh"));
    std::vector<CachedTicket> fromRead = {Row("A-1", "T")};
    CHECK(gate.OverlayNewerSavedRows(fromRead, read, 1, "K"));
    REQUIRE(fromRead.size() == 2);
    CHECK(fromRead[1].id == "A-9");
}

TEST_CASE("LocalRefreshGate overlay: a read that started after the save already holds the row, and claims prune it") {
    LocalRefreshGate gate;
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("A-1", "T2", "new"));
    const std::uint64_t later = gate.Begin();
    std::vector<CachedTicket> fromRead = {Row("A-1", "T2", "from disk")};
    CHECK_FALSE(gate.OverlayNewerSavedRows(fromRead, later, 1, "K")); // not newer than the read
    CHECK(fromRead[0].GetFieldValue("summary") == "from disk");
    REQUIRE(gate.ClaimWholesale(later));
    CHECK(gate.SavedRowCount() == 0); // the claim dropped the record older than itself
}

TEST_CASE("LocalRefreshGate overlay: records of another generation or backend key never apply") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();
    gate.RecordSavedRow(gate.Begin(), 1, "KeyA", Row("A-1", "T", "old era"));
    gate.RecordSavedRow(gate.Begin(), 2, "KeyB", Row("B-1", "T", "other namespace"));
    std::vector<CachedTicket> fromRead = {Row("A-1", "T", "disk")};
    CHECK_FALSE(gate.OverlayNewerSavedRows(fromRead, read, 2, "KeyA")); // generation moved on
    CHECK_FALSE(gate.OverlayNewerSavedRows(fromRead, read, 1, "KeyB")); // read another namespace
    CHECK_FALSE(gate.OverlayNewerSavedRows(fromRead, read, 3, "KeyB"));
    CHECK(fromRead.size() == 1);
    CHECK(fromRead[0].GetFieldValue("summary") == "disk");
}

TEST_CASE("LocalRefreshGate overlay: a newer save of the same row replaces its record; the oldest drops past the cap") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("A-1", "T", "v1"));
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("A-1", "T", "v2"));
    CHECK(gate.SavedRowCount() == 1);
    std::vector<CachedTicket> fromRead;
    CHECK(gate.OverlayNewerSavedRows(fromRead, read, 1, "K"));
    REQUIRE(fromRead.size() == 1);
    CHECK(fromRead[0].GetFieldValue("summary") == "v2");

    const std::size_t cap = LocalRefreshGate::kMaxSavedRowOverlay;
    LocalRefreshGate capped;
    const std::uint64_t cappedRead = capped.Begin();
    for (std::size_t i = 0; i < cap + 5; ++i) {
        capped.RecordSavedRow(capped.Begin(), 1, "K", Row("ID-" + std::to_string(i), "T"));
    }
    CHECK(capped.SavedRowCount() == cap);
    std::vector<CachedTicket> rows;
    capped.OverlayNewerSavedRows(rows, cappedRead, 1, "K");
    CHECK(rows.size() == cap);
    CHECK(rows.front().id == "ID-5"); // the five oldest were dropped
}

TEST_CASE("LocalRefreshGate overlay: ClearSavedRows forgets everything; an unchecked refresh is still tag-matched") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("A-1", "T"));
    gate.ClearSavedRows();
    std::vector<CachedTicket> rows;
    CHECK_FALSE(gate.OverlayNewerSavedRows(rows, read, 1, "K"));
    CHECK(rows.empty());
    CHECK(gate.SavedRowCount() == 0);
}

TEST_CASE("LocalRefreshGate overlay: a re-saved row is the newest record, so the cap evicts an older one first") {
    LocalRefreshGate gate;
    const std::uint64_t read = gate.Begin();
    const std::size_t cap = LocalRefreshGate::kMaxSavedRowOverlay;
    for (std::size_t i = 0; i < cap; ++i) {
        gate.RecordSavedRow(gate.Begin(), 1, "K", Row("ID-" + std::to_string(i), "T", "v1"));
    }
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("ID-0", "T", "v2")); // the oldest record, saved again
    gate.RecordSavedRow(gate.Begin(), 1, "K", Row("EXTRA", "T"));      // over the cap: ID-1 goes, not ID-0
    std::vector<CachedTicket> rows;
    gate.OverlayNewerSavedRows(rows, read, 1, "K");
    REQUIRE(rows.size() == cap);
    const auto has = [&rows](const std::string& id) {
        for (const CachedTicket& r : rows) {
            if (r.id == id) {
                return r.GetFieldValue("summary");
            }
        }
        return std::string("<absent>");
    };
    CHECK(has("ID-0") == "v2");
    CHECK(has("ID-1") == "<absent>");
    CHECK(has("EXTRA") == "s");
}

TEST_CASE("LocalRefreshGate: an edit stays known while a read that began before it holds its mark") {
    LocalRefreshGate gate;
    std::shared_ptr<const std::uint64_t> older = gate.HoldEdits();
    gate.RecordEditedRow(1, "K", Row("A-1", "T"));
    std::shared_ptr<const std::uint64_t> newer = gate.HoldEdits();
    CHECK(gate.EditedSince("A-1", *older));
    CHECK_FALSE(gate.EditedSince("A-1", *newer));

    gate.ForgetEditsBefore(gate.Begin()); // what two change probes in a row do
    CHECK(gate.EditedSince("A-1", *older));

    const std::uint64_t mark = *older;
    older.reset(); // the read is over; the newer one began after the edit
    gate.ForgetEditsBefore(gate.Begin());
    CHECK_FALSE(gate.EditedSince("A-1", mark));
}

TEST_CASE("LocalRefreshGate: a fetched row of the version from before a recent edit keeps the edited fields") {
    const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::time_point() + std::chrono::hours(1);
    const auto ticket = [](const char* status, const char* updated) {
        CachedTicket t;
        t.id = "A-1";
        t.fieldValues["status"] = status;
        t.fieldValues["updated"] = updated;
        return t;
    };
    const char* const kOld = "2026-01-02T03:04:05.000+0000";
    const char* const kNew = "2026-01-02T03:09:05.000+0000";
    smatchet::sync::LocalRefreshGate gate;
    CachedTicket before = ticket("To Do", kOld);
    before.fieldRichValues["status"] = "rich";
    const CachedTicket shown = ticket("Done", kOld);
    gate.NoteSavedEdit(before, shown, t0);

    CachedTicket lagging = before;
    lagging.fieldValues["updated"] = "2026-01-02T03:04:05.000Z"; // the same instant, written another way
    lagging.fieldValues["labels"] = "a column the pane did not have";
    CHECK(gate.KeepRecentEdit(shown, lagging, t0 + std::chrono::seconds(30)));
    CHECK(lagging.GetFieldValue("status") == "Done");
    CHECK(lagging.fieldRichValues.count("status") == 0); // the edit removed it
    CHECK(lagging.GetFieldValue("labels") == "a column the pane did not have");

    CachedTicket caughtUp = ticket("In Review", kNew);
    CHECK_FALSE(gate.KeepRecentEdit(shown, caughtUp, t0));
    CHECK(caughtUp.GetFieldValue("status") == "In Review");

    CachedTicket late = before;
    CHECK_FALSE(gate.KeepRecentEdit(
        shown, late, t0 + smatchet::sync::LocalRefreshGate::SearchLagWindow() + std::chrono::seconds(1)));
    CHECK(late.GetFieldValue("status") == "To Do");

    // The pane went back to the tracker's value (it was read again): the edit does not return.
    CachedTicket again = before;
    (void)gate.KeepRecentEdit(before, again, t0);
    CHECK(again.GetFieldValue("status") == "To Do");

    CachedTicket moved = before; // the pane shows a newer version by now: an older answer gets nothing from it
    CHECK_FALSE(gate.KeepRecentEdit(ticket("Done", kNew), moved, t0));

    gate.ClearSavedRows();
    CachedTicket cleared = before;
    CHECK_FALSE(gate.KeepRecentEdit(shown, cleared, t0));
    gate.NoteSavedEdit(ticket("To Do", ""), ticket("Done", ""), t0); // no version: nothing to compare with
    CachedTicket noStamp = ticket("To Do", "");
    CHECK_FALSE(gate.KeepRecentEdit(ticket("Done", ""), noStamp, t0));
}

TEST_CASE("LocalRefreshGate: edits of one version add up, those of an earlier version are forgotten") {
    const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::time_point() + std::chrono::hours(1);
    const auto ticket = [](const char* status, const char* summary, const char* updated) {
        CachedTicket t;
        t.id = "A-1";
        t.fieldValues["status"] = status;
        t.fieldValues["summary"] = summary;
        t.fieldValues["updated"] = updated;
        return t;
    };
    const char* const kOld = "2026-01-02T03:04:05.000+0000";
    const char* const kNew = "2026-01-02T03:09:05.000+0000";
    smatchet::sync::LocalRefreshGate gate;
    gate.NoteSavedEdit(ticket("To Do", "one", kOld), ticket("Done", "one", kOld), t0);
    gate.NoteSavedEdit(ticket("Done", "one", kOld), ticket("Done", "two", kOld), t0);
    CachedTicket both = ticket("To Do", "one", kOld);
    CHECK(gate.KeepRecentEdit(ticket("Done", "two", kOld), both, t0));
    CHECK(both.GetFieldValue("status") == "Done");
    CHECK(both.GetFieldValue("summary") == "two");

    gate.NoteSavedEdit(ticket("Done", "two", kNew), ticket("Done", "three", kNew), t0);
    CachedTicket second = ticket("Reopened", "two", kNew);
    CHECK(gate.KeepRecentEdit(ticket("Done", "three", kNew), second, t0));
    CHECK(second.GetFieldValue("summary") == "three");
    CHECK(second.GetFieldValue("status") == "Reopened"); // edited on the version before this one
}

TEST_CASE("LocalRefreshGate: a queued edit is not kept until it is sent") {
    const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::time_point() + std::chrono::hours(1);
    const auto ticket = [](const char* status, const char* summary) {
        CachedTicket t;
        t.id = "A-1";
        t.fieldValues["status"] = status;
        t.fieldValues["summary"] = summary;
        t.fieldValues["updated"] = "2026-01-02T03:04:05.000+0000";
        return t;
    };
    smatchet::sync::LocalRefreshGate gate;
    gate.NoteSavedEdit(ticket("To Do", "one"), ticket("Done", "two"), t0);
    gate.NoteQueuedEdit(ticket("Done", "two"), ticket("Closed", "two")); // over a saved edit of the same field
    const std::vector<CachedTicket> roster = {ticket("Closed", "two")};
    std::vector<CachedTicket> fetched = {ticket("To Do", "one")};
    CHECK(gate.KeepRecentEdits(roster, fetched, t0) == 1);
    CHECK(fetched[0].GetFieldValue("status") == "To Do");
    CHECK(fetched[0].GetFieldValue("summary") == "two");

    gate.NoteSentField(roster[0], "status", t0);
    CHECK(gate.KeepRecentEdits(roster, fetched, t0) == 1);
    CHECK(fetched[0].GetFieldValue("status") == "Closed");
    CHECK(gate.KeepRecentEdits({}, fetched, t0) == 0); // not shown

    smatchet::sync::LocalRefreshGate other; // a pane where the edit was not made
    other.NoteSentField(ticket("To Do", "one"), "status", t0);
    std::vector<CachedTicket> newer = {ticket("Closed", "one")};
    CHECK(other.KeepRecentEdits({ticket("To Do", "one")}, newer, t0) == 0);

    smatchet::sync::LocalRefreshGate replaced; // a read replaced the queued value before it was sent
    replaced.NoteQueuedEdit(ticket("To Do", "one"), ticket("Closed", "one"));
    replaced.NoteSentField(ticket("To Do", "one"), "status", t0);
    CHECK(replaced.KeepRecentEdits({ticket("To Do", "one")}, newer, t0) == 0);
    CHECK(newer[0].GetFieldValue("status") == "Closed");
}
