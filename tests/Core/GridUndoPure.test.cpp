// Bucket-A doctest for the grid's undo history (Ui/GridUndoPure.h): push / take / take-newest per pane, the bound,
// inverse order, a bulk entry, a cleared field, a failed change, an entry that is still saving, the redo stack and
// groups. Header-only.

#include "PendingActionTypes.h"
#include "Ui/GridUndoPure.h"

#include <doctest/doctest.h>

using smatchet::grid::undo::CellChange;
using smatchet::grid::undo::ChangeState;
using smatchet::grid::undo::CheckTarget;
using smatchet::grid::undo::Entry;
using smatchet::grid::undo::History;
using smatchet::grid::undo::Inverse;
using smatchet::grid::undo::kMaxEntries;
using smatchet::grid::undo::Stack;
using smatchet::grid::undo::TargetState;

namespace {
CellChange Change(const char* issue, const char* field, const char* before, const char* after) {
    CellChange c;
    c.IssueId = issue;
    c.FieldId = field;
    c.Before = {before};
    c.After = {after};
    c.BeforeDisplay = before;
    return c;
}

Entry One(const char* pane, const char* issue, const char* before, const char* after) {
    Entry e;
    e.PaneId = pane;
    e.Changes.push_back(Change(issue, "summary", before, after));
    return e;
}
} // namespace

TEST_CASE("History: Push stamps increasing ids and Take removes exactly that entry") {
    History h;
    const std::uint64_t a = h.Push(One("p", "A-1", "a", "b"));
    const std::uint64_t b = h.Push(One("p", "A-2", "c", "d"));
    CHECK(a != 0);
    CHECK(b > a);
    CHECK(h.Size() == 2);
    Entry out;
    CHECK(h.Take(a, out));
    CHECK(out.Id == a);
    CHECK(out.Changes.size() == 1);
    CHECK(h.Size() == 1);
    CHECK_FALSE(h.Take(a, out)); // gone
    CHECK(h.Contains(b));
    CHECK_FALSE(h.Contains(a));
}

TEST_CASE("History: past kMaxEntries the oldest entry is dropped") {
    History h;
    std::uint64_t first = 0;
    for (std::size_t i = 0; i < kMaxEntries + 3; ++i) {
        const std::uint64_t id = h.Push(One("p", "A-1", "x", "y"));
        if (i == 0) {
            first = id;
        }
    }
    CHECK(h.Size() == kMaxEntries);
    CHECK_FALSE(h.Contains(first));
}

TEST_CASE("History: past the cap a command goes with all its columns, never some of them (#2911)") {
    static constexpr int kColumns = 15;
    const auto pushClear = [](History& h) {
        h.BeginGroup();
        const std::uint64_t first = h.Push(One("p", "A-1", "x", ""));
        for (int col = 1; col < kColumns; ++col) {
            h.Push(One("p", "A-1", "x", ""));
        }
        h.EndGroup();
        return first;
    };

    History h;
    const std::uint64_t oldest = pushClear(h);
    for (int i = 0; i < 3; ++i) {
        pushClear(h);
    }
    CHECK(h.Size() == 4u * kColumns); // four key presses: nothing is dropped
    CHECK(h.Contains(oldest));

    for (std::size_t i = 4; i < kMaxEntries + 1; ++i) {
        pushClear(h);
    }
    CHECK(h.Size() == kMaxEntries * kColumns);
    CHECK_FALSE(h.Contains(oldest));
    CHECK_FALSE(h.Contains(oldest + kColumns - 1)); // its last column went with it
    CHECK(h.Contains(oldest + kColumns));           // the next command is whole
}

TEST_CASE("History: one command over more columns than the cap keeps them all (#2911)") {
    History h;
    h.BeginGroup();
    const std::uint64_t first = h.Push(One("p", "A-1", "x", ""));
    for (std::size_t i = 0; i < kMaxEntries + 5; ++i) {
        h.Push(One("p", "A-1", "x", ""));
    }
    h.EndGroup();
    CHECK(h.Contains(first));
}

TEST_CASE("History: CellsUndoneWith counts the whole key press (#3247)") {
    History h;
    h.Push(One("p", "A-0", "a", "b"));
    CHECK(h.CellsUndoneWith(*h.PeekNewest("p")) == 1);
    h.BeginGroup();
    h.Push(One("p", "A-1", "a", "b"));
    h.Push(One("p", "A-1", "a", "b"));
    h.Push(One("p", "A-1", "a", "b"));
    h.EndGroup();
    CHECK(h.CellsUndoneWith(*h.PeekNewest("p")) == 3);
}

