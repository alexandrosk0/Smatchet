#pragma once

// GridSearchInputClassifier — pure, header-only classifier for the grid header's
// search box (formerly the global omnibox; the two search inputs were merged into
// the per-pane box, see docs/plans). Given what the user typed plus the pane's
// backend, it decides which of three actions Enter should drive:
//   * TicketKey    — a bare issue key for the active backend ("PROJ-123",
//                    "owner/repo#42"); Enter jumps to that ticket.
//   * Jql          — a structured filter query (operators / grouping / field:value
//                    / ORDER BY); Enter replaces the pane's view query.
//   * TitleSearch  — plain words; Enter (and every keystroke) filters the pane's
//                    loaded rows.

// The classification ALSO gates the live row filter (see AppliesAsRowFilter): plain
// words and a ticket key are matched against the loaded rows as they are typed, a
// structured query never is. A half-typed query — or a query still sitting in the
// box after its Enter re-ran the view — must not be matched as a substring against
// the rows it just fetched, which would blank the grid.

// No ImGui / no session state / no I/O — bucket-A testable in isolation
// (tests/Core/GridSearchInputClassifier.test.cpp). Ticket-key shape detection reuses
// the single-source backend helpers (ExtractIssueKeyPrefix for Jira keys,
// ParseGitHubIssueKey for GitHub keys) so the search box never re-implements key
// validation.

#include "GitHubClientHelpers.h"
#include "ProjectResolver.h"
#include "StringUtil.h"
#include "TrackerFieldValueParseExplain.h"

#include <cctype>
#include <string>

