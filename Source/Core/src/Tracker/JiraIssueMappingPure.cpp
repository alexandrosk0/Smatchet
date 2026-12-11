// Slice 1 of deterministic-jira-test-backend — pure-logic helpers
// extracted from the anonymous namespace of JiraIssueSearch.cpp. No cpr, no Logger,
// no HTTP. See JiraIssueMappingPure.h for the public contract.

#include "JiraIssueMappingPure.h"

#include "AttachmentCachePure.h"
#include "ConfigManager.h"
#include "JiraCommentMappingPure.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerFieldValueParser.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Tracker/TrackerHttpPure.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace jira {

namespace {

std::string TransitionFieldToString(const nlohmann::json& v) {
    if (v.is_string()) {
        return v.get<std::string>();
    }
    if (v.is_number_integer()) {
        return std::to_string(v.get<long long>());
    }
    if (v.is_number_unsigned()) {
        return std::to_string(v.get<unsigned long long>());
    }
    return std::string();
}

} // namespace

JiraTransitionMatch FindJiraTransitionId(const nlohmann::json& transitionsArray, const std::string& targetStatusId,
                                         const std::string& targetStatusName) {
    JiraTransitionMatch nameMatch; // first to.name match; used only if no transition leads to the status id
    JiraTransitionMatch fallback;  // first transition-name match; used only if no status match exists
    if (!transitionsArray.is_array()) {
        return JiraTransitionMatch();
    }
    for (const auto& transition : transitionsArray) {
        if (!transition.is_object()) {
            continue;
        }
        std::string thisId;
        if (transition.contains("id")) {
            thisId = TransitionFieldToString(transition["id"]);
        }
        if (thisId.empty()) {
            continue;
        }

        const std::string transitionName = transition.value("name", std::string());
        std::string toStatusId;
        std::string toStatusName;
        if (transition.contains("to") && transition["to"].is_object()) {
            const auto& to = transition["to"];
            if (to.contains("id")) {
                toStatusId = TransitionFieldToString(to["id"]);
            }
            toStatusName = to.value("name", std::string());
        }

        // Priority (global): the exact status id wins outright.
        if (!targetStatusId.empty() && toStatusId == targetStatusId) {
            JiraTransitionMatch m;
            m.id = thisId;
            return m;
        }
        // Then the first to.name match: a status of the same name, possibly with another id in this
        // issue's workflow. Do NOT return yet — a later transition may still match the id.
        if (nameMatch.id.empty() && !targetStatusName.empty() &&
            EqualsIgnoreCaseAscii(toStatusName, targetStatusName)) {
            nameMatch.id = thisId;
            // A picked id the issue's workflow does not have: the move lands on its same-name status.
            nameMatch.usedStatusNameMatch = !targetStatusId.empty();
            nameMatch.toStatusId = toStatusId;
        }
        // Last, the FIRST transition-name match. Only for a target given by name alone: a picked status
        // (an id) must not move the issue to whatever status a transition of that name leads to.
        if (fallback.id.empty() && targetStatusId.empty() && !targetStatusName.empty() &&
            EqualsIgnoreCaseAscii(transitionName, targetStatusName)) {
            fallback.id = thisId;
            fallback.usedNameFallback = true;
            fallback.transitionName = transitionName;
            fallback.toStatusName = toStatusName;
        }
    }
    return nameMatch.id.empty() ? fallback : nameMatch;
}

