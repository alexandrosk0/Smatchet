#ifndef SMATCHET_UI_GRID_UNDO_PURE_H
#define SMATCHET_UI_GRID_UNDO_PURE_H

// Pure undo / redo history for grid cell writes (docs/plans/shipped/input-ux-w3-grid-spreadsheet.md, slice S3).
// Header-only, no ImGui, C++14. The edit pipeline pushes one Entry per grid write (a single edit) or per bulk job
// (one Entry, one CellChange per row sent), the commit results mark each change Landed or Failed, and an undo
// takes the entry and queues Inverse(entry) as ordinary edits. That inverse is recorded on the redo stack, so a
// redo is an undo of the undo. Entries one key press recorded share a group and are taken together. In memory only,
// bounded, UI thread only.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace grid {
namespace undo {

// Landed = saved online or queued offline, and shown in the grid. A write the tracker or the queue took but the grid
// could not show is Failed on purpose: the cell still shows the old value, so an undo would read it as changed by
// someone else and refuse.
enum class ChangeState { Pending, Landed, Failed };

struct CellChange {
    std::string IssueId;
    std::string FieldId;
    std::vector<std::string> Before;
    std::vector<std::string> After;
    std::string BeforeDisplay;
    // AfterDisplay is valid only when Landed; an empty one is a cleared field, not "unknown".
    std::string AfterDisplay;
    ChangeState State = ChangeState::Pending;
};

struct Entry {
    std::uint64_t Id = 0;
    std::string PaneId;
    std::vector<CellChange> Changes;
    std::uint64_t BulkJobId = 0;
    std::uint64_t GroupId = 0; // entries one command recorded (a clear or paste over columns); 0 = on its own
    bool Ended = false;        // a redo entry of a chain that has ended, kept only until its own write settles
};

// Undo holds what Ctrl+Z takes back, Redo what Ctrl+Y puts back.
enum class Stack { Undo, Redo };

// A stack holds the entries of this many commands: past it the oldest command goes, with every entry it recorded.
constexpr std::size_t kMaxEntries = 50;

class History {
  public:
    // Returns the entry id (stamped on the entry; ids start at 1 and never repeat across both stacks). A push
    // between BeginGroup and EndGroup joins that group.
    std::uint64_t Push(Entry e, Stack stack = Stack::Undo) {
        e.Id = ++m_lastId;
        e.GroupId = m_openGroup;
        const std::uint64_t id = e.Id;
        std::vector<Entry>& entries = Entries(stack);
        entries.push_back(std::move(e));
        if (CommandCount(entries) > kMaxEntries) {
            DropOldestCommand(entries);
        }
        return id;
    }

    // Everything pushed until EndGroup is one step for Ctrl+Z / Ctrl+Y. Groups do not nest.
    void BeginGroup() { m_openGroup = ++m_lastGroup; }
    void EndGroup() { m_openGroup = 0; }

    // A commit result for one change of entry `id`: Landed records the display value after the local apply.
    // Unknown entry or change: no-op, false.
    bool MarkLanded(std::uint64_t id, const std::string& issueId, const std::string& fieldId,
                    const std::string& afterDisplay) {
        std::vector<Entry>* entries = nullptr;
        std::size_t at = 0;
        if (!Locate(id, entries, at)) {
            return false;
        }
        for (CellChange& c : (*entries)[at].Changes) {
            if (c.IssueId == issueId && c.FieldId == fieldId) {
                c.State = ChangeState::Landed;
                c.AfterDisplay = afterDisplay;
                RemoveIfDone(*entries, at);
                return true;
            }
        }
        return false;
    }

    // The same for a cell whose row has left the view, so what it shows cannot be read: the value is the one the entry
    // already expects (an inverse knows it), which stays the conflict base.
    bool MarkLanded(std::uint64_t id, const std::string& issueId, const std::string& fieldId) {
        const Entry* e = Find(id);
        for (std::size_t i = 0; e != nullptr && i < e->Changes.size(); ++i) {
            if (e->Changes[i].IssueId == issueId && e->Changes[i].FieldId == fieldId) {
                const std::string expected = e->Changes[i].AfterDisplay;
                return MarkLanded(id, issueId, fieldId, expected);
            }
        }
        return false;
    }

