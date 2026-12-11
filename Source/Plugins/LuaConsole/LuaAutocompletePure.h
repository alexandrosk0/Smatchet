#pragma once

// Pure (ImGui-free) logic of the Lua console's autocomplete popup (audit #105), so it is bucket-A
// unit-testable: when the popup opens by itself, how candidates are ranked, and what each key does while
// it is open. Header-only and C++14, like LuaConsolePlugin_detail.h. The plugin owns the drawing, the
// editor text and the key plumbing; nothing here reads a global or the clock (the caller passes `now`).

#include "TextMatchPure.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace lua_console_ac {

/// Identifier characters before the caret needed before the popup opens by itself.
constexpr std::size_t kAutoOpenMinChars = 2;
/// Seconds without a keystroke before the popup opens by itself (the popup must not flicker mid-word).
constexpr double kAutoOpenDebounceSeconds = 0.15;
/// Most rows ever listed. The candidate set is ~100 names; the cap bounds the work and the popup height.
constexpr std::size_t kMaxListedRows = 200;
/// Rows visible at once before the popup scrolls.
constexpr int kVisibleRows = 10;

/// ASCII letter, digit or underscore: what a Lua name is made of.
inline bool IsIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/// True when `c` is an ASCII decimal digit.
inline bool IsDigitChar(char c) { return c >= '0' && c <= '9'; }

/// The word that ends `lineBeforeCaret` (the line's text up to the caret): its whole trailing run of
/// identifier characters. Empty when the caret is not at the end of a word, which includes a caret after
/// '.', '(' or a space. A run that starts with a digit (`12`, `0xpc`) is returned as is, not trimmed to its
/// letters: it is part of a number, not a name, and IsNamePrefix() rejects it so Advance() keeps the popup
/// shut there.
inline std::string IdentifierPrefixBeforeCaret(const std::string& lineBeforeCaret) {
    std::size_t start = lineBeforeCaret.size();
    while (start > 0 && IsIdentChar(lineBeforeCaret[start - 1])) {
        --start;
    }
    return lineBeforeCaret.substr(start);
}

/// True when `prefix` can begin a Lua name: empty (a name may start here) or not starting with a digit.
inline bool IsNamePrefix(const std::string& prefix) { return prefix.empty() || !IsDigitChar(prefix[0]); }

/// True when `prefix` is long enough for the popup to open by itself.
inline bool IsAutoOpenPrefix(const std::string& prefix) { return prefix.size() >= kAutoOpenMinChars; }

/// Candidates that match `prefix`, best first, at most kMaxListedRows. Uses the shared matcher
/// (TextMatchPure.h): case-insensitive, letters in order may skip letters ("tstr" finds "tostring"), a
/// candidate that holds the prefix as written outranks any that needed letters in order, and when any
/// candidate holds it as written only those are listed. Ties sort by name, so the order never changes
/// between frames. A candidate equal to the prefix is left out (accepting it would change nothing). An empty
/// prefix lists everything, by name. `candidates` need not be sorted or unique; duplicates are listed once.
inline std::vector<std::string> RankCandidates(const std::string& prefix, const std::vector<std::string>& candidates) {
    std::vector<std::string> sorted;
    sorted.reserve(candidates.size());
    for (const std::string& c : candidates) {
        if (!c.empty() && c != prefix) {
            sorted.push_back(c);
        }
    }
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    if (prefix.empty()) {
        if (sorted.size() > kMaxListedRows) {
            sorted.resize(kMaxListedRows);
        }
        return sorted;
    }

    const smatchet::textmatch::Query query = smatchet::textmatch::MakeQuery(prefix);
    if (query.Empty()) {
        return std::vector<std::string>();
    }
    smatchet::textmatch::Scratch scratch;
    struct Row {
        long long rank;
        bool substring;
        const std::string* name;
    };
    std::vector<Row> rows;
    bool anyExact = false;
    for (const std::string& c : sorted) {
        const smatchet::textmatch::Result r =
            smatchet::textmatch::Match(query, c.data(), c.size(), smatchet::textmatch::Mode::Fuzzy, scratch);
        if (!r.Matched()) {
            continue;
        }
        anyExact = anyExact || r.Substring;
        rows.push_back(Row{smatchet::textmatch::RankKey(r), r.Substring, &c});
    }
    // `sorted` is by name, and stable_sort keeps it for equal ranks.
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.rank > b.rank; });
    std::vector<std::string> out;
    for (const Row& row : rows) {
        if (out.size() >= kMaxListedRows) {
            break;
        }
        if (row.substring || !anyExact) {
            out.push_back(*row.name);
        }
    }
    return out;
}