TEST_CASE("History: TakeNewest is per pane and takes the newest landed entry") {
    History h;
    const std::uint64_t a = h.Push(One("left", "A-1", "a", "b"));
    const std::uint64_t b = h.Push(One("right", "A-2", "c", "d"));
    const std::uint64_t c = h.Push(One("left", "A-3", "e", "f"));
    h.MarkLanded(a, "A-1", "summary", "b");
    h.MarkLanded(b, "A-2", "summary", "d");
    h.MarkLanded(c, "A-3", "summary", "f");
    Entry out;
    CHECK(h.TakeNewest("left", out) == History::TakeResult::Taken);
    CHECK(out.Id == c);
    CHECK(h.TakeNewest("left", out) == History::TakeResult::Taken);
    CHECK(out.Id == a);
    CHECK(h.TakeNewest("left", out) == History::TakeResult::Empty); // the right pane's entry is not ours
    CHECK(h.Size() == 1);
}

TEST_CASE("History: an entry with a Pending change is not taken and stays") {
    History h;
    const std::uint64_t id = h.Push(One("p", "A-1", "a", "b"));
    Entry out;
    CHECK(h.TakeNewest("p", out) == History::TakeResult::StillSaving);
    CHECK(h.Size() == 1);
    CHECK(h.MarkLanded(id, "A-1", "summary", "b"));
    CHECK(h.TakeNewest("p", out) == History::TakeResult::Taken);
    CHECK(h.Size() == 0);
}

TEST_CASE("History: MarkFailed drops the change and removes an emptied entry") {
    History h;
    Entry e;
    e.PaneId = "p";
    e.BulkJobId = 7;
    e.Changes.push_back(Change("A-1", "status", "To Do", "Done"));
    e.Changes.push_back(Change("A-2", "status", "Open", "Done"));
    const std::uint64_t id = h.Push(std::move(e));
    CHECK(h.MarkFailed(id, "A-1", "status"));
    CHECK(h.Size() == 1);
    CHECK_FALSE(h.MarkFailed(id, "A-1", "status")); // already dropped
    CHECK(h.MarkFailed(id, "A-2", "status"));
    CHECK(h.Size() == 0);                                   // emptied entry is gone
    CHECK_FALSE(h.MarkLanded(id, "A-2", "status", "Done")); // unknown id is a no-op
}

TEST_CASE("Inverse: newest change first, Before restored, AfterDisplay becomes the conflict base") {
    History h;
    Entry e;
    e.PaneId = "p";
    e.Changes.push_back(Change("A-1", "status", "To Do", "Done"));
    e.Changes.push_back(Change("A-2", "status", "Open", "Done"));
    const std::uint64_t id = h.Push(std::move(e));
    h.MarkLanded(id, "A-1", "status", "Done");
    h.MarkLanded(id, "A-2", "status", "Done (Resolved)");
    Entry out;
    REQUIRE(h.Take(id, out));
    const std::vector<CellChange> inv = Inverse(out);
    REQUIRE(inv.size() == 2);
    CHECK(inv[0].IssueId == "A-2"); // newest first
    CHECK(inv[0].After == std::vector<std::string>{"Open"});
    CHECK(inv[0].BeforeDisplay == "Done (Resolved)"); // the value we wrote is the base
    CHECK(inv[1].IssueId == "A-1");
    CHECK(inv[1].After == std::vector<std::string>{"To Do"});
}

TEST_CASE("Inverse: a bulk entry gives each row its own Before back") {
    Entry e;
    e.PaneId = "p";
    e.BulkJobId = 3;
    e.Changes.push_back(Change("A-1", "priority", "High", "Low"));
    e.Changes.push_back(Change("A-2", "priority", "Medium", "Low"));
    for (std::size_t i = 0; i < e.Changes.size(); ++i) {
        e.Changes[i].State = ChangeState::Landed;
        e.Changes[i].AfterDisplay = "Low";
    }
    const std::vector<CellChange> inv = Inverse(e);
    REQUIRE(inv.size() == 2);
    CHECK(inv[0].After == std::vector<std::string>{"Medium"});
    CHECK(inv[1].After == std::vector<std::string>{"High"});
}

