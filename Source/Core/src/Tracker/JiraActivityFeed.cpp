#include "JiraActivityFeed.h"

#include "ActivityFeedFinish.h"
#include "JiraClient.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Tracker/GitHubClientHelpers.h"
#include "Tracker/JqlEscape.h"
#include "Tracker/TrackerDateTimePure.h"
#include "TrackerHttpUtils.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace JiraActivityFeed {

namespace {

bool IsAsciiDigitChar(char c) { return c >= '0' && c <= '9'; }

/// Jira changelog estimate fields carry raw seconds in `from`/`to`.
bool IsEstimateLikeField(const std::string& field) {
    const std::string lower = ToLowerAsciiCopy(field);
    return lower.find("estimate") != std::string::npos || lower == "timespent";
}

std::string JsonValueAsString(const nlohmann::json& node, const char* key) {
    if (!node.contains(key)) {
        return std::string();
    }
    const auto& v = node[key];
    if (v.is_string()) {
        return v.get<std::string>();
    }
    return std::string();
}

/// Human side of a from/to pair: prefer the display string; raw estimate seconds get
/// the workday formatter; anything else passes through raw.
std::string DisplaySide(const std::string& field, const std::string& raw, const std::string& display) {
    if (!display.empty()) {
        return display;
    }
    if (!raw.empty() && IsEstimateLikeField(field)) {
        return FormatEstimateSeconds(raw);
    }
    return raw;
}

/// The UTC days of the activity window as moments: [From, To). A bound that is empty or not a date is open.
struct ActivityWindow {
    bool HasFrom = false;
    bool HasTo = false;
    std::int64_t From = 0;
    std::int64_t To = 0;
};

ActivityWindow MakeActivityWindow(const std::string& dayFrom, const std::string& dayTo) {
    constexpr std::int64_t kDaySeconds = 24 * 60 * 60;
    ActivityWindow window;
    const Result<std::int64_t, std::string> from = smatchet::github::ParseIso8601ToUnixSec(dayFrom + "T00:00:00Z");
    if (from) {
        window.HasFrom = true;
        window.From = from.value();
    }
    const Result<std::int64_t, std::string> to = smatchet::github::ParseIso8601ToUnixSec(dayTo + "T00:00:00Z");
    if (to) {
        window.HasTo = true;
        window.To = to.value() + kDaySeconds;
    }
    return window;
}

/// Jira writes `created` in the time zone of the account's profile, so moments are compared, not date text. An entry
/// whose time cannot be read is kept.
bool TimestampInWindow(const std::string& ts, const ActivityWindow& window) {
    const Result<std::int64_t, std::string> at = smatchet::github::ParseIso8601ToUnixSec(ts);
    if (!at) {
        return true;
    }
    return (!window.HasFrom || at.value() >= window.From) && (!window.HasTo || at.value() < window.To);
}

/// The day before a YYYY-MM-DD date; any other text is returned unchanged.
std::string DayBefore(const std::string& day) {
    int year = 0;
    int month = 0;
    int dayOfMonth = 0;
    char rest = 0;
    if (std::sscanf(day.c_str(), "%4d-%2d-%2d%c", &year, &month, &dayOfMonth, &rest) != 3 || month < 1 || month > 12) {
        return day;
    }
    TrackerDateTimePure::AddDaysToDate(year, month, dayOfMonth, -1);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, dayOfMonth);
    return buf;
}

} // namespace

std::string BuildActivityDiscoveryJql(const std::string& accountId, const std::string& dayFrom,
                                      const std::string& projectScope) {
    const std::string user = tracker_jql::QuoteLiteral(accountId);
    std::string jql = "(assignee WAS \"" + user + "\" OR reporter WAS \"" + user + "\")";
    if (!dayFrom.empty()) {
        // Jira reads the date as midnight in the account's own time zone, up to half a day after the UTC midnight the
        // window means, so ask from the day before. EntriesFromIssueJson applies the exact window. There is no upper
        // limit: an issue changed after the window still holds entries from inside it.
        jql += " AND updated >= \"" + tracker_jql::QuoteLiteral(DayBefore(dayFrom)) + "\"";
    }
    if (!projectScope.empty()) {
        jql += " AND project = \"" + tracker_jql::QuoteLiteral(projectScope) + "\"";
    }
    jql += " ORDER BY updated DESC";
    return jql;
}

std::string FormatEstimateSeconds(const std::string& rawSeconds) {
    if (rawSeconds.empty()) {
        return rawSeconds;
    }
    for (char c : rawSeconds) {
        if (!IsAsciiDigitChar(c)) {
            return rawSeconds; // parse-failure passthrough
        }
    }
    long long seconds = 0;
    try {
        seconds = std::stoll(rawSeconds);
    } catch (const std::exception&) {
        return rawSeconds; // overflow passthrough
    }
    const long long kWorkdaySec = 8LL * 3600LL;
    const long long days = seconds / kWorkdaySec;
    const long long hours = (seconds % kWorkdaySec) / 3600LL;
    const long long minutes = (seconds % 3600LL) / 60LL;
    std::string out;
    if (days > 0) {
        out += std::to_string(days) + "d";
    }
    if (hours > 0) {
        out += (out.empty() ? "" : " ") + std::to_string(hours) + "h";
    }
    if (minutes > 0) {
        out += (out.empty() ? "" : " ") + std::to_string(minutes) + "m";
    }
    if (out.empty()) {
        out = "0m";
    }
    return out;
}