/// Open/close state of the popup, advanced once a frame by Advance().
struct PopupState {
    bool open = false;        ///< the popup is up (it draws nothing while it has no rows and was not asked for)
    bool manual = false;      ///< opened with Ctrl+Space: stays up for an empty or short prefix
    bool pendingAuto = false; ///< typed since the last decision: open once the debounce has passed
    bool dismissed = false;   ///< Esc or an accepted row closed it: stay shut until the word ends or the caret moves
    double typedAt = 0.0;     ///< `now` of the last keystroke
    int selected = 0;         ///< highlighted row
    bool navigated = false;   ///< the user moved the highlight with Up/Down (Enter accepts only then)
    std::string lastPrefix;   ///< the prefix `selected` belongs to
};

/// What the caller saw this frame.
struct FrameInput {
    std::string prefix;          ///< IdentifierPrefixBeforeCaret of the editor
    bool textChanged = false;    ///< the user edited the text (not a script load)
    bool caretMovedOnly = false; ///< the caret moved with no edit: arrows, a click
    bool manualRequest = false;  ///< Ctrl+Space
    bool editorFocused = false;
    double now = 0.0;
};

inline void Close(PopupState& s) {
    s.open = false;
    s.manual = false;
    s.pendingAuto = false;
    s.selected = 0;
    s.navigated = false;
}

/// Esc, or a row accepted: closes the popup and keeps it shut while the user keeps typing this word (until
/// the word ends or the caret is moved).
inline void Dismiss(PopupState& s) {
    Close(s);
    s.dismissed = true;
}

/// Advances the open/close state by one frame. Never opens without typing (or Ctrl+Space), so loading a
/// script or clicking into a word does not pop a list up.
inline void Advance(PopupState& s, const FrameInput& in) {
    if (!in.editorFocused || !IsNamePrefix(in.prefix)) {
        Close(s);
        s.dismissed = false;
        return;
    }
    if (in.manualRequest) {
        s.open = true;
        s.manual = true;
        s.pendingAuto = false;
        s.dismissed = false;
        if (in.prefix != s.lastPrefix) {
            s.selected = 0;
            s.navigated = false;
            s.lastPrefix = in.prefix;
        }
        return;
    }
    if (in.caretMovedOnly) {
        // The caret left the dismissed word (or moved within it): typing may open the popup again.
        Close(s);
        s.dismissed = false;
        return;
    }
    const bool autoPrefix = IsAutoOpenPrefix(in.prefix);
    if (s.open) {
        if (!s.manual && !autoPrefix) {
            Close(s);
            s.dismissed = false;
        } else if (in.prefix != s.lastPrefix) {
            s.selected = 0;
            s.navigated = false;
            s.lastPrefix = in.prefix;
        }
        return;
    }
    if (!autoPrefix) {
        s.pendingAuto = false;
        s.dismissed = false;
        return;
    }
    if (in.textChanged && !s.dismissed) {
        s.pendingAuto = true;
        s.typedAt = in.now;
    }
    if (s.pendingAuto && in.now - s.typedAt >= kAutoOpenDebounceSeconds) {
        s.open = true;
        s.manual = false;
        s.pendingAuto = false;
        s.selected = 0;
        s.navigated = false;
        s.lastPrefix = in.prefix;
    }
}

/// Keys pressed this frame, with no Ctrl or Alt held (and Tab only without Shift).
struct KeyInput {
    bool up = false;
    bool down = false;
    bool tab = false;
    bool enter = false;
    bool esc = false;
};

enum class KeyAction { None, Move, Accept, Dismiss };

struct KeyOutcome {
    KeyAction action = KeyAction::None;
    int selected = 0; ///< the highlight after the keys (the row to insert for Accept)
    bool navigated = false;
    bool consumeKeys = false; ///< the editor must not see these keys
};

/// What the keys do to a popup that lists `rowCount` rows with row `selected` highlighted. Down and Up move
/// the highlight and wrap; Tab accepts the highlighted row; Enter accepts it only after the user moved the
/// highlight (a plain Enter still starts a new line); Esc dismisses. With no rows only Esc is used. A stale
/// `selected` is clamped first.
inline KeyOutcome ResolveKeys(int rowCount, int selected, bool navigated, const KeyInput& k) {
    KeyOutcome out;
    out.selected = rowCount > 0 ? (std::max)(0, (std::min)(selected, rowCount - 1)) : 0;
    out.navigated = navigated;
    if (k.esc) {
        out.action = KeyAction::Dismiss;
        out.consumeKeys = true;
        return out;
    }
    if (rowCount <= 0) {
        return out;
    }
    if (k.down != k.up) {
        out.selected = k.down ? (out.selected + 1) % rowCount : (out.selected + rowCount - 1) % rowCount;
        out.navigated = true;
        out.action = KeyAction::Move;
        out.consumeKeys = true;
    } else if (k.tab || (k.enter && navigated)) {
        out.action = KeyAction::Accept;
        out.consumeKeys = true;
    }
    return out;
}

} // namespace lua_console_ac