TEST_CASE("Inverse: a cleared field (empty AfterDisplay) is still inverted; pending and failed are not") {
    Entry e;
    e.PaneId = "p";
    e.Changes.push_back(Change("A-1", "labels", "x", ""));
    e.Changes.push_back(Change("A-2", "labels", "y", "z"));
    e.Changes.push_back(Change("A-3", "labels", "w", "v"));
    e.Changes[0].State = ChangeState::Landed; // AfterDisplay stays empty: the field was cleared
    e.Changes[1].State = ChangeState::Pending;
    e.Changes[2].State = ChangeState::Failed;
    const std::vector<CellChange> inv = Inverse(e);
    REQUIRE(inv.size() == 1);
    CHECK(inv[0].IssueId == "A-1");
    CHECK(inv[0].BeforeDisplay.empty());
    CHECK(inv[0].After == std::vector<std::string>{"x"});
}

TEST_CASE("CheckTarget: another site or account is Switched whatever the generation says") {
    CHECK(CheckTarget("Jira@a.example#111", 3, "Jira@b.example#111", 4) == TargetState::Switched);
    CHECK(CheckTarget("Jira@a.example#111", 3, "Jira@a.example#222", 3) == TargetState::Switched);
    CHECK(CheckTarget("GitHub@api.github.com/o/one", 1, "Linear@api.linear.app/t", 1) == TargetState::Switched);
    CHECK(CheckTarget("Jira@a.example#111", 3, "", 0) == TargetState::Switched); // the pane is gone
}

TEST_CASE("CheckTarget: the same tracker is Current, or Rebound once the pane has another client") {
    CHECK(CheckTarget("Jira@a.example#111", 3, "Jira@a.example#111", 3) == TargetState::Current);
    CHECK(CheckTarget("Jira@a.example#111", 3, "Jira@a.example#111", 5) == TargetState::Rebound);
}

TEST_CASE("History: DropIf removes only the stale entries of the named pane") {
    History h;
    const std::uint64_t a = h.Push(One("left", "A-1", "a", "b"));
    const std::uint64_t b = h.Push(One("right", "A-2", "c", "d"));
    const std::uint64_t c = h.Push(One("left", "A-3", "e", "f"));
    std::size_t offered = 0;
    h.DropIf("left", [&](const Entry& e) {
        ++offered;
        return e.Id == c;
    });
    CHECK(offered == 2); // the right pane's entry is never offered
    CHECK(h.Contains(a));
    CHECK(h.Contains(b));
    CHECK_FALSE(h.Contains(c));
    h.DropIf("left", [](const Entry&) { return true; });
    CHECK_FALSE(h.Contains(a));
    CHECK(h.Contains(b));
    CHECK(h.Size() == 1);
}

TEST_CASE("History: the redo stack is kept apart from the undo stack") {
    History h;
    const std::uint64_t undo = h.Push(One("p", "A-1", "a", "b"));
    const std::uint64_t redo = h.Push(One("p", "A-2", "d", "c"), Stack::Redo);
    CHECK(h.Size() == 1);
    CHECK(h.RedoSize() == 1);
    CHECK(h.Contains(redo));
    CHECK(h.MarkLanded(undo, "A-1", "summary", "b"));
    CHECK(h.MarkLanded(redo, "A-2", "summary", "c")); // a commit result finds an entry on either stack
    REQUIRE(h.PeekNewest("p") != nullptr);
    CHECK(h.PeekNewest("p")->Id == undo); // the menu names the newest UNDO entry
    Entry out;
    CHECK(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Taken);
    CHECK(out.Id == redo);
    CHECK(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Empty);
    CHECK(h.TakeNewest("p", out) == History::TakeResult::Taken);
    CHECK(out.Id == undo);
}