    // Failed drops that change; an entry left with no change is removed.
    bool MarkFailed(std::uint64_t id, const std::string& issueId, const std::string& fieldId) {
        std::vector<Entry>* entries = nullptr;
        std::size_t at = 0;
        if (!Locate(id, entries, at)) {
            return false;
        }
        std::vector<CellChange>& changes = (*entries)[at].Changes;
        for (std::vector<CellChange>::iterator c = changes.begin(); c != changes.end(); ++c) {
            if (c->IssueId == issueId && c->FieldId == fieldId) {
                changes.erase(c);
                RemoveIfDone(*entries, at);
                return true;
            }
        }
        return false;
    }

    // Removes one entry (the toast's Undo button). Its group mates stay: TakeMate takes them.
    bool Take(std::uint64_t id, Entry& out) {
        std::vector<Entry>* entries = nullptr;
        std::size_t at = 0;
        if (!Locate(id, entries, at)) {
            return false;
        }
        out = std::move((*entries)[at]);
        entries->erase(entries->begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }

    // Grid Ctrl+Z (Ctrl+Y with Stack::Redo): the pane's newest entry. Nothing is taken while it, or a group mate,
    // still has a Pending change, so the caller can say "still saving" and keep them (an undo issued before the save
    // lands would invert nothing). The same while the pane's last undo or redo is unsaved (a Pending entry on the other
    // stack): the cell does not show its value yet, so the next step would read as changed by someone else.
    enum class TakeResult { Taken, StillSaving, Empty };
    TakeResult TakeNewest(const std::string& paneId, Entry& out, Stack stack = Stack::Undo) {
        std::vector<Entry>& entries = Entries(stack);
        for (std::size_t n = entries.size(); n > 0; --n) {
            const Entry& e = entries[n - 1];
            if (e.PaneId != paneId || e.Ended) {
                continue;
            }
            if (IsPending(e) || GroupPending(e.GroupId, stack) || PanePending(paneId, Other(stack))) {
                return TakeResult::StillSaving;
            }
            out = std::move(entries[n - 1]);
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(n - 1));
            return TakeResult::Taken;
        }
        return TakeResult::Empty;
    }

    // The newest remaining entry of a group; false once the group is empty, and for group 0.
    bool TakeMate(std::uint64_t groupId, Entry& out, Stack stack = Stack::Undo) {
        std::vector<Entry>& entries = Entries(stack);
        for (std::size_t n = entries.size(); groupId != 0 && n > 0; --n) {
            if (entries[n - 1].GroupId == groupId) {
                out = std::move(entries[n - 1]);
                entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(n - 1));
                return true;
            }
        }
        return false;
    }

    // True while any entry of the group has a change that has not landed.
    bool GroupPending(std::uint64_t groupId, Stack stack = Stack::Undo) const {
        const std::vector<Entry>& entries = Entries(stack);
        for (std::size_t i = 0; groupId != 0 && i < entries.size(); ++i) {
            if (entries[i].GroupId == groupId && IsPending(entries[i])) {
                return true;
            }
        }
        return false;
    }

