#pragma once

// Pure (ImGui-free) helpers extracted from LuaConsolePlugin::OnDraw so they are
// bucket-A unit-testable without an ImGui context. Header-only inline functions
// keep the plugin a single translation unit while still being linkable from the
// test target. Each helper's own comment says what it reads and returns.
// CollectPaneSelectedTicketIds takes the GridPane itself and maps its selected
// shown rows through the pane's filtered rows.

#include "GridPane.h"
#include "PendingActionTypes.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace lua_console_detail {

/// Map selected grid rows to a sorted, de-duplicated list of ticket ids.
/// `rows` are the explicitly-selected row indices (any iterable int container —
/// the caller passes a `std::set<int>`); when `rectActive` is set the inclusive
/// `[rectMinRow, rectMaxRow]` range is also included. Each row indexes
/// `sortedIndices`, whose value indexes `ticketIds`. Out-of-range rows and
/// indices are skipped (matches the original bounds guards).
template <typename RowContainer>
inline std::vector<std::string> CollectSelectedTicketIds(const RowContainer& rows, bool rectActive, int rectMinRow,
                                                         int rectMaxRow, const std::vector<size_t>& sortedIndices,
                                                         const std::vector<std::string>& ticketIds) {
    std::vector<std::string> selectedIds;
    const auto addRow = [&](int r) {
        if (r >= 0 && static_cast<size_t>(r) < sortedIndices.size()) {
            const size_t originalIdx = sortedIndices[static_cast<size_t>(r)];
            if (originalIdx < ticketIds.size()) {
                selectedIds.push_back(ticketIds[originalIdx]);
            }
        }
    };
    for (int r : rows) {
        addRow(r);
    }
    if (rectActive) {
        for (int r = rectMinRow; r <= rectMaxRow; ++r) {
            addRow(r);
        }
    }
    std::sort(selectedIds.begin(), selectedIds.end());
    selectedIds.erase(std::unique(selectedIds.begin(), selectedIds.end()), selectedIds.end());
    return selectedIds;
}

/// Issue ids of the rows selected in `pane`: the key-column row picks plus the member rows of the cell range
/// (a range a re-sort split is not its bounding box, hence RectContains). Selection rows are SHOWN-row
/// indices, positions in `pane.filteredIndices` (the rows the grid draws once the search box and hide-parents
/// dropped some), so they map through that vector and never through `cachedSortedIndices` (#2499). Its values
/// index `pane.ticketsSnapshot`, the snapshot the pane drew. No shown rows or no snapshot: nothing is selected.
inline std::vector<std::string> CollectPaneSelectedTicketIds(const GridPane& pane) {
    const GridRectSelection& rectSel = pane.gridState.RectSel;
    std::set<int> selectedRows = rectSel.Rows;
    if (rectSel.Active) {
        for (int r = rectSel.MinRow(); r <= rectSel.MaxRow(); ++r) {
            if (rectSel.RectContains(r, rectSel.MinCol())) {
                selectedRows.insert(r);
            }
        }
    }
    std::vector<std::string> ticketIds;
    if (pane.ticketsSnapshot) {
        ticketIds.reserve(pane.ticketsSnapshot->size());
        for (const CachedTicket& t : *pane.ticketsSnapshot) {
            ticketIds.push_back(t.id);
        }
    }
    return CollectSelectedTicketIds(selectedRows, false, 0, -1, pane.filteredIndices, ticketIds);
}

/// Resolve the display index of a tracked selection (identified by its script
/// name/path) within the freshly refreshed, re-sorted script list. Returns the
/// matching index, or -1 when the tracked name is empty or no longer present in
/// the list (e.g. a background rescan dropped a file). Callers treat -1 as
/// "no valid selection" and must NOT fall through to a stale integer index --
/// doing so overwrote whichever unrelated file happened to sit at that index
/// after a re-sort (DR11 silent data loss). Tracking identity by name keeps the
/// selection anchored to the same file across insert/delete/reorder.
inline int ResolveSelectedScriptIndex(const std::vector<std::string>& scriptList, const std::string& selectedName) {
    if (selectedName.empty()) {
        return -1;
    }
    const auto it = std::find(scriptList.begin(), scriptList.end(), selectedName);
    if (it == scriptList.end()) {
        return -1;
    }
    return static_cast<int>(it - scriptList.begin());
}

/// True when the editor buffer is the buffer that was actually loaded FOR `selectedName`, and may
/// therefore be written back to it. `editorContentName` is the buffer's PROVENANCE — the name whose
/// read landed in the editor — and is empty whenever the editor holds the blank placeholder that
/// `StartLoadSelectedScriptIntoEditor` installs for an in-flight read.
/// The two can diverge with no read in flight and no refusal latched, which is #2042: a read result
/// dropped by `PollScriptLoad`'s name-mismatch bail leaves the editor blank, and a later
/// `SyncSelectionToList` auto-selects an unrelated script — so Save would truncate a real file with
/// a buffer that never loaded. This is a POSITIVE check rather than one more negative guard: the
/// refusal-reason guards each cover one known way a load can fail to land, whereas this covers
/// every way at once. Distinct from DR11 (`ResolveSelectedScriptIndex` above), which keeps the
/// SELECTION anchored to a file across a re-sort; this keeps the BUFFER anchored to the selection.
inline bool EditorBufferMatchesSelection(const std::string& editorContentName, const std::string& selectedName) {
    if (editorContentName.empty() || selectedName.empty()) {
        return false; // nothing loaded, or nothing targeted — never write
    }
    return editorContentName == selectedName;
}