// #2893: two quick presses. The first undo's own write is not saved yet, so the cell does not show it: taking the next
// entry now would compare against the old value and lose the step.
TEST_CASE("History: a second undo or redo waits until the first one is saved") {
    History h;
    const std::uint64_t first = h.Push(One("p", "A-1", "a", "b"));
    const std::uint64_t second = h.Push(One("p", "A-1", "b", "c"));
    h.MarkLanded(first, "A-1", "summary", "b");
    h.MarkLanded(second, "A-1", "summary", "c");

    Entry out;
    REQUIRE(h.TakeNewest("p", out) == History::TakeResult::Taken);
    const std::uint64_t undone = h.Push(One("p", "A-1", "c", "b"), Stack::Redo);
    CHECK(h.TakeNewest("p", out) == History::TakeResult::StillSaving);
    CHECK(h.Contains(first));
    // Another pane is not held up by it.
    const std::uint64_t other = h.Push(One("q", "A-2", "x", "y"));
    h.MarkLanded(other, "A-2", "summary", "y");
    CHECK(h.TakeNewest("q", out) == History::TakeResult::Taken);

    h.MarkLanded(undone, "A-1", "summary", "b");
    REQUIRE(h.TakeNewest("p", out) == History::TakeResult::Taken);
    CHECK(out.Id == first);
    const std::uint64_t undoneFirst = h.Push(One("p", "A-1", "b", "a"), Stack::Redo);
    h.MarkLanded(undoneFirst, "A-1", "summary", "a");

    // The same with redo.
    REQUIRE(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Taken);
    const std::uint64_t redone = h.Push(One("p", "A-1", "a", "b"));
    CHECK(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::StillSaving);
    CHECK(h.Contains(undone));
    h.MarkLanded(redone, "A-1", "summary", "b");
    CHECK(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Taken);
}

TEST_CASE("History: a new edit ends the redo chain of its own pane only") {
    History h;
    const std::uint64_t left = h.Push(One("left", "A-1", "a", "b"), Stack::Redo);
    const std::uint64_t right = h.Push(One("right", "A-2", "c", "d"), Stack::Redo);
    h.ClearRedo("left");
    CHECK_FALSE(h.Contains(left));
    CHECK(h.Contains(right));
}

TEST_CASE("History: DropIf drops a stale pane's entries from both stacks") {
    History h;
    h.Push(One("p", "A-1", "a", "b"));
    h.Push(One("p", "A-2", "c", "d"), Stack::Redo);
    h.DropIf("p", [](const Entry&) { return true; });
    CHECK(h.Size() == 0);
    CHECK(h.RedoSize() == 0);
}

TEST_CASE("History: the entries of one group are taken together, newest first") {
    History h;
    const std::uint64_t alone = h.Push(One("p", "A-0", "x", "y"));
    h.BeginGroup();
    const std::uint64_t first = h.Push(One("p", "A-1", "a", "b"));
    const std::uint64_t second = h.Push(One("p", "A-2", "c", "d"));
    h.EndGroup();
    CHECK(h.GroupOf(alone) == 0);
    CHECK(h.GroupOf(first) != 0);
    CHECK(h.GroupOf(first) == h.GroupOf(second));
    h.MarkLanded(alone, "A-0", "summary", "y");
    h.MarkLanded(second, "A-2", "summary", "d");

    // The older mate is still saving, so nothing of the group is taken.
    Entry out;
    CHECK(h.GroupPending(h.GroupOf(second)));
    CHECK(h.TakeNewest("p", out) == History::TakeResult::StillSaving);
    CHECK(h.Size() == 3);

    h.MarkLanded(first, "A-1", "summary", "b");
    CHECK(h.TakeNewest("p", out) == History::TakeResult::Taken);
    CHECK(out.Id == second);
    const std::uint64_t group = out.GroupId;
    CHECK(h.TakeMate(group, out));
    CHECK(out.Id == first);
    CHECK_FALSE(h.TakeMate(group, out));
    CHECK_FALSE(h.TakeMate(0, out)); // ungrouped entries are not each other's mates
    CHECK(h.Size() == 1);
}

TEST_CASE("History: Has says per pane and per stack whether the Edit menu's Undo / Redo have an entry") {
    History h;
    CHECK_FALSE(h.Has("p", Stack::Undo));
    CHECK_FALSE(h.Has("p", Stack::Redo));
    const std::uint64_t id = h.Push(One("p", "A-1", "a", "b"));
    CHECK(h.Has("p", Stack::Undo));
    CHECK_FALSE(h.Has("p", Stack::Redo));
    CHECK_FALSE(h.Has("q", Stack::Undo)); // another pane's entry is not offered
    h.Push(One("q", "A-2", "c", "d"), Stack::Redo);
    CHECK(h.Has("q", Stack::Redo));
    CHECK_FALSE(h.Has("p", Stack::Redo));
    CHECK(h.Has("p", Stack::Undo)); // an entry still saving counts: the click then says so
    REQUIRE(h.MarkLanded(id, "A-1", "summary", "b"));
    Entry out;
    REQUIRE(h.TakeNewest("p", out) == History::TakeResult::Taken);
    CHECK_FALSE(h.Has("p", Stack::Undo));
    h.ClearRedo("q"); // a new edit in the pane ends its redo chain
    CHECK_FALSE(h.Has("q", Stack::Redo));
}