std::vector<TrackerFieldOption> ParseAvailableTransitionTargets(const nlohmann::json& transitionsArray) {
    std::vector<TrackerFieldOption> result;
    if (!transitionsArray.is_array()) {
        return result;
    }
    std::unordered_set<std::string> seenKeys; // dedup by option.Id, falling back to option.Value
    for (const auto& transition : transitionsArray) {
        if (!transition.is_object()) {
            continue;
        }
        if (!transition.contains("to") || !transition["to"].is_object()) {
            continue;
        }
        const auto& to = transition["to"];
        std::string toStatusId;
        std::string toStatusName;
        if (to.contains("id")) {
            toStatusId = TransitionFieldToString(to["id"]);
        }
        toStatusName = to.value("name", std::string());
        if (toStatusId.empty() && toStatusName.empty()) {
            continue;
        }
        const bool anyStatus = (transition.contains("isGlobal") && transition["isGlobal"].is_boolean() &&
                                transition["isGlobal"].get<bool>()) ||
                               (transition.contains("isLooped") && transition["isLooped"].is_boolean() &&
                                transition["isLooped"].get<bool>());
        // Dedup by Id-or-Value (same fallback as TicketFieldEditor::RenderSingleSelectComboBody)
        const std::string key = toStatusId.empty() ? toStatusName : toStatusId;
        if (!seenKeys.insert(key).second) {
            if (anyStatus) { // the same target through a global / looped transition too
                for (TrackerFieldOption& seen : result) {
                    if ((seen.Id.empty() ? seen.Value : seen.Id) == key) {
                        seen.ReachableFromAnyStatus = true;
                    }
                }
            }
            continue; // already seen this option
        }
        TrackerFieldOption option;
        option.Id = toStatusId;
        option.Value = toStatusName;
        option.ReachableFromAnyStatus = anyStatus;
        result.push_back(std::move(option));
    }
    return result;
}

void BuildFetchFieldListsFromView(const ViewsStore& viewStore, std::vector<std::string>& outFieldsList,
                                  std::vector<std::string>& outSelectedFields) {
    // No fake "changelog" field: the changelog is an `expand`, requested only for the `history` column
    // (NeedsChangelogExpand). Listing it under `fields` did nothing but widen the request.
    outFieldsList = std::vector<std::string>{"summary",   "description", "status",     "assignee", "priority",
                                             "issuetype", "parent",      "issuelinks", "comment"};
    std::unordered_set<std::string> seenFields(outFieldsList.begin(), outFieldsList.end());
    outSelectedFields.clear();
    std::unordered_set<std::string> seenSelectedFields;

    const ViewDefinition* activeViewDef = nullptr;
    auto vIt = std::find_if(viewStore.Views.begin(), viewStore.Views.end(),
                            [&](const ViewDefinition& view) { return view.Id == viewStore.ActiveViewId; });
    if (vIt != viewStore.Views.end()) {
        activeViewDef = &(*vIt);
    }
    if (!activeViewDef && !viewStore.Views.empty()) {
        activeViewDef = &viewStore.Views.front();
    }
    if (activeViewDef) {
        for (const auto& rawField : activeViewDef->Fields) {
            const std::string field = TrimCopy(rawField);
            if (field.empty()) {
                continue;
            }
            if (field == "history") {
                if (seenSelectedFields.insert(field).second) {
                    outSelectedFields.push_back(field);
                }
                continue;
            }
            if (!seenSelectedFields.insert(field).second) {
                continue;
            }
            if (seenFields.insert(field).second) {
                outFieldsList.push_back(field);
                outSelectedFields.push_back(field);
            } else {
                outSelectedFields.push_back(field);
            }
        }
    }
    if (outSelectedFields.empty()) {
        const char* kBasicDefaults[] = {
            "summary", "assignee", "priority", "status", "created", "updated",
        };
        for (const char* basicId : kBasicDefaults) {
            if (seenFields.insert(basicId).second) {
                outFieldsList.push_back(basicId);
            }
            if (seenSelectedFields.insert(basicId).second) {
                outSelectedFields.emplace_back(basicId);
            }
        }
    }
    // `updated` is the version the delta sync compares: always requested and mapped, whether or not the
    // view shows it as a column.
    if (seenFields.insert("updated").second) {
        outFieldsList.push_back("updated");
    }
    if (seenSelectedFields.insert("updated").second) {
        outSelectedFields.emplace_back("updated");
    }
}

bool NeedsChangelogExpand(const std::vector<std::string>& selectedFields) {
    return std::find(selectedFields.begin(), selectedFields.end(), "history") != selectedFields.end();
}

namespace {
/// `fields=` value: each id is encoded on its own (a field id from the view config may carry `&`, `#` or `=`),
/// then the ids are joined with the literal `,` Jira splits on.
std::string EncodeFieldsCsv(const std::string& fieldsCsv) {
    std::string out;
    std::size_t start = 0;
    while (start <= fieldsCsv.size()) {
        std::size_t comma = fieldsCsv.find(',', start);
        if (comma == std::string::npos) {
            comma = fieldsCsv.size();
        }
        if (comma > start) {
            if (!out.empty()) {
                out += ',';
            }
            out += UrlEncode(fieldsCsv.substr(start, comma - start));
        }
        start = comma + 1;
    }
    return out;
}
} // namespace