namespace smatchet {
namespace gridsearch {

/// The three actions the grid search box's Enter can drive. Defaults to TitleSearch
/// — the safest fallback (a plain substring filter never mutates a saved view or
/// opens a browser tab).
enum class GridSearchInputKind { Jql, TicketKey, TitleSearch };

/// Which backend the pane is bound to. Mirrors the shipped backends
/// (DefaultTrackerBackendFactory); ticket-key detection, the query dialect and the
/// Jira-only account-id rewrite branch on it. Unknown / empty keys default to Jira to
/// match the factory's Jira-default.
enum class GridSearchBackend { Jira, Plane, GitHub, Linear };

/// Map a `GridPane::backendKey` (ConfigManager::NormalizeViewsBackendKey output:
/// "Jira" / "Plane" / "GitHub" / "Linear") to the enum, case-insensitively. Unknown /
/// empty → Jira (matches DefaultTrackerBackendFactory's fallback so a stale key still
/// classifies sensibly). Pure.
inline GridSearchBackend GridSearchBackendFromKey(const std::string& backendKey) {
    const std::string lower = ToLowerAsciiCopy(backendKey);
    if (lower == "plane") {
        return GridSearchBackend::Plane;
    }
    if (lower == "github") {
        return GridSearchBackend::GitHub;
    }
    if (lower == "linear") {
        return GridSearchBackend::Linear;
    }
    return GridSearchBackend::Jira;
}

/// The name the query editor puts over its text box. Only Jira's queries are JQL. Pure.
inline const char* QueryEditorLabel(GridSearchBackend backend) {
    if (backend == GridSearchBackend::Jira) {
        return "JQL";
    }
    return backend == GridSearchBackend::Plane ? "Plane filter" : "Query";
}

/// True when `input` is a bare, whole-string issue key for `backend`. Reuses the
/// backend's own validator (no re-implementation): Jira, Plane and Linear (the same
/// `TEAM-123` shape) via ExtractIssueKeyPrefix
/// (which enforces `^[A-Za-z][A-Za-z0-9_]*-[0-9]+$` and keeps UUIDs out), GitHub
/// via ParseGitHubIssueKey (strict `owner/repo#N`). A multi-token query like "PROJ-123 AND status = Open"
/// is NOT a bare key (the whole-string validators reject the spaces), so it falls
/// through to the structured-query / title heuristics. Pure.
inline bool LooksLikeTicketKey(const std::string& input, GridSearchBackend backend) {
    switch (backend) {
    case GridSearchBackend::Jira:
    case GridSearchBackend::Plane:
    case GridSearchBackend::Linear:
        return !smatchet::ExtractIssueKeyPrefix(input).empty();
    case GridSearchBackend::GitHub: {
        smatchet::github::ParsedIssueKey parsed;
        return smatchet::github::ParseGitHubIssueKey(input, parsed);
    }
    default:
        return false;
    }
}

/// True when `haystack` contains `phrase` as a whole-word span: matched
/// case-SENSITIVELY, with a non-alphanumeric boundary (or the string edge) on
/// both sides. The boundary check is what keeps "THIS EMPTY grid" from matching
/// "IS EMPTY" on the "TH|IS EMPTY" split. Pure.
inline bool ContainsKeywordSpan(const std::string& haystack, const std::string& phrase) {
    if (phrase.empty() || haystack.size() < phrase.size()) {
        return false;
    }
    for (std::size_t at = haystack.find(phrase); at != std::string::npos; at = haystack.find(phrase, at + 1)) {
        const bool leftOk = at == 0 || std::isalnum(static_cast<unsigned char>(haystack[at - 1])) == 0;
        const std::size_t after = at + phrase.size();
        const bool rightOk = after >= haystack.size() || std::isalnum(static_cast<unsigned char>(haystack[after])) == 0;
        if (leftOk && rightOk) {
            return true;
        }
    }
    return false;
}

/// True when `input` holds a JQL list test, "<field> IN (a, b)" or "<field> NOT IN (a)". The phrase "in (" also
/// opens ordinary titles ("log in (again)", "sign in (mobile)"), so a bare lowercase "in (x)" is not enough:
/// the list counts when the keyword is UPPERCASE, when it follows "not", or when the parentheses hold a comma.
/// A lowercase single-value list ("status in (Open)") therefore stays a title, the same TitleSearch bias as the
/// lowercase "is empty" rule below. Pure.
inline bool ContainsInList(const std::string& input) {
    const std::string lower = ToLowerAsciiCopy(input); // ASCII fold: byte offsets match `input`
    for (std::size_t at = lower.find("in"); at != std::string::npos; at = lower.find("in", at + 1)) {
        if (at == 0 || input[at - 1] != ' ') {
            continue; // a list test follows a field name
        }
        std::size_t open = at + 2;
        while (open < input.size() && input[open] == ' ') {
            ++open;
        }
        if (open >= input.size() || input[open] != '(') {
            continue;
        }
        if (input.compare(at, 2, "IN") == 0) {
            return true;
        }
        std::size_t wordEnd = at;
        while (wordEnd > 0 && input[wordEnd - 1] == ' ') {
            --wordEnd;
        }
        const bool afterNot =
            wordEnd >= 3 && lower.compare(wordEnd - 3, 3, "not") == 0 && (wordEnd == 3 || input[wordEnd - 4] == ' ');
        const std::size_t close = input.find(')', open);
        const bool hasComma = input.find(',', open) < (close == std::string::npos ? input.size() : close);
        if (afterNot || hasComma) {
            return true;
        }
    }
    return false;
}

/// True when `input` looks like a structured filter query rather than a plain
/// title phrase. Conservative heuristic (favours TitleSearch on ambiguity):
///   1. a comparison — `= ~ < >`, or `!` only as `!=` / `!~` — unambiguously marks a
///      filter clause (every JQL / Plane comparison carries one). A parenthesis or a
///      lone `!` is NOT enough: "fix login (again)" and "C++ !" are titles (#66). A
///      grouped query still carries a comparison, an `IN (` list or a `field:value`;
///   2. a `field:value` colon token (GitHub `is:open`, Plane `state:done`):
///      a colon with an alnum immediately before and a non-space immediately
///      after — excludes free-text colons like "fix: crash on startup", a URL scheme
///      ("https://") and a clock time ("10:30");
///   3. a case-insensitive "order by" ordering clause (no operator char of its
///      own, but never appears in a real ticket title);
///   4. JQL's empty/null predicates — `IS EMPTY` / `IS NOT EMPTY` / `IS NULL` /
///      `IS NOT NULL` — which carry no operator char of their own.
/// Rule 4 is matched UPPERCASE-only, deliberately. Lowercase "is empty" is a
/// perfectly ordinary ticket title ("cart is empty after reload"), and no
/// heuristic can separate that from a lowercase `project is empty` without
/// knowing which words are field names. Case is the one signal that does
/// separate them — JQL keywords are written uppercase by convention and in
/// every Jira example — so the uppercase form is caught and the lowercase form
/// keeps this classifier's documented TitleSearch bias. Pure.
inline bool LooksLikeStructuredQuery(const std::string& input) {
    // Rule 1: a comparison. `!` counts only as `!=` / `!~`, and a parenthesis alone is no longer enough: a
    // title such as "fix login (again)" or "C++ !" is plain words, not a query (#66). A grouped query always
    // carries a comparison, `IN (`, or a `field:value` too.
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '=' || ch == '~' || ch == '<' || ch == '>') {
            return true;
        }
        if (ch == '!' && i + 1 < input.size() && (input[i + 1] == '=' || input[i + 1] == '~')) {
            return true;
        }
    }
    // Rule 2: `field:value`. Not a URL scheme ("https://…") and not a clock time ("10:30").
    for (std::size_t i = 1; i + 1 < input.size(); ++i) {
        if (input[i] != ':' || std::isalnum(static_cast<unsigned char>(input[i - 1])) == 0 ||
            std::isspace(static_cast<unsigned char>(input[i + 1])) != 0 || input[i + 1] == '/') {
            continue;
        }
        const bool clockTime = std::isdigit(static_cast<unsigned char>(input[i - 1])) != 0 &&
                               std::isdigit(static_cast<unsigned char>(input[i + 1])) != 0;
        if (!clockTime) {
            return true;
        }
    }
    if (ContainsKeywordSpan(input, "IS EMPTY") || ContainsKeywordSpan(input, "IS NOT EMPTY") ||
        ContainsKeywordSpan(input, "IS NULL") || ContainsKeywordSpan(input, "IS NOT NULL")) {
        return true;
    }
    if (ContainsInList(input)) {
        return true;
    }
    return ToLowerAsciiCopy(input).find("order by") != std::string::npos;
}

