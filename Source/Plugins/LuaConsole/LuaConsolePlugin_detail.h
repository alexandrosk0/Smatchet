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

/// Appends a byte as `\xHH`.
inline void AppendByteEscape(std::string& text, char c) {
    static const char kHex[] = "0123456789ABCDEF";
    const unsigned byte = static_cast<unsigned char>(c);
    text += "\\x";
    text += kHex[byte >> 4];
    text += kHex[byte & 0x0F];
}

/// The whole script name as an ImGui label, different for every name. ImGui does not show what follows "##", and
/// repeated spaces or control characters are easy to miss: these are shown as `\xHH`, and so is a backslash.
inline std::string ScriptPickerLabel(const std::string& name) {
    std::string label;
    label.reserve(name.size());
    char previous = '\0';
    for (const char c : name) {
        const unsigned byte = static_cast<unsigned char>(c);
        const bool repeated = c == previous && (c == '#' || c == ' ');
        if (repeated || byte < 0x20 || byte == 0x7F || c == '\\') {
            AppendByteEscape(label, c);
        } else {
            label += c;
        }
        previous = c;
    }
    return label;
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
    bool shownAtPress = false; ///< the editor had drawn this text before the button went down (ShownTextTracker)
};

enum class ApproveClick {
    Send,         ///< approve, with the version filled in
    UnsavedEdits, ///< the file is older than the text on screen
    StillLoading, ///< picked, but its text is not loaded yet
    NotShown,     ///< loaded, but the text was not on screen before the button went down
    NotReadable   ///< picked, but the read failed: the editor is blank
};

/// Decides an Approve and run click on `name`. Every state where `name` is picked but its text is not on screen is
/// refused: falling back to the held-back version there would approve bytes the user never saw (#2901).
/// Names match without case, so another file whose name differs only in case is refused in those states too. For a
/// click that is sent, the approve worker asks the file system whether both spellings are one file. `diskSnapshot` is
/// what Save last wrote, copied only when that is the version to approve. No hashing here: this runs on the UI thread.
inline ApproveClick DecideApproveClick(const std::string& name, const ApproveEditorState& editor,
                                       const std::string& diskSnapshot,
                                       smatchet::lua_consent::EditorScriptVersion& outVersion) {
    outVersion = smatchet::lua_consent::EditorScriptVersion();
    const std::string key = smatchet::lua_consent::LuaScriptBasenameKey(name);
    const bool shown = smatchet::lua_consent::LuaScriptBasenameKey(editor.contentName) == key;
    const bool picked = smatchet::lua_consent::LuaScriptBasenameKey(editor.selectedName) == key;
    if (!shown && !picked) {
        return ApproveClick::Send; // NotOpen: the held-back version decides
    }
    if (editor.unsavedEdits) {
        return ApproveClick::UnsavedEdits;
    }
    if (!shown) {
        return editor.loadInFlight ? ApproveClick::StillLoading : ApproveClick::NotReadable;
    }
    if (!editor.shownAtPress) {
        return ApproveClick::NotShown;
    }
    outVersion.ScriptName = editor.contentName;
    if (editor.savedSinceLoad) {
        outVersion.Source = smatchet::lua_consent::EditorScriptVersion::Kind::SavedText;
        outVersion.SavedBytes = diskSnapshot;
    } else {
        outVersion.Source = smatchet::lua_consent::EditorScriptVersion::Kind::LoadedFile;
        outVersion.Sha256 = editor.loadedSha;
    }
    return ApproveClick::Send;
}

/// Length of the well-formed UTF-8 character at `s[i]` (Unicode Standard, table 3-7), or 0 when there is none: a stray
/// or missing continuation byte, an overlong form, a surrogate, or a value past U+10FFFF.
inline size_t Utf8CharLengthAt(const std::string& s, size_t i) {
    const auto at = [&s](size_t k) { return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u; };
    const unsigned lead = at(i);
    if (lead < 0x80) {
        return 1;
    }
    if (lead < 0xC2 || lead > 0xF4) {
        return 0;
    }
    const size_t length = lead < 0xE0 ? 2 : (lead < 0xF0 ? 3 : 4);
    const unsigned secondMin = lead == 0xE0 ? 0xA0 : (lead == 0xF0 ? 0x90 : 0x80);
    const unsigned secondMax = lead == 0xED ? 0x9F : (lead == 0xF4 ? 0x8F : 0xBF);
    if (at(i + 1) < secondMin || at(i + 1) > secondMax) {
        return 0;
    }
    for (size_t k = 2; k < length; ++k) {
        if ((at(i + k) & 0xC0) != 0x80) {
            return 0;
        }
    }
    return length;
}

/// Text to show for the raw bytes of a script. The editor must show all of it, laid out as Lua reads it:
/// - Lua ends a line at "\n", "\r", "\r\n" or "\n\r", but the editor drops every '\r': each is shown as one line break.
/// - The loader skips a first line that starts with '#', and ends it only at '\n' (LuaChunkTextForLoad): a lone '\r' in
///   that line is shown as `\x0D`.
/// - A control character (other than a tab) and a byte that is not valid UTF-8 are not text the editor can draw: shown
///   as `\xHH`, as in a Lua string.
///
/// `outHasEscapes` is set when a byte was shown as an escape. The text is then not the file's content, so it
/// must not be saved over the file.
inline std::string EditorTextForScript(const std::string& raw, bool& outHasEscapes) {
    outHasEscapes = false;
    std::string text;
    text.reserve(raw.size());
    const size_t start = raw.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    const size_t skippedLineEnd =
        start < raw.size() && raw[start] == '#' ? (std::min)(raw.find('\n', start), raw.size()) : 0;
    for (size_t i = 0; i < raw.size();) {
        const bool lineEnd = raw[i] == '\r' || raw[i] == '\n';
        const bool pair = lineEnd && i + 1 < raw.size() && raw[i + 1] == (raw[i] == '\r' ? '\n' : '\r');
        if (lineEnd && (pair || i >= skippedLineEnd)) {
            text += '\n';
            i += pair ? 2 : 1;
            continue;
        }
        const unsigned byte = static_cast<unsigned char>(raw[i]);
        const bool control = (byte < 0x20 && byte != '\t') || byte == 0x7F; // also the '\r' of a skipped first line
        const size_t length = control ? 0 : Utf8CharLengthAt(raw, i);
        if (length == 0) {
            AppendByteEscape(text, raw[i]);
            outHasEscapes = true;
            ++i;
        } else {
            text.append(raw, i, length);
            i += length;
        }
    }
    return text;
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