std::string BuildJiraSearchUrl(const std::string& base, const std::string& jqlEncoded, int maxResults,
                               const std::string& fieldsCsv, bool expandChangelog) {
    std::string url = base + "/rest/api/3/search/jql?jql=" + jqlEncoded + "&maxResults=" + std::to_string(maxResults) +
                      "&fields=" + EncodeFieldsCsv(fieldsCsv);
    if (expandChangelog) {
        url += "&expand=changelog";
    }
    return url;
}

std::string BuildJiraIssueUrl(const std::string& base, const std::string& keyEncoded, const std::string& fieldsCsv,
                              bool expandChangelog) {
    std::string url = base + "/rest/api/3/issue/" + keyEncoded + "?fields=" + EncodeFieldsCsv(fieldsCsv);
    if (expandChangelog) {
        url += "&expand=changelog";
    }
    return url;
}

bool IsJiraDurationSecondsFieldKey(const std::string& fieldKey) {
    return fieldKey == "timeoriginalestimate" || fieldKey == "timeestimate" || fieldKey == "timespent" ||
           fieldKey == "aggregatetimeoriginalestimate" || fieldKey == "aggregatetimeestimate" ||
           fieldKey == "aggregatetimespent";
}

namespace {

std::string StringifyJiraFieldForGrid(const nlohmann::json& v) {
    if (v.is_object() || v.is_array()) {
        return v.dump();
    }
    return NormalizeTrackerFieldValue(v);
}

bool IsJiraTimetrackingFieldKey(const std::string& fieldKey) {
    return fieldKey == "timetracking" || fieldKey == "aggregatetimetracking";
}

bool IsJiraAttachmentFieldKey(const std::string& fieldKey) {
    return fieldKey == "attachment" || fieldKey == "attachments";
}

// True when `s` is a whole decimal integer: an optional sign, then only digits.
bool IsWholeDecimalInteger(const std::string& s) {
    std::size_t i = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1u : 0u;
    if (i == s.size()) {
        return false;
    }
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return true;
}

// The `comment` field's `total` count, or the inline array's size when `total` is absent or unusable. The value is
// tracker-sent: read it range-checked (ParseJsonIntFieldLoose), since `value("total", int)` converts an out-of-range
// number with undefined behaviour and throws on a non-number. A string or float counts only when it is a whole
// integer: the loose parse would read "2 comments" or 2.5 as 2.
int JiraCommentTotal(const nlohmann::json& commentObj, const nlohmann::json& commentsArray) {
    const std::size_t inlineCount = commentsArray.is_array() ? commentsArray.size() : 0u;
    const int fallback = inlineCount <= static_cast<std::size_t>((std::numeric_limits<int>::max)())
                             ? static_cast<int>(inlineCount)
                             : (std::numeric_limits<int>::max)();
    const auto it = commentObj.find("total");
    if (it != commentObj.end()) {
        if (it->is_string() && !IsWholeDecimalInteger(it->get_ref<const std::string&>())) {
            return fallback;
        }
        if (it->is_number_float()) {
            const double d = it->get<double>();
            if (!std::isfinite(d) || std::floor(d) != d) { // a count is never fractional: 2.5 is no total
                return fallback;
            }
        }
    }
    const int total = ParseJsonIntFieldLoose(commentObj, "total", fallback);
    return total >= 0 ? total : fallback;
}

// Resolve the `comment` field's thread, optionally fetching the full comment list when the
// search payload only carried a total count.
std::vector<TrackerIssueComment>
ResolveJiraCommentThread(const nlohmann::json& rawValue, const std::string& ticketId,
                         const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments) {
    const auto& commentObj = rawValue;
    const auto& commentsArray = commentObj["comments"];
    const int totalComments = JiraCommentTotal(commentObj, commentsArray);
    if (commentsArray.is_array() && !commentsArray.empty()) {
        return MapJiraIssueComments(commentsArray);
    }
    if (totalComments > 0) {
        nlohmann::json fetchedComments = nlohmann::json::array();
        if (fetchIssueComments(ticketId, fetchedComments) && fetchedComments.is_array()) {
            return MapJiraIssueComments(fetchedComments);
        }
        return MapJiraIssueComments(commentsArray);
    }
    return std::vector<TrackerIssueComment>();
}

std::string ResolveJiraDurationSecondsField(const nlohmann::json& rawValue) {
    long long seconds = 0;
    if (rawValue.is_number_integer()) {
        seconds = rawValue.get<long long>();
    } else if (rawValue.is_number_unsigned()) {
        seconds = static_cast<long long>(rawValue.get<unsigned long long>());
    }
    return FormatWorkDurationFromSeconds(seconds);
}

// Map a single present field key onto its grid string, dispatching by special-cased
// field family. `comment` may trigger a lazy fetch via `fetchIssueComments`.
void MapJiraPresentField(const std::string& fieldKey, const nlohmann::json& rawValue, const std::string& ticketId,
                         const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
                         CachedTicket& ticket) {
    if (fieldKey == "comment" && rawValue.is_object() && rawValue.contains("comments")) {
        // One mapped thread feeds both the tooltip blob (the same FormatCommentBlob ParseComments
        // wraps) and the structured copy the comments modal shows offline (Pillar 6).
        const std::vector<TrackerIssueComment> thread =
            ResolveJiraCommentThread(rawValue, ticketId, fetchIssueComments);
        ticket.fieldValues[fieldKey] = smatchet::tracker::FormatCommentBlob(thread);
        const std::string threadJson = smatchet::tracker::SerializeCommentThread(thread);
        if (!threadJson.empty()) {
            ticket.fieldRichValues[kCommentThreadRichKey] = threadJson;
        }
        // issue-comments PR-B — populate the unified numeric `comments` column (plural, distinct
        // from the `comment` display blob above) so the shared comments cell renders a count.
        ticket.fieldValues["comments"] = std::to_string(JiraCommentTotal(rawValue, rawValue["comments"]));
    } else if (IsJiraTimetrackingFieldKey(fieldKey)) {
        ticket.fieldValues[fieldKey] =
            rawValue.is_object() ? FormatTrackerTimetrackingDisplay(rawValue) : NormalizeTrackerFieldValue(rawValue);
    } else if (IsJiraAttachmentFieldKey(fieldKey)) {
        ticket.fieldValues[fieldKey] = StringifyJiraFieldForGrid(rawValue);
    } else if (IsJiraDurationSecondsFieldKey(fieldKey)) {
        ticket.fieldValues[fieldKey] = ResolveJiraDurationSecondsField(rawValue);
    } else {
        ticket.fieldValues[fieldKey] = NormalizeTrackerFieldValue(rawValue);
    }
    if (rawValue.is_object()) {
        // nlohmann's value-with-default overload throws type_error.302 when the type
        // member exists but is not a string, since the default only applies to a missing
        // key. Look it up and type-check it first so malformed ADF cannot throw.
        const nlohmann::json::const_iterator typeIt = rawValue.find("type");
        if (typeIt != rawValue.end() && typeIt->is_string() && typeIt->get_ref<const std::string&>() == "doc") {
            ticket.fieldRichValues[fieldKey] = rawValue.dump();
        }
    }
}

/// Fallback parent source (FS parity): a Jira instance whose hierarchy is expressed through
/// issue links rather than the `parent` field. An inward "is part of" link names the parent;
/// emit it in the same `"KEY - summary"` shape the `parent` field produces so every consumer
/// (ParentHierarchyPure, IssueDraft, ExtractIssueKey) sees one contract. No-op when `parent`
/// is already filled — the native field always wins.
void ApplyIssueLinksParentFallback(const nlohmann::json& issueFields, CachedTicket& ticket) {
    const auto parentIt = ticket.fieldValues.find("parent");
    if (parentIt != ticket.fieldValues.end() && !parentIt->second.empty()) {
        return;
    }
    if (!issueFields.contains("issuelinks") || !issueFields["issuelinks"].is_array()) {
        return;
    }
    for (const nlohmann::json& link : issueFields["issuelinks"]) {
        if (!link.is_object() || !link.contains("type") || !link["type"].is_object()) {
            continue;
        }
        const std::string inward = JsonGetStringIfString(link["type"], "inward");
        if (!EqualsIgnoreCaseAscii(inward, "is part of") && !EqualsIgnoreCaseAscii(inward, "part of")) {
            continue;
        }
        if (!link.contains("inwardIssue") || !link["inwardIssue"].is_object()) {
            continue;
        }
        const nlohmann::json& inwardIssue = link["inwardIssue"];
        const std::string key = JsonGetStringIfString(inwardIssue, "key");
        if (key.empty()) {
            continue;
        }
        std::string summary;
        if (inwardIssue.contains("fields") && inwardIssue["fields"].is_object()) {
            summary = JsonGetStringIfString(inwardIssue["fields"], "summary");
        }
        ticket.fieldValues["parent"] = summary.empty() ? key : key + " - " + summary;
        return;
    }
}

void MapJiraWatchersField(const nlohmann::json& issueFields, CachedTicket& ticket) {
    if (issueFields.contains("watchers")) {
        ticket.fieldValues["watchers"] = StringifyJiraFieldForGrid(issueFields["watchers"]);
    } else if (issueFields.contains("watches")) {
        ticket.fieldValues["watchers"] = StringifyJiraFieldForGrid(issueFields["watches"]);
    } else {
        ticket.fieldValues["watchers"] = std::string();
    }
}

} // namespace