    // True while `paneId` has an entry on `stack` with a change that has not landed.
    bool PanePending(const std::string& paneId, Stack stack) const {
        const std::vector<Entry>& entries = Entries(stack);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].PaneId == paneId && IsPending(entries[i])) {
                return true;
            }
        }
        return false;
    }

    // The group of an entry still in the history; 0 when it has none or is gone.
    std::uint64_t GroupOf(std::uint64_t id) const {
        const Entry* e = Find(id);
        return e == nullptr ? 0 : e->GroupId;
    }

    // How many cells one undo of `entry` takes back: its own changes and those of the entries its key press recorded.
    std::size_t CellsUndoneWith(const Entry& entry) const {
        if (entry.GroupId == 0) {
            return entry.Changes.size();
        }
        std::size_t cells = 0;
        for (const Entry& e : m_undo) {
            cells += e.GroupId == entry.GroupId ? e.Changes.size() : 0;
        }
        return cells;
    }

    // The pane's newest undo entry, in whatever state its changes are (the context menu names it); null when none.
    const Entry* PeekNewest(const std::string& paneId) const {
        for (std::size_t n = m_undo.size(); n > 0; --n) {
            if (m_undo[n - 1].PaneId == paneId) {
                return &m_undo[n - 1];
            }
        }
        return nullptr;
    }

    // The pane's newest undo entry a bulk job recorded, however many single edits are newer; null when none.
    const Entry* PeekNewestBulk(const std::string& paneId) const {
        for (std::size_t n = m_undo.size(); n > 0; --n) {
            if (m_undo[n - 1].PaneId == paneId && m_undo[n - 1].BulkJobId != 0) {
                return &m_undo[n - 1];
            }
        }
        return nullptr;
    }

    // True while taking entry `id` back would have to wait: it, or a group mate, has a change that has not landed.
    bool StepPending(std::uint64_t id) const {
        const Entry* e = Find(id);
        return e != nullptr && (IsPending(*e) || GroupPending(e->GroupId));
    }

    // True when taking entry `id` back also takes a bulk edit back: its own, or a group mate's.
    bool StepHasBulk(std::uint64_t id) const {
        const Entry* step = Find(id);
        if (step == nullptr) {
            return false;
        }
        return std::any_of(m_undo.begin(), m_undo.end(), [&](const Entry& e) {
            return e.BulkJobId != 0 && (e.Id == id || (step->GroupId != 0 && e.GroupId == step->GroupId));
        });
    }

    // How many issues taking entry `id` back writes: its own and its group mates'.
    std::size_t StepIssueCount(std::uint64_t id) const {
        const Entry* step = Find(id);
        if (step == nullptr) {
            return 0;
        }
        std::set<std::string> issues;
        for (const Entry& e : m_undo) {
            if (e.Id == id || (step->GroupId != 0 && e.GroupId == step->GroupId)) {
                for (const CellChange& c : e.Changes) {
                    issues.insert(c.IssueId);
                }
            }
        }
        return issues.size();
    }

    // A new edit in a pane ends its redo chain. The entry of an undo that is not saved yet can no longer be redone, but
    // it stays until its write settles: the next undo must still wait for it (TakeNewest).
    void ClearRedo(const std::string& paneId) {
        for (std::vector<Entry>::iterator e = m_redo.begin(); e != m_redo.end();) {
            if (e->PaneId != paneId) {
                ++e;
            } else if (IsPending(*e)) {
                e->Ended = true;
                ++e;
            } else {
                e = m_redo.erase(e);
            }
        }
    }

    // Removes every entry of `paneId`, on both stacks, for which `stale(entry)` is true. Another pane's entries are
    // not offered to it, nor is an ended one, which goes by itself. `stale` sees each offered entry once and may update
    // what the caller keeps beside it.
    template <typename Stale> void DropIf(const std::string& paneId, Stale stale) {
        DropFrom(m_undo, paneId, stale);
        DropFrom(m_redo, paneId, stale);
    }

    // True when `paneId` has an entry on `stack` (whatever state its changes are in): the Edit menu's Undo / Redo
    // are on exactly then, and a click on one still saving says so instead of acting.
    bool Has(const std::string& paneId, Stack stack) const {
        const std::vector<Entry>& entries = Entries(stack);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].PaneId == paneId && !entries[i].Ended) {
                return true;
            }
        }
        return false;
    }

    // Entries on the undo stack, and on the redo stack.
    std::size_t Size() const { return m_undo.size(); }
    std::size_t RedoSize() const { return m_redo.size(); }

    // True when `id` can still be taken back or put back, on either stack (the toast's Undo checks before it acts).
    bool Contains(std::uint64_t id) const {
        const Entry* e = Find(id);
        return e != nullptr && !e->Ended;
    }

  private:
    static Stack Other(Stack stack) { return stack == Stack::Undo ? Stack::Redo : Stack::Undo; }

    std::vector<Entry>& Entries(Stack stack) { return stack == Stack::Undo ? m_undo : m_redo; }
    const std::vector<Entry>& Entries(Stack stack) const { return stack == Stack::Undo ? m_undo : m_redo; }

    // The entries of one group are pushed in a row, so a command starts where the group changes.
    static std::size_t CommandCount(const std::vector<Entry>& entries) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            count += (entries[i].GroupId == 0 || i == 0 || entries[i].GroupId != entries[i - 1].GroupId) ? 1 : 0;
        }
        return count;
    }

    // A group goes whole: an undo of what is left of it would restore only some of the columns it changed.
    static void DropOldestCommand(std::vector<Entry>& entries) {
        const std::uint64_t group = entries.front().GroupId;
        std::vector<Entry>::iterator end = entries.begin() + 1;
        while (group != 0 && end != entries.end() && end->GroupId == group) {
            ++end;
        }
        entries.erase(entries.begin(), end);
    }

    static bool IsPending(const Entry& e) {
        for (std::size_t i = 0; i < e.Changes.size(); ++i) {
            if (e.Changes[i].State == ChangeState::Pending) {
                return true;
            }
        }
        return false;
    }

    // Removes the entry at `at` once nothing is left of it: no change, or an ended one with no write under way.
    static void RemoveIfDone(std::vector<Entry>& entries, std::size_t at) {
        if (entries[at].Changes.empty() || (entries[at].Ended && !IsPending(entries[at]))) {
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(at));
        }
    }

    template <typename Stale>
    static void DropFrom(std::vector<Entry>& entries, const std::string& paneId, Stale& stale) {
        for (std::vector<Entry>::iterator e = entries.begin(); e != entries.end();) {
            if (e->PaneId == paneId && !e->Ended && stale(static_cast<const Entry&>(*e))) {
                e = entries.erase(e);
            } else {
                ++e;
            }
        }
    }

    const Entry* Find(std::uint64_t id) const {
        for (std::size_t i = 0; i < m_undo.size(); ++i) {
            if (m_undo[i].Id == id) {
                return &m_undo[i];
            }
        }
        for (std::size_t i = 0; i < m_redo.size(); ++i) {
            if (m_redo[i].Id == id) {
                return &m_redo[i];
            }
        }
        return nullptr;
    }

    bool Locate(std::uint64_t id, std::vector<Entry>*& entries, std::size_t& at) {
        for (std::vector<Entry>* list : {&m_undo, &m_redo}) {
            for (std::size_t i = 0; i < list->size(); ++i) {
                if ((*list)[i].Id == id) {
                    entries = list;
                    at = i;
                    return true;
                }
            }
        }
        return false;
    }

    std::vector<Entry> m_undo; // oldest first
    std::vector<Entry> m_redo; // oldest first
    std::uint64_t m_lastId = 0;
    std::uint64_t m_lastGroup = 0;
    std::uint64_t m_openGroup = 0;
};