/// The selection after a scan of the Scripts folder produced `scriptList`. A name that is still listed stays. One that
/// is not stays too while the editor holds its text: a scan can miss a file (a share that hiccups, an editor that
/// replaces the file by delete and rename), and moving the selection away would leave that text with no name to save it
/// under. Otherwise nothing selected becomes the first entry, and a vanished script becomes nothing, never another
/// file.
inline std::string SelectionAfterScan(const std::vector<std::string>& scriptList, const std::string& selectedName,
                                      const std::string& editorContentName) {
    if (ResolveSelectedScriptIndex(scriptList, selectedName) >= 0 ||
        EditorBufferMatchesSelection(editorContentName, selectedName)) {
        return selectedName;
    }
    return (selectedName.empty() && !scriptList.empty()) ? scriptList.front() : std::string();
}

/// What the editor text is as a file. TextEditor::GetText ends every line with a line break, the last one too, so
/// writing it as is would add an empty line to the file on every save (and change bytes the user had approved).
inline std::string EditorTextAsFile(std::string editorText) {
    if (!editorText.empty() && editorText.back() == '\n') {
        editorText.pop_back();
    }
    return editorText;
}

/// The file text as the editor shows it, with one '\n' per line end. TextEditor would drop a carriage return without a
/// trace, while Lua ends a line at one that stands alone: code after it would run without being seen.
inline std::string FileTextAsEditorText(const std::string& bytes) {
    std::string text;
    text.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (bytes[i] != '\r') {
            text.push_back(bytes[i]);
            continue;
        }
        text.push_back('\n');
        if (i + 1 < bytes.size() && bytes[i + 1] == '\n') {
            ++i;
        }
    }
    return text;
}

/// True when the editor still holds the text that was just saved, so showing another script loses nothing.
inline bool MayReplaceEditorText(const std::string& editorText, const std::string& savedText) {
    return editorText == savedText;
}

/// What the script file looked like when a Save or a Run compared it with the editor.
struct ScriptDiskView {
    bool Missing = false;            ///< no such file
    bool Unreadable = false;         ///< a file is there, but it could not be read (or is over the size cap)
    bool IsLoadedVersion = false;    ///< the bytes the editor loaded or last wrote
    bool IsEditorText = false;       ///< the text the editor holds now
    bool IsConfirmedVersion = false; ///< the changed version the user already agreed to overwrite
};

enum class ScriptSyncStep {
    Keep,         ///< the file already holds the editor text: write nothing
    Write,        ///< write the editor text
    TakeDisk,     ///< the file is newer and the editor has no edits: show the file
    AskOverwrite, ///< both changed: the user decides
    Refuse        ///< the file cannot be compared, so it is not touched
};

/// Save and Run bring the file and the editor together first. A file changed by another program is never written over
/// unless the user agreed to lose exactly that version.
inline ScriptSyncStep DecideScriptSync(const ScriptDiskView& disk, bool editorHasEdits) {
    if (disk.Unreadable) {
        return ScriptSyncStep::Refuse;
    }
    if (disk.Missing) {
        return ScriptSyncStep::Write;
    }
    if (disk.IsEditorText) {
        return ScriptSyncStep::Keep;
    }
    if (disk.IsLoadedVersion) {
        return editorHasEdits ? ScriptSyncStep::Write : ScriptSyncStep::Keep;
    }
    if (!editorHasEdits) {
        return ScriptSyncStep::TakeDisk;
    }
    return disk.IsConfirmedVersion ? ScriptSyncStep::Write : ScriptSyncStep::AskOverwrite;
}

/// Join action names into the wrapped display string shown under the run row.
inline std::string JoinRegisteredActionNames(const std::vector<std::string>& names) {
    std::string joined;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) {
            joined += ", ";
        }
        joined += names[i];
    }
    return joined;
}

} // namespace lua_console_detail

/// Outcome of an off-thread script read.
/// Only `NotFound` (no file at that path) may seed the "-- New file" stub and arm Save.
/// `ReadFailed` means a real file is there and we could not read it — a share violation, an AV
/// or indexer holding the handle, an ACL denial, a network-share hiccup, or a truncated read —
/// and stubbing over that is exactly the #2042 data loss (Save then truncates the real script).
enum class LuaScriptReadStatus { Ok, NotFound, ReadFailed, TooLarge };

/// What to do once the script file holds the text to save or run.
enum class ScriptFollowUp { Save, RunHooks, RunOnSelection, RunInBackground, RunHere, SwitchScript };

/// One Save or Run: the editor text is compared with the file and written on a worker (no file I/O on the render
/// thread), then `Then` happens on the UI thread. Everything the follow-up needs is captured at the click, because the
/// selection, the grid or the focused pane can change before the file is ready.
struct ScriptSyncRequest {
    std::string Name;
    std::string Path;
    std::string EditorText;           ///< as TextEditor returned it: the text the editor is clean against afterwards
    std::string LoadedFingerprint;    ///< of the bytes the editor loaded or last wrote; empty for a new file
    std::string OverwriteFingerprint; ///< of the changed version the user agreed to overwrite; empty otherwise
    bool EditorHasEdits = false;
    ScriptFollowUp Then = ScriptFollowUp::Save;
    std::string SwitchTo;                 ///< SwitchScript only
    std::vector<std::string> SelectedIds; ///< RunOnSelection only
    PendingActionTarget Target;           ///< RunOnSelection only: the pane SelectedIds came from
    std::string FileBytes;                ///< RunHooks only, filled in afterwards: what the file holds now
};

struct ScriptSyncResult {
    lua_console_detail::ScriptSyncStep Step = lua_console_detail::ScriptSyncStep::Refuse;
    std::string DiskText;        ///< TakeDisk only
    std::string DiskFingerprint; ///< of the bytes the file holds now; empty when unknown
    std::string FileBytes;       ///< those bytes, for ScriptFollowUp::RunHooks only
    std::string Error;           ///< Refuse only
};