// #2893: an edit made while an undo is being saved ends the redo chain, but the next undo still waits for that save.
TEST_CASE("History: a new edit does not let the next undo overtake one that is still saving") {
    History h;
    h.MarkLanded(h.Push(One("p", "A-1", "a", "b")), "A-1", "summary", "b");
    h.MarkLanded(h.Push(One("p", "A-1", "b", "c")), "A-1", "summary", "c");
    Entry out;
    REQUIRE(h.TakeNewest("p", out) == History::TakeResult::Taken);
    const std::uint64_t inverse = h.Push(One("p", "A-1", "c", "b"), Stack::Redo);

    h.ClearRedo("p");
    CHECK_FALSE(h.Has("p", Stack::Redo));
    CHECK_FALSE(h.Contains(inverse));
    h.DropIf("p", [inverse](const Entry& e) { return e.Id == inverse; }); // the pipeline drops what it cannot run
    CHECK(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Empty);
    CHECK(h.TakeNewest("p", out) == History::TakeResult::StillSaving);

    REQUIRE(h.MarkLanded(inverse, "A-1", "summary", "b"));
    CHECK(h.RedoSize() == 0u);
    CHECK(h.TakeNewest("p", out) == History::TakeResult::Taken);
}

// #2998: the rows of a bulk change can leave the view, so the value they show after the save cannot be read.
TEST_CASE("History: a change that landed out of view keeps the value it expects as the conflict base") {
    History h;
    Entry undo = One("p", "A-1", "Done", "Open");
    undo.Changes[0].AfterDisplay = "Open";
    const std::uint64_t id = h.Push(undo, Stack::Redo);
    CHECK_FALSE(h.MarkLanded(id, "A-2", "summary"));
    REQUIRE(h.MarkLanded(id, "A-1", "summary"));
    Entry out;
    REQUIRE(h.TakeNewest("p", out, Stack::Redo) == History::TakeResult::Taken);
    CHECK(out.Changes[0].AfterDisplay == "Open");
}

TEST_CASE("History: the newest bulk entry is found under newer single edits, with its size and pending state") {
    History h;
    CHECK(h.PeekNewestBulk("p") == nullptr);
    Entry bulkEntry = One("p", "A-1", "a", "b");
    bulkEntry.BulkJobId = 7;
    bulkEntry.Changes.push_back(Change("A-2", "summary", "c", "d"));
    const std::uint64_t id = h.Push(std::move(bulkEntry));
    h.Push(One("p", "A-3", "e", "f"));
    h.Push(One("q", "A-4", "g", "h"));

    REQUIRE(h.PeekNewestBulk("p") != nullptr);
    CHECK(h.PeekNewestBulk("p")->Id == id);
    CHECK(h.PeekNewestBulk("q") == nullptr);
    CHECK(h.StepPending(id));
    CHECK(h.StepIssueCount(id) == 2);
    h.MarkLanded(id, "A-1", "summary", "b");
    h.MarkLanded(id, "A-2", "summary", "d");
    CHECK_FALSE(h.StepPending(id));
    CHECK_FALSE(h.StepPending(9999));
    CHECK(h.StepIssueCount(9999) == 0);
}

TEST_CASE("History: a step has a bulk edit when any entry of its group is one") {
    History h;
    Entry bulkEntry = One("p", "A-1", "a", "b");
    bulkEntry.BulkJobId = 7;
    h.BeginGroup();
    h.Push(std::move(bulkEntry));
    const std::uint64_t mixed = h.Push(One("p", "A-2", "c", "d"));
    h.EndGroup();
    const std::uint64_t alone = h.Push(One("p", "A-3", "e", "f"));
    CHECK(h.StepHasBulk(mixed));
    CHECK_FALSE(h.StepHasBulk(alone));
    CHECK_FALSE(h.StepHasBulk(9999));
}

TEST_CASE("Rebind takes the pane's new client and keeps the account of the edit (#2922)") {
    PendingActionTarget latched;
    latched.BackendKey = "Linear:ENG";
    latched.BackendGeneration = 1;
    latched.QueuedAccount = "first";
    PendingActionTarget now = latched;
    now.BackendGeneration = 2;
    now.QueuedAccount.clear();
    smatchet::grid::undo::Rebind(latched, now);
    CHECK(latched.BackendGeneration == 2);
    CHECK(latched.QueuedAccount == "first");
}
