#pragma once

// Pure (ImGui-free) helpers extracted from LuaConsolePlugin::OnDraw so they are
// bucket-A unit-testable without an ImGui context. Header-only inline functions
// keep the plugin a single translation unit while still being linkable from the
// test target. Each helper's own comment says what it reads and returns.
// CollectPaneSelectedTicketIds takes the GridPane itself and maps its selected
// shown rows through the pane's filtered rows.

#include "GridPane.h"
#include "LuaScriptConsent.h"

#include <algorithm>
#include <fstream>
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

/// True when two script names mean the same file. Windows and macOS ignore case in file names; elsewhere `m.lua` and
/// `M.lua` are two files, so the text shown for one says nothing about the other. (On a Linux mount that ignores case
/// the other spelling counts as not open, and only its held-back version can be approved.)
inline bool SameScriptFile(const std::string& a, const std::string& b) {
#if defined(_WIN32) || defined(__APPLE__)
    return smatchet::lua_consent::LuaScriptBasenameKey(a) == smatchet::lua_consent::LuaScriptBasenameKey(b);
#else
    return a == b;
#endif
}

/// Replaces the file with `content`. True only when every byte was handed to the system: a full disk can show up as
/// late as the flush in close(), and the caller records a true result as the text on disk.
inline bool WriteFileAll(const std::string& path, const std::string& content, std::string& err) {
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    if (!o) {
        err = "Could not write: " + path;
        return false;
    }
    o << content;
    o.close();
    if (o.fail()) {
        err = "Write failed (disk full or I/O error): " + path;
        return false;
    }
    return true;
}

/// What the plugin knows about its editor when the user clicks Approve and run.
struct ApproveEditorState {
    std::string selectedName;    ///< the script picked in the File list
    std::string contentName;     ///< provenance of the editor text (see above); empty while it is blank
    std::string loadedSha;       ///< fingerprint of the raw bytes of the last load; empty when no file was read
    bool savedSinceLoad = false; ///< the editor wrote the file since that load
    bool unsavedEdits = false;
    bool loadInFlight = false;
};

enum class ApproveClick {
    Send,         ///< approve, with the version filled in
    UnsavedEdits, ///< the file is older than the text on screen
    StillLoading, ///< picked, but the editor is blank until the read lands
    NotReadable   ///< picked, but the read failed: the editor is blank
};

/// Decides an Approve and run click on `name`. Every state where `name` is picked but its text is not on screen is
/// refused: falling back to the held-back version there would approve bytes the user never saw (#2901).
/// A file listed under two spellings (see SameScriptFile) counts as open under both. `diskSnapshot` is what
/// Save last wrote, copied only when that is the version to approve. No hashing here: this runs on the UI thread.
inline ApproveClick DecideApproveClick(const std::string& name, const ApproveEditorState& editor,
                                       const std::string& diskSnapshot,
                                       smatchet::lua_consent::EditorScriptVersion& outVersion) {
    outVersion = smatchet::lua_consent::EditorScriptVersion();
    const bool shown = SameScriptFile(editor.contentName, name);
    const bool picked = SameScriptFile(editor.selectedName, name);
    if (!shown && !picked) {
        return ApproveClick::Send; // NotOpen: the held-back version decides
    }
    if (editor.unsavedEdits) {
        return ApproveClick::UnsavedEdits;
    }
    if (!shown) {
        return editor.loadInFlight ? ApproveClick::StillLoading : ApproveClick::NotReadable;
    }
    if (editor.savedSinceLoad) {
        outVersion.Source = smatchet::lua_consent::EditorScriptVersion::Kind::SavedText;
        outVersion.SavedBytes = diskSnapshot;
    } else {
        outVersion.Source = smatchet::lua_consent::EditorScriptVersion::Kind::LoadedFile;
        outVersion.Sha256 = editor.loadedSha;
    }
    return ApproveClick::Send;
}

/// Text to show for the raw bytes of a script. The editor drops every '\r', but Lua ends a line (and a comment) at a
/// lone one, so `-- note\r<code>` would show as a single comment while <code> runs. Show that '\r' as a line break.
/// Lua reads "\r\n" and "\n\r" as one line end each, and so does the editor: those pairs stay as they are.
inline std::string EditorTextForScript(std::string raw) {
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\r' && raw[i] != '\n') {
            continue;
        }
        const char other = raw[i] == '\r' ? '\n' : '\r';
        if (i + 1 < raw.size() && raw[i + 1] == other) {
            ++i; // a pair: one line end
        } else {
            raw[i] = '\n';
        }
    }
    return raw;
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