std::vector<TrackerActivityEntry> EntriesFromIssueJson(const nlohmann::json& issue, const std::string& accountId,
                                                       const std::string& dayFrom, const std::string& dayTo,
                                                       const std::string& browseBase) {
    std::vector<TrackerActivityEntry> entries;
    if (!issue.is_object()) {
        return entries;
    }
    const std::string key = JsonValueAsString(issue, "key");
    std::string summary;
    if (issue.contains("fields") && issue["fields"].is_object()) {
        summary = JsonValueAsString(issue["fields"], "summary");
    }
    if (!issue.contains("changelog") || !issue["changelog"].is_object()) {
        return entries;
    }
    const auto histories = issue["changelog"].value("histories", nlohmann::json::array());
    if (!histories.is_array()) {
        return entries;
    }
    const ActivityWindow window = MakeActivityWindow(dayFrom, dayTo);
    const std::string issueUrl = browseBase.empty() || key.empty() ? std::string() : browseBase + "/browse/" + key;
    // SMATCHET_DEVIATION(rule=duplication; reason=the shared part is only the skip-this-author-and-time shape; GitHub events and Jira histories have different JSON; owner=tracker-backend; revisit=2027-11-18)
    for (const auto& history : histories) {
        if (!history.is_object()) {
            continue;
        }
        std::string authorAccountId;
        if (history.contains("author") && history["author"].is_object()) {
            authorAccountId = JsonValueAsString(history["author"], "accountId");
        }
        if (authorAccountId != accountId) {
            continue;
        }
        const std::string created = JsonValueAsString(history, "created");
        if (!TimestampInWindow(created, window)) {
            continue;
        }
        const auto items = history.value("items", nlohmann::json::array());
        if (!items.is_array()) {
            continue;
        }
        for (const auto& item : items) {
            if (!item.is_object()) {
                continue;
            }
            const std::string field = JsonValueAsString(item, "field");
            const std::string from =
                DisplaySide(field, JsonValueAsString(item, "from"), JsonValueAsString(item, "fromString"));
            const std::string to =
                DisplaySide(field, JsonValueAsString(item, "to"), JsonValueAsString(item, "toString"));
            TrackerActivityEntry entry;
            entry.Timestamp = created;
            entry.IssueKey = key;
            entry.IssueUrl = issueUrl;
            entry.Summary = summary;
            entry.ActionLabel = field;
            entry.Details =
                (from.empty() ? std::string("(none)") : from) + " -> " + (to.empty() ? std::string("(none)") : to);
            entries.push_back(std::move(entry));
        }
    }
    return entries;
}

} // namespace JiraActivityFeed

// SMATCHET_DEVIATION(rule=duplication; reason=same ITrackerActivity signature and opening guards as PlaneClient; the config checks differ per tracker; owner=tracker-backend; revisit=2027-11-18)
Result<std::vector<TrackerActivityEntry>, TrackerError>
JiraClient::FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                              const std::string& dayTo, const std::string& projectScope,
                              TrackerActivityProgress& progress) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    std::vector<TrackerActivityEntry> outEntries;
    std::string outError;
    if (!EnsureTrackerAuthConfig(cfg, outError)) {
        return FeedResult::Err(TrackerErrorAuth(outError));
    }
    if (accountId.empty()) {
        return FeedResult::Ok(std::move(outEntries));
    }
    activityCancel_.store(false);

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const cpr::Header headers = BuildTrackerHeaders(cfg);
    const std::string jql = JiraActivityFeed::BuildActivityDiscoveryJql(accountId, dayFrom, projectScope);
    const std::string baseSearchUrl =
        base + "/rest/api/3/search/jql?jql=" + UrlEncode(jql) + "&maxResults=100&fields=summary&expand=changelog";

    std::string nextPageToken;
    const int kMaxPages =
        smatchet::limits::Get().JiraActivityMaxPages; // activity window — bounded scan, not a full sync
    for (int page = 1; page <= kMaxPages; ++page) {
        if (activityCancel_.load()) {
            break;
        }
        std::string pageUrl = baseSearchUrl;
        if (!nextPageToken.empty()) {
            pageUrl += "&nextPageToken=" + UrlEncode(nextPageToken);
        }
        const auto fetched = TrackerGetJsonOrLogError("JiraClient", pageUrl, headers, "activity search",
                                                      "account=" + TruncateForLog(accountId, 40), cpr::Parameters(),
                                                      [this]() { return activityCancel_.load(); });
        if (!fetched) {
            return FeedResult::Err(activityCancel_.load() ? TrackerErrorCancelled() : fetched.error());
        }
        try {
            const nlohmann::json& j = fetched.value();
            if (!j.contains("issues") || !j["issues"].is_array()) {
                LOG_ERROR("JiraClient: activity search: expected a list of issues, got %s", j.type_name());
                return FeedResult::Err(TrackerErrorParse("activity search: expected a list of issues."));
            }
            const nlohmann::json& issues = j["issues"];
            progress.Total.fetch_add(static_cast<int>(issues.size()));
            for (const auto& issue : issues) {
                if (activityCancel_.load()) {
                    break;
                }
                std::vector<TrackerActivityEntry> entries =
                    JiraActivityFeed::EntriesFromIssueJson(issue, accountId, dayFrom, dayTo, base);
                for (auto& entry : entries) {
                    outEntries.push_back(std::move(entry));
                }
                progress.Current.fetch_add(1);
            }
            nextPageToken = j.value("nextPageToken", std::string());
        } catch (const std::exception& ex) {
            outError = std::string("activity search parse error: ") + ex.what();
            LOG_ERROR("JiraClient: %s", outError.c_str());
            return FeedResult::Err(TrackerErrorParse(outError));
        }
        if (nextPageToken.empty()) {
            break;
        }
    }

    return smatchet::activityfeed::Finish(std::move(outEntries), activityCancel_.load());
}

void JiraClient::ClearUserActivity() { activityCancel_.store(true); }
