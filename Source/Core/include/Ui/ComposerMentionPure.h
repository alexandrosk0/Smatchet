#pragma once

// The decisions behind the composer's people popup (Ui/SmatchetComposerAssist.h): when an `@` opens it, what the
// typed query is, which people are listed and in what order, which keys it takes, when a search may start, what its
// cue row says, and the edit an accepted row makes. Offsets are byte offsets into the box's UTF-8 text.
//
// Header-only and pure: no ImGui, no AppController, no clock. Plan: input-ux-w3-description-templates, S4.

#include "CacheBackendKeyPure.h"
#include "TextMatchPure.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Ui/MarkdownMentionPure.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smatchet {
namespace ui {
namespace composer {

constexpr std::size_t kMaxMentionQueryBytes = 64;
constexpr std::size_t kMaxMentionRows = 8;
/// A live search needs this many query bytes and this long without a keystroke.
constexpr std::size_t kMinMentionSearchBytes = 2;
constexpr double kMentionSearchDebounceSec = 0.220;
/// The session's search results are dropped once they cover more queries than this.
constexpr std::size_t kMaxMentionCacheKeys = 64;

/// The `@query` the caret stands at the end of: bytes [At, End), `@` included.
struct MentionTrigger {
    bool Active = false;
    std::size_t At = 0;
    std::size_t End = 0;
    std::string Query; ///< without the `@`
};

namespace mention_detail {

/// Whether the byte at `at` lies in a fenced block or an inline code span of `text`.
inline bool IsInCode(const std::string& text, std::size_t at) {
    namespace md = smatchet::ui::mention::detail;
    bool inFence = false;
    char fenceChar = 0;
    std::size_t fenceLen = 0;
    std::size_t paragraph = 0; // where the inline scan starts: a code span never crosses a blank line or a fence
    std::size_t line = 0;
    for (;;) {
        const std::size_t end = md::LineEnd(text, line);
        char ch = 0;
        std::size_t n = 0;
        bool breaksParagraph = false;
        if (inFence) {
            if (md::IsFenceLine(text, line, true, ch, n) && ch == fenceChar && n >= fenceLen) {
                inFence = false;
                breaksParagraph = true;
            }
        } else if (md::IsFenceLine(text, line, false, ch, n)) {
            inFence = true;
            fenceChar = ch;
            fenceLen = n;
        } else {
            breaksParagraph = text.find_first_not_of(" \t\r", line) >= end;
        }
        if (at <= end) {
            break; // `at` is on this line
        }
        line = end + 1;
        if (breaksParagraph) {
            paragraph = line;
        }
    }
    if (inFence) {
        return true;
    }
    md::CodeSpanFinder spans(text);
    std::size_t i = paragraph;
    while (i < at) {
        if (text[i] == '\\') {
            i += 2;
            continue;
        }
        if (text[i] != '`') {
            ++i;
            continue;
        }
        const std::size_t n = md::RunLength(text, i, '`');
        const std::size_t close = spans.Close(i, n);
        if (close == std::string::npos) {
            i += n;
            continue;
        }
        if (at < close + n) {
            return true;
        }
        i = close + n;
    }
    return false;
}

inline bool OpensMention(char before) {
    return before == ' ' || before == '\t' || before == '\r' || before == '\n' || before == '(' || before == '[' ||
           before == '"' || before == '\'';
}

} // namespace mention_detail

/// The trigger for a caret at byte `caret`: an `@` at the start of the text or after whitespace or one of `( [ " '`,
/// with at most 64 bytes, one inner space and no newline between it and the caret. `name@host`, code, and the `@`
/// of a token already written do not open the popup.
inline MentionTrigger FindMentionTrigger(const char* buf, std::size_t len, std::size_t caret) {
    MentionTrigger none;
    if (buf == nullptr || caret == 0 || caret > len) {
        return none;
    }
    std::size_t at = caret;
    std::size_t spaces = 0;
    for (;;) {
        if (at == 0 || caret - at > kMaxMentionQueryBytes) {
            return none;
        }
        --at;
        const char c = buf[at];
        if (c == '@') {
            break;
        }
        if (c == '\n' || c == '\r' || c == '\t' || (c == ' ' && ++spaces > 1)) {
            return none;
        }
    }
    if (at > 0 && !mention_detail::OpensMention(buf[at - 1])) {
        return none;
    }
    if (at + 1 < caret && buf[at + 1] == ' ') {
        return none; // "@ " is an at sign, not a name
    }
    const std::string text(buf, len);
    std::string plain;
    std::size_t tokenEnd = 0;
    if (at > 0 && smatchet::ui::mention::detail::MatchToken(text, at - 1, plain, tokenEnd)) {
        return none;
    }
    if (mention_detail::IsInCode(text, at)) {
        return none;
    }
    MentionTrigger t;
    t.Active = true;
    t.At = at;
    t.End = caret;
    t.Query = text.substr(at + 1, caret - at - 1);
    return t;
}

struct MentionCandidate {
    std::string AccountId;
    std::string DisplayName;
};

/// Whether `u` may be offered: a person (not an app or a portal customer) with a name and an id a token can carry.
inline bool IsMentionable(const TrackerUser& u) {
    return !u.DisplayName.empty() && u.AccountType != "app" && u.AccountType != "customer" &&
           smatchet::ui::mention::IsValidMentionId(u.AccountId);
}

/// The people listed for `query`, best first, at most kMaxMentionRows. Saved and found people are ranked together by
/// name, one row per account id. A person the tracker found by something other than the name (the query matched an
/// email, say) follows the named ones, in the tracker's order.
inline std::vector<MentionCandidate> RankMentionCandidates(const std::string& query,
                                                           const std::vector<TrackerUser>& roster,
                                                           const std::vector<TrackerUser>* found,
                                                           textmatch::Scratch& scratch) {
    struct Ranked {
        const TrackerUser* User;
        textmatch::Result Match;
    };
    const textmatch::Query q = textmatch::MakeQuery(query);
    std::vector<Ranked> ranked;
    std::vector<const TrackerUser*> unnamed;
    std::unordered_set<std::string> seen;
    bool anyExact = false;
    const auto consider = [&](const TrackerUser& u, bool fromSearch) {
        if (!IsMentionable(u)) {
            return;
        }
        const textmatch::Result m =
            textmatch::Match(q, u.DisplayName.data(), u.DisplayName.size(), textmatch::Mode::Fuzzy, scratch);
        if ((!m.Matched() && !fromSearch) || !seen.insert(u.AccountId).second) {
            return;
        }
        if (m.Matched()) {
            anyExact = anyExact || m.Substring;
            ranked.push_back(Ranked{&u, m});
        } else {
            unnamed.push_back(&u);
        }
    };
    for (const TrackerUser& u : roster) {
        consider(u, false);
    }
    if (found != nullptr) {
        for (const TrackerUser& u : *found) {
            consider(u, true);
        }
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        return textmatch::RankKey(a.Match) > textmatch::RankKey(b.Match);
    });
    std::vector<MentionCandidate> rows;
    for (const Ranked& r : ranked) {
        if (rows.size() >= kMaxMentionRows) {
            return rows;
        }
        if (textmatch::RowListed(r.Match, anyExact)) {
            rows.push_back(MentionCandidate{r.User->AccountId, r.User->DisplayName});
        }
    }
    for (const TrackerUser* u : unnamed) {
        if (rows.size() >= kMaxMentionRows) {
            break;
        }
        rows.push_back(MentionCandidate{u->AccountId, u->DisplayName});
    }
    return rows;
}

/// The keys the popup takes from the box and its host this frame.
struct MentionKeyClaim {
    bool Escape = false;
    bool Rows = false; ///< Up, Down, Enter, keypad Enter and Tab
};

/// Esc whenever the popup is open, also with a modifier still down from typing the `@` (both hosts read Esc that way);
/// the row keys only when there is a row to act on and no modifier is held, so Enter still types a new line with no
/// rows, and Ctrl+Enter and Shift+Enter are never taken.
inline MentionKeyClaim DecideMentionKeys(bool popupOpen, std::size_t rowCount, bool modifierHeld) {
    MentionKeyClaim claim;
    claim.Escape = popupOpen;
    claim.Rows = popupOpen && !modifierHeld && rowCount > 0;
    return claim;
}

/// The highlighted row after `delta` steps, wrapping at both ends.
inline std::size_t MoveMentionHighlight(std::size_t current, int delta, std::size_t rowCount) {
    if (rowCount == 0) {
        return 0;
    }
    const long long n = static_cast<long long>(rowCount);
    const long long next = (static_cast<long long>((std::min)(current, rowCount - 1)) + delta) % n;
    return static_cast<std::size_t>(next < 0 ? next + n : next);
}

/// One search answer's key. The backend is part of it, so people of one site are never listed for another, and an
/// answer for an older query is stored under that query and never shown for the current one.
inline std::string MentionSearchKey(const std::string& backendKey, const std::string& query) {
    const std::size_t end = query.find_last_not_of(' ');
    return backendKey + "\n" + textmatch::FoldCopy(end == std::string::npos ? std::string() : query.substr(0, end + 1));
}

/// Whether a search for the current query may start: long enough, settled, and none running. Connectivity and the
/// failure backoff are KeyedLookupCache::TryBeginFetch's decision.
inline bool MentionSearchDue(std::size_t queryBytes, double secondsSinceEdit, bool searchRunning) {
    return queryBytes >= kMinMentionSearchBytes && secondsSinceEdit >= kMentionSearchDebounceSec && !searchRunning;
}

enum class MentionCue {
    None,
    Searching,    ///< a live answer is on its way
    SavedOnly,    ///< offline: the rows are the saved people
    SearchFailed, ///< the last search failed: the rows, if any, are the saved people
    NoSavedMatch, ///< offline, and nobody saved matches
    NothingSaved, ///< offline, and no people list was ever saved
    KeepTyping,   ///< too short to search and nobody saved matches
    NoMatch,      ///< a live answer: nobody
};

struct MentionCueInputs {
    bool HasRows = false;
    bool RosterEmpty = true;
    bool Offline = false;
    bool QuerySearchable = false;
    bool AnswerLive = false;
    bool SearchFailed = false;
};

/// What the cue row says. "No match" is said only of a live answer (Pillar 6).
inline MentionCue DecideMentionCue(const MentionCueInputs& in) {
    if (in.Offline) {
        if (in.HasRows) {
            return MentionCue::SavedOnly;
        }
        return in.RosterEmpty ? MentionCue::NothingSaved : MentionCue::NoSavedMatch;
    }
    if (!in.QuerySearchable) {
        return in.HasRows ? MentionCue::None : MentionCue::KeepTyping;
    }
    if (in.SearchFailed) {
        return MentionCue::SearchFailed;
    }
    if (!in.AnswerLive) {
        return MentionCue::Searching;
    }
    return in.HasRows ? MentionCue::None : MentionCue::NoMatch;
}

/// The edit an accepted row makes: bytes [Begin, End) of the box, which must still read `Expected`, become `Text`.
struct MentionSplice {
    bool Pending = false;
    std::size_t Begin = 0;
    std::size_t End = 0;
    std::string Expected;
    std::string Text;
};

/// The token for `who` plus one space, over the trigger's `@query`. Not pending when no token can be built.
inline MentionSplice MakeMentionSplice(const MentionTrigger& t, const MentionCandidate& who) {
    MentionSplice s;
    const std::string token = smatchet::ui::mention::FormatMentionToken(who.DisplayName, who.AccountId);
    if (!t.Active || token.empty()) {
        return s;
    }
    s.Pending = true;
    s.Begin = t.At;
    s.End = t.End;
    s.Expected = "@" + t.Query;
    s.Text = token + " ";
    return s;
}

/// Whether the splice still applies to the text it was made from.
inline bool MentionSpliceMatches(const MentionSplice& s, const char* buf, std::size_t len) {
    return s.Pending && buf != nullptr && s.Begin <= s.End && s.End <= len && s.End - s.Begin == s.Expected.size() &&
           std::memcmp(buf + s.Begin, s.Expected.data(), s.Expected.size()) == 0;
}

/// Whether the text still fits a box of `bufSize` bytes (NUL included) after the splice.
inline bool MentionSpliceFits(const MentionSplice& s, std::size_t len, std::size_t bufSize) {
    return s.Begin <= s.End && s.End <= len && len - (s.End - s.Begin) + s.Text.size() < bufSize;
}

/// The text a composer hands to a create or a post. Tokens go out as tokens only to the site whose people were
/// listed (`latchedKey`) and only when it turns them into mentions; otherwise they become plain `@Name`. A Jira send
/// reaches the active site (`activeJiraKey`), which a pane's key lags after a site switch until it has synced.
inline std::string MentionTextForSend(const std::string& text, bool mentionsSupported, const std::string& latchedKey,
                                      const std::string& sendKey, const std::string& activeJiraKey) {
    if (mentionsSupported && !latchedKey.empty() && latchedKey == sendKey &&
        !smatchet::cache_keys::IsOffActiveJiraSite(sendKey, activeJiraKey)) {
        return text;
    }
    return smatchet::ui::mention::DowngradeMentionTokens(text);
}

/// Stored text put into a box of the pane `paneKey`: its tokens stay only when it was written for that same pane
/// (`sourceKey`, empty = not known). The box latches the pane it opens on, so this is the only place that can tell.
inline std::string MentionTextFromStore(const std::string& text, const std::string& sourceKey,
                                        const std::string& paneKey) {
    return !sourceKey.empty() && sourceKey == paneKey ? text : smatchet::ui::mention::DowngradeMentionTokens(text);
}

} // namespace composer
} // namespace ui
} // namespace smatchet