bool AppendCachedTicketFromJiraSearchIssue(
    const nlohmann::json& issue, const std::vector<std::string>& selectedFields,
    const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
    std::vector<CachedTicket>& results) {
    try {
        if (!issue.is_object()) {
            LOG_WARN("Jira issue is not a JSON object; skipping unmappable row");
            return false;
        }
        CachedTicket ticket;
        ticket.id = JsonGetStringIfString(issue, "key");
        // A row-level mapping failure should fire ONLY on structurally unmappable
        // issues. Jira identifies an issue by "key" (and/or "id"); with neither, the
        // row has no stable identity and cannot be reconciled downstream — reject it.
        if (ticket.id.empty()) {
            const std::string fallbackId = JsonGetStringIfString(issue, "id");
            if (fallbackId.empty()) {
                LOG_WARN("Jira issue has neither key nor id; skipping unmappable row");
                return false;
            }
            ticket.id = fallbackId;
        }

        nlohmann::json issueFields = issue.value("fields", nlohmann::json::object());

        for (const auto& fieldKey : selectedFields) {
            if (fieldKey == "history") {
                // Degrade the history column to empty on a malformed/explicit-null
                // changelog rather than dropping the whole row (#943). nlohmann's
                // value-with-default throws type_error.302 when "changelog" exists but
                // is not an object (e.g. explicit null), so type-check before reading.
                const nlohmann::json::const_iterator changelogIt = issue.find("changelog");
                if (changelogIt == issue.end() || !changelogIt->is_object()) {
                    if (changelogIt != issue.end() && !changelogIt->is_null()) {
                        LOG_WARN("Jira issue %s has a malformed changelog; history column degraded to empty",
                                 ticket.id.c_str());
                    } else if (changelogIt != issue.end()) {
                        LOG_WARN("Jira issue %s has an explicit-null changelog; history column degraded to empty",
                                 ticket.id.c_str());
                    }
                    ticket.fieldValues["history"] = std::string();
                    continue;
                }
                const nlohmann::json histories = changelogIt->value("histories", nlohmann::json::array());
                ticket.fieldValues["history"] = ParseChangelog(histories);
                continue;
            }
            if (fieldKey == "watchers") {
                MapJiraWatchersField(issueFields, ticket);
                continue;
            }
            if (issueFields.contains(fieldKey)) {
                MapJiraPresentField(fieldKey, issueFields[fieldKey], ticket.id, fetchIssueComments, ticket);
            } else if (ticket.fieldValues.find(fieldKey) == ticket.fieldValues.end()) {
                // Don't null a value a sibling field's handler already computed. The numeric
                // `comments` count is derived from the `comment` field (MapJiraPresentField),
                // and Jira's payload carries no literal `comments` key — so this absent-field
                // path would otherwise clobber the count depending on selected-field order.
                ticket.fieldValues[fieldKey] = std::string();
            }
        }
        // The comment blob is mapped OUTSIDE the selectedFields loop, and deliberately so.
        // BuildFetchFieldListsFromView always puts "comment" on the wire (outFieldsList), but it
        // only lands in outSelectedFields when the ACTIVE VIEW carries it as a column — and
        // AppController::ApplyCatalogCorrections drops `comment` from the picker, so no view can. Keying
        // the mapping off selectedFields therefore fetched the payload on every sync and threw it
        // away, leaving both the Comments-cell hover tooltip AND its numeric count empty.
        // MapJiraPresentField derives fieldValues["comments"] (the count) from this same branch,
        // so this must run AFTER the loop: the loop's absent-key path blanks "comments" when it is
        // a selected column (Jira's payload has no literal `comments` key) and this has to win.
        // The find() guard keeps it idempotent for a legacy view that still lists `comment`, so
        // ResolveJiraCommentField's lazy top-up cannot fire twice for one row. A NO-OP fetch is
        // passed instead of the live callback: ResolveJiraCommentField falls back to a per-issue
        // HTTP call when the inline array is empty but total > 0, and running that unconditionally
        // would put a blocking network fetch per row inside the sync page loop ("NO per-row
        // network during sync"). Rows hitting that payload shape keep their count here and get
        // the blob from the grid cell's one-shot first-hover fetch instead.
        if (issueFields.contains("comment") && ticket.fieldValues.find("comment") == ticket.fieldValues.end()) {
            const std::function<bool(const std::string&, nlohmann::json&)> noFetch =
                [](const std::string&, nlohmann::json&) { return false; };
            MapJiraPresentField("comment", issueFields["comment"], ticket.id, noFetch, ticket);
        }
        if (issueFields.contains("issuetype")) {
            ticket.fieldValues["issuetype"] = NormalizeTrackerFieldValue(issueFields["issuetype"]);
        }
        // `parent` is always on the wire (BuildFetchFieldListsFromView) but, like `comment`, is
        // rarely a view column, so the selected-field loop alone would drop it and leave the
        // hierarchy projection (ParentHierarchyPure) and the missing-parent fetch nothing to key
        // on. Map it unconditionally; a value the loop already wrote (when `parent` IS a column)
        // wins. Runs before the issuelinks fallback, which only fills an EMPTY parent.
        if (issueFields.contains("parent") && ticket.fieldValues.find("parent") == ticket.fieldValues.end()) {
            ticket.fieldValues["parent"] = NormalizeTrackerFieldValue(issueFields["parent"]);
        }
        ApplyIssueLinksParentFallback(issueFields, ticket);
        results.push_back(std::move(ticket));
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

namespace {

bool ReadDigits(const std::string& s, std::size_t pos, std::size_t count, int& out) {
    if (pos + count > s.size()) {
        return false;
    }
    int v = 0;
    for (std::size_t i = pos; i < pos + count; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    out = v;
    return true;
}

// Days from 1970-01-01 to the civil date (proleptic Gregorian); Howard Hinnant's days_from_civil.
std::int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<std::int64_t>(y - era * 400);
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool IsLeapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int DaysInMonth(int y, int m) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && IsLeapYear(y) ? 29 : kDays[m - 1];
}

// The UTC offset that ends an ISO-8601 timestamp at `pos`: nothing, `Z`, `±HH`, `±HHMM` or `±HH:MM`, with
// nothing after it. False for any other text, so a malformed offset never reads as UTC.
bool ParseUtcOffsetSec(const std::string& iso, std::size_t pos, int& outSec) {
    outSec = 0;
    if (pos == iso.size()) {
        return true;
    }
    if (iso[pos] == 'Z') {
        return pos + 1 == iso.size();
    }
    if (iso[pos] != '+' && iso[pos] != '-') {
        return false;
    }
    const int sign = iso[pos] == '-' ? -1 : 1;
    int hh = 0;
    int mm = 0;
    if (!ReadDigits(iso, pos + 1, 2, hh)) {
        return false;
    }
    std::size_t end = pos + 3;
    if (end < iso.size()) {
        const std::size_t mmPos = iso[end] == ':' ? end + 1 : end;
        if (!ReadDigits(iso, mmPos, 2, mm)) {
            return false;
        }
        end = mmPos + 2;
    }
    if (end != iso.size() || hh > 23 || mm > 59) {
        return false;
    }
    outSec = sign * (hh * 3600 + mm * 60);
    return true;
}

bool ParseOneJiraAttachment(const nlohmann::json& item, TrackerIssueAttachment& out) {
    if (!item.is_object()) {
        return false;
    }
    const auto name = item.find("filename");
    if (name == item.end() || !name->is_string()) {
        return false;
    }
    out = TrackerIssueAttachment{};
    // The name comes from the server and later names a local file: sanitize it once, here.
    out.FileName = smatchet::attachments::SanitizeFileName(name->get<std::string>());
    const auto id = item.find("id");
    if (id != item.end() && id->is_string()) {
        out.Id = id->get<std::string>();
    } else if (id != item.end() && id->is_number_integer()) {
        out.Id = std::to_string(id->get<long long>());
    }
    const auto size = item.find("size");
    if (size != item.end() && size->is_number_unsigned()) {
        out.SizeBytes = size->get<std::uint64_t>();
    } else if (size != item.end() && size->is_number_integer() && size->get<long long>() > 0) {
        out.SizeBytes = static_cast<std::uint64_t>(size->get<long long>());
    }
    const auto created = item.find("created");
    if (created != item.end() && created->is_string()) {
        out.CreatedAtSec = ParseJiraTimestampToUnixSec(created->get<std::string>());
    }
    return true;
}

} // namespace

std::int64_t ParseJiraTimestampToUnixSec(const std::string& iso) {
    int y = 0;
    int mo = 0;
    int d = 0;
    int h = 0;
    int mi = 0;
    int se = 0;
    if (!ReadDigits(iso, 0, 4, y) || iso.size() < 19 || iso[4] != '-' || !ReadDigits(iso, 5, 2, mo) || iso[7] != '-' ||
        !ReadDigits(iso, 8, 2, d) || iso[10] != 'T' || !ReadDigits(iso, 11, 2, h) || iso[13] != ':' ||
        !ReadDigits(iso, 14, 2, mi) || iso[16] != ':' || !ReadDigits(iso, 17, 2, se)) {
        return 0;
    }
    if (mo < 1 || mo > 12 || d < 1 || d > DaysInMonth(y, mo) || h > 23 || mi > 59 || se > 60) {
        return 0;
    }
    std::size_t pos = 19;
    if (pos < iso.size() && iso[pos] == '.') {
        ++pos;
        while (pos < iso.size() && std::isdigit(static_cast<unsigned char>(iso[pos]))) {
            ++pos;
        }
    }
    int offsetSec = 0;
    if (!ParseUtcOffsetSec(iso, pos, offsetSec)) {
        return 0;
    }
    const std::int64_t local = DaysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se;
    return local - offsetSec;
}

bool ParseJiraAttachments(const nlohmann::json& j, std::vector<TrackerIssueAttachment>& out) {
    out.clear();
    const nlohmann::json* list = nullptr;
    if (j.is_array()) {
        list = &j;
    } else if (j.is_object()) {
        const auto fields = j.find("fields");
        if (fields != j.end() && fields->is_object()) {
            const auto att = fields->find("attachment");
            if (att != fields->end() && att->is_array()) {
                list = &*att;
            } else if (att == fields->end() || att->is_null()) {
                return true;
            }
        }
    }
    if (list == nullptr) {
        return false;
    }
    for (const auto& item : *list) {
        TrackerIssueAttachment a;
        if (ParseOneJiraAttachment(item, a)) {
            out.push_back(std::move(a));
        }
    }
    return true;
}

bool ParseJiraAttachmentMeta(const nlohmann::json& j, JiraAttachmentMeta& out) {
    out = JiraAttachmentMeta{};
    if (!j.is_object()) {
        return false;
    }
    const auto enabled = j.find("enabled");
    if (enabled == j.end() || !enabled->is_boolean()) {
        return false;
    }
    out.Enabled = enabled->get<bool>();
    const auto limit = j.find("uploadLimit");
    if (limit != j.end() && limit->is_number_unsigned()) {
        out.UploadLimitBytes = limit->get<std::uint64_t>();
    } else if (limit != j.end() && limit->is_number_integer() && limit->get<long long>() > 0) {
        out.UploadLimitBytes = static_cast<std::uint64_t>(limit->get<long long>());
    }
    return true;
}

} // namespace jira
} // namespace smatchet