// What became of the pane an entry's write went through, by comparing the target latched at edit time with the
// pane's target now. A pane's cache backend key names the tracker site (on Jira, the account too); its backend
// generation changes whenever the pane gets another client.
enum class TargetState {
    Current,  // same tracker, same client: the latched target still applies
    Rebound,  // same tracker, another client (the pane switched away and back, or was rebuilt): latch it again
    Switched, // another tracker or site (or Jira account), or the pane is gone: the entry must not be undone
};

inline TargetState CheckTarget(const std::string& latchedKey, std::uint64_t latchedGeneration,
                               const std::string& paneKey, std::uint64_t paneGeneration) {
    if (latchedKey != paneKey) {
        return TargetState::Switched;
    }
    return latchedGeneration == paneGeneration ? TargetState::Current : TargetState::Rebound;
}

// Binds the latched target of an entry to the pane's new client. The account stays the one the edit was made with, so
// an undo never writes to the account the settings name by now.
template <class TargetT> void Rebind(TargetT& latched, const TargetT& now) {
    std::string account = std::move(latched.QueuedAccount);
    latched = now;
    latched.QueuedAccount = std::move(account);
}

// The inverse edits of an entry, newest change first. Each writes the change's Before values and carries its
// AfterDisplay (the value we wrote) as the ADR-0016 conflict base in BeforeDisplay, so a field someone else changed
// meanwhile reports a conflict instead of being overwritten. Only Landed changes are inverted.
inline std::vector<CellChange> Inverse(const Entry& e) {
    std::vector<CellChange> out;
    for (std::size_t i = e.Changes.size(); i > 0; --i) {
        const CellChange& c = e.Changes[i - 1];
        if (c.State != ChangeState::Landed) {
            continue;
        }
        CellChange inv;
        inv.IssueId = c.IssueId;
        inv.FieldId = c.FieldId;
        inv.Before = c.After;
        inv.After = c.Before;
        inv.BeforeDisplay = c.AfterDisplay;
        inv.AfterDisplay = c.BeforeDisplay;
        out.push_back(std::move(inv));
    }
    return out;
}

} // namespace undo
} // namespace grid
} // namespace smatchet

#endif // SMATCHET_UI_GRID_UNDO_PURE_H