/// True when `input` is a pasted link to one issue the backend can open ("https://acme.atlassian.net/browse/
/// PROJ-12", "https://github.com/owner/repo/issues/12"). Plane links are not read yet, so they never match. Pure.
inline bool LooksLikePastedIssueUrl(const std::string& input, GridSearchBackend backend) {
    if (backend == GridSearchBackend::Plane || !TrackerParseExplain::LooksLikeUrl(input)) {
        return false;
    }
    const TrackerParseExplain::IssueReferenceParse ref = TrackerParseExplain::ParseIssueReference(input);
    return ref.Ok && ref.FromUrl && LooksLikeTicketKey(ref.Key, backend);
}

/// The host that serves `backend`'s issue pages: the configured Jira site, github.com or the Enterprise host behind the
/// configured API address, linear.app. Empty when it is not configured or `backend` has no issue links. Pure.
inline std::string IssueLinkHost(GridSearchBackend backend, const std::string& jiraDomain,
                                 const std::string& gitHubBaseUrl) {
    switch (backend) {
    case GridSearchBackend::Jira:
        return TrackerParseExplain::SplitUrl(TrimCopyAsciiWhitespace(jiraDomain)).Host;
    case GridSearchBackend::GitHub: {
        const std::string host = TrackerParseExplain::SplitUrl(TrimCopyAsciiWhitespace(gitHubBaseUrl)).Host;
        return host.empty() || host == "api.github.com" ? "github.com" : host;
    }
    case GridSearchBackend::Linear:
        return "linear.app";
    case GridSearchBackend::Plane:
    default:
        return std::string();
    }
}

/// True when `input` is a pasted issue link of the backend's shape that leads to another site than `siteHost`. The same
/// key there is another issue, so the link must never be read as this pane's key. A site that is not configured
/// (empty `siteHost`) cannot be compared: false. Pure.
inline bool IsIssueLinkToAnotherSite(const std::string& input, GridSearchBackend backend, const std::string& siteHost) {
    if (siteHost.empty() || !LooksLikePastedIssueUrl(input, backend)) {
        return false;
    }
    // "www." and a port written out although it is the scheme's own do not make another site.
    const auto bareHost = [](std::string host) {
        if (host.compare(0, 4, "www.") == 0) {
            host.erase(0, 4);
        }
        const std::size_t port = host.rfind(':');
        if (port != std::string::npos &&
            (host.compare(port, std::string::npos, ":443") == 0 || host.compare(port, std::string::npos, ":80") == 0)) {
            host.resize(port);
        }
        return host;
    };
    return bareHost(TrackerParseExplain::SplitUrl(input).Host) != bareHost(siteHost);
}

/// The key Enter should jump to for text classified as TicketKey: the key inside a pasted link, else the
/// trimmed text as typed. A Plane key is uppercased: its page address is built from it. Pure.
inline std::string TicketKeyFromSearchInput(const std::string& raw, GridSearchBackend backend) {
    const std::string input = TrimCopyAsciiWhitespace(raw);
    if (backend == GridSearchBackend::Plane && LooksLikeTicketKey(input, backend)) {
        return ToUpperAsciiCopy(input);
    }
    return LooksLikePastedIssueUrl(input, backend) ? TrackerParseExplain::ParseIssueReference(input).Key : input;
}

/// Classify trimmed `raw` for `backend`. Precedence: bare ticket key → structured
/// query → title search. Empty / whitespace-only input → TitleSearch (a no-op
/// filter, never a destructive view rewrite). Pure — the search box calls this to
/// pick its leading mode glyph, to gate the live row filter, and on Enter to route
/// the action.
inline GridSearchInputKind ClassifyGridSearchInput(const std::string& raw, GridSearchBackend backend) {
    const std::string input = TrimCopyAsciiWhitespace(raw);
    if (input.empty()) {
        return GridSearchInputKind::TitleSearch;
    }
    if (LooksLikeTicketKey(input, backend) || LooksLikePastedIssueUrl(input, backend)) {
        return GridSearchInputKind::TicketKey;
    }
    if (LooksLikeStructuredQuery(input)) {
        return GridSearchInputKind::Jql;
    }
    return GridSearchInputKind::TitleSearch;
}

/// True when text of this kind filters the pane's LOADED rows as it is typed. Plain title
/// text does, and so does a ticket key — typing one narrows the grid to that row, which is
/// what the box did before the key/query modes arrived, and its Enter additionally jumps.
/// A structured query does NOT: its text addresses the backend, not row content, and it
/// stays in the box after its own Enter re-runs the view — matching it as a substring would
/// hide every row that Enter just fetched. Pure.
inline bool AppliesAsRowFilter(GridSearchInputKind kind) { return kind != GridSearchInputKind::Jql; }

} // namespace gridsearch
} // namespace smatchet
