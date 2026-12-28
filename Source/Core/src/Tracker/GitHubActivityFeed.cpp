#include "GitHubActivityFeed.h"

#include "ActivityFeedFinish.h"
#include "GitHubClient.h"
#include "GitHubIssueSearch.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerHttpUtils.h"
#include "Json/BoundedJsonParse.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

// The pure mapping half (EntriesFromEventsJson / PageEndsBeforeWindow) lives in
// GitHubActivityFeedPure.cpp so the doctest rig links it without this TU's cpr +
// GitHubClient dependencies.

namespace {

/// Resolve the owner/repo pair for an activity scan: an `owner/repo`-shaped
/// projectScope wins, else the configured tracker repo.
void ResolveOwnerRepo(const TrackerConfig& cfg, const std::string& projectScope, std::string& outOwner,
                      std::string& outRepo) {
    outOwner = cfg.GitHubOwner;
    outRepo = cfg.GitHubRepo;
    const size_t slash = projectScope.find('/');
    if (slash != std::string::npos && slash > 0 && slash + 1 < projectScope.size()) {
        outOwner = projectScope.substr(0, slash);
        outRepo = projectScope.substr(slash + 1);
    }
}

/// The error for a 200 answer that is not the list it should be. An empty list would read as "no groups".
TrackerError UnreadableList(const char* what, const std::string& reason) {
    LOG_WARN("GitHubClient: %s: unreadable answer: %s", what, reason.c_str());
    return TrackerErrorParse(std::string("GitHub ") + what + ": the answer cannot be read: " + reason);
}

/// True when GitHub keeps a list to itself: 403 for a token without read:org, 404 for an owner that is a person. The
/// window then has nothing to show. A used-up request limit is a 403 too, but says nothing about the list.
bool IsWithheld(const TrackerError& error) {
    return (error.HttpStatus == 403 || error.HttpStatus == 404) && error.Kind != TrackerErrorKind::RateLimited;
}

/// The teams of `org`; an empty list when GitHub withholds them. Any other failure is an error.
Result<nlohmann::json, TrackerError> FetchOrgTeams(const std::string& baseUrl, const std::string& org,
                                                   const cpr::Header& headers, const std::function<bool()>& cancelled) {
    using TeamsResult = Result<nlohmann::json, TrackerError>;
    TeamsResult teams = TrackerGetJson("GitHubClient", baseUrl + "/orgs/" + org + "/teams?per_page=100", headers,
                                       "org teams", cpr::Parameters(), cancelled);
    if (cancelled()) {
        return TeamsResult::Err(TrackerErrorCancelled());
    }
    if (!teams) {
        LOG_WARN("GitHubClient: %s org=%s", teams.error().Detail.c_str(), TruncateForLog(org, 60).c_str());
        return IsWithheld(teams.error()) ? TeamsResult::Ok(nlohmann::json::array()) : std::move(teams);
    }
    if (!teams.value().is_array()) {
        return TeamsResult::Err(UnreadableList("org teams", "expected array."));
    }
    return teams;
}

} // namespace

// SMATCHET_DEVIATION(rule=duplication; reason=same ITrackerActivity signature and opening guards as JiraClient, an independent client; owner=tracker; revisit=never)
Result<std::vector<TrackerActivityEntry>, TrackerError>
GitHubClient::FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                                const std::string& dayTo, const std::string& projectScope,
                                TrackerActivityProgress& progress) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    std::vector<TrackerActivityEntry> outEntries;
    const CancelCallback cancelled = ActivityCancelProbe();
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return FeedResult::Err(TrackerErrorAuth("GitHub PAT is not configured."));
    }
    if (accountId.empty()) {
        return FeedResult::Ok(std::move(outEntries));
    }
    std::string owner;
    std::string repo;
    ResolveOwnerRepo(cfg, projectScope, owner, repo);
    if (owner.empty() || repo.empty()) {
        return FeedResult::Err(TrackerErrorInvalidRequest(
            "GitHub activity requires an owner/repo scope (set Owner + Repo in Preferences)."));
    }

    const cpr::Header headers = smatchet::github::BuildGitHubHeaders(auth.Pat);
    const std::string eventsBase = auth.BaseUrl + "/repos/" + owner + "/" + repo + "/issues/events";

    const int kMaxPages = smatchet::limits::Get().GitHubActivityMaxPages; // bounded scan, not a full sync
    for (int page = 1; page <= kMaxPages; ++page) {
        if (cancelled()) {
            break;
        }
        const std::string pageUrl = eventsBase + "?per_page=100&page=" + std::to_string(page);
        const auto fetched =
            TrackerGetJsonOrLogError("GitHubClient", pageUrl, headers, "issue-events fetch",
                                     "account=" + TruncateForLog(accountId, 40), cpr::Parameters(), cancelled);
        if (!fetched) {
            return FeedResult::Err(cancelled() ? TrackerErrorCancelled() : fetched.error());
        }
        const nlohmann::json& events = fetched.value();
        if (!events.is_array()) {
            LOG_ERROR("GitHubClient: issue-events: expected array, got %s", events.type_name());
            return FeedResult::Err(TrackerErrorParse("issue-events: expected array."));
        }
        progress.Total.fetch_add(static_cast<int>(events.size()));
        std::vector<TrackerActivityEntry> entries =
            GitHubActivityFeed::EntriesFromEventsJson(events, accountId, dayFrom, dayTo, owner, repo);
        for (auto& entry : entries) {
            outEntries.push_back(std::move(entry));
        }
        progress.Current.fetch_add(static_cast<int>(events.size()));
        // /issues/events is newest-first — once a page's tail precedes the window,
        // no later page can re-enter it.
        if (GitHubActivityFeed::PageEndsBeforeWindow(events, dayFrom) || events.size() < 100) {
            break;
        }
    }

    return smatchet::activityfeed::Finish(std::move(outEntries), cancelled());
}

Result<std::vector<std::string>, TrackerError> GitHubClient::FetchUserGroupNames(const TrackerConfig& cfg,
                                                                                 const std::string& accountId) {
    using GroupsResult = Result<std::vector<std::string>, TrackerError>;
    std::vector<std::string> outGroupNames;
    const CancelCallback cancelled = ActivityCancelProbe();
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return GroupsResult::Err(TrackerErrorAuth("GitHub PAT is not configured."));
    }
    const std::string org = cfg.GitHubOwner;
    if (org.empty() || accountId.empty()) {
        return GroupsResult::Ok(std::move(outGroupNames));
    }

    const cpr::Header headers = smatchet::github::BuildGitHubHeaders(auth.Pat);
    const Result<nlohmann::json, TrackerError> teams = FetchOrgTeams(auth.BaseUrl, org, headers, cancelled);
    if (!teams) {
        return GroupsResult::Err(teams.error());
    }

    try {
        const int kMaxTeamChecks =
            smatchet::limits::Get().GitHubActivityMaxTeamChecks; // one membership probe per team — sanity bound
        int checked = 0;
        for (const auto& team : teams.value()) {
            if (checked >= kMaxTeamChecks) {
                break;
            }
            if (!team.is_object()) {
                continue; // skip malformed element — later teams may still be valid
            }
            ++checked;
            const std::string slug =
                team.contains("slug") && team["slug"].is_string() ? team["slug"].get<std::string>() : std::string();
            const std::string name =
                team.contains("name") && team["name"].is_string() ? team["name"].get<std::string>() : slug;
            if (slug.empty()) {
                continue;
            }
            const std::string membershipUrl =
                auth.BaseUrl + "/orgs/" + org + "/teams/" + slug + "/memberships/" + UrlEncode(accountId);
            const cpr::Response membership = TrackerGetLogged("GitHubClient", membershipUrl, headers, cancelled);
            if (cancelled()) {
                return GroupsResult::Err(TrackerErrorCancelled());
            }
            if (membership.status_code == 200) {
                outGroupNames.push_back(name);
            } else if (membership.status_code != 404) { // 404: not a member
                // A lost or refused answer is not "not a member", and the next team would only wait as long again.
                return GroupsResult::Err(ClassifyRejectedTrackerResponse(
                    membership, DescribeRejectedResponse("team membership", membership)));
            }
        }
    } catch (const std::exception& ex) {
        return GroupsResult::Err(UnreadableList("org teams", ex.what()));
    }
    return GroupsResult::Ok(std::move(outGroupNames));
}

Result<std::vector<TrackerUser>, TrackerError> GitHubClient::FetchGroupMembers(const TrackerConfig& cfg,
                                                                               const std::string& groupName) {
    using MembersResult = Result<std::vector<TrackerUser>, TrackerError>;
    std::vector<TrackerUser> outMembers;
    const CancelCallback cancelled = ActivityCancelProbe();
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return MembersResult::Err(TrackerErrorAuth("GitHub PAT is not configured."));
    }
    const std::string org = cfg.GitHubOwner;
    if (org.empty() || groupName.empty()) {
        return MembersResult::Ok(std::move(outMembers));
    }

    const cpr::Header headers = smatchet::github::BuildGitHubHeaders(auth.Pat);

    // The members endpoint is slug-addressed; the roster cache hands back the display
    // name FetchUserGroupNames returned — resolve it to a slug via the team list.
    std::string slug;
    const Result<nlohmann::json, TrackerError> teams = FetchOrgTeams(auth.BaseUrl, org, headers, cancelled);
    if (!teams) {
        return MembersResult::Err(teams.error());
    }
    try {
        const std::string wanted = ToLowerAsciiCopy(groupName);
        for (const auto& team : teams.value()) {
            if (!team.is_object()) {
                continue;
            }
            const std::string name =
                team.contains("name") && team["name"].is_string() ? team["name"].get<std::string>() : std::string();
            const std::string teamSlug =
                team.contains("slug") && team["slug"].is_string() ? team["slug"].get<std::string>() : std::string();
            if (ToLowerAsciiCopy(name) == wanted || ToLowerAsciiCopy(teamSlug) == wanted) {
                slug = teamSlug;
                break;
            }
        }
    } catch (const std::exception& ex) {
        return MembersResult::Err(UnreadableList("org teams", ex.what()));
    }
    if (slug.empty()) {
        return MembersResult::Ok(std::move(outMembers));
    }

    const std::string membersUrl = auth.BaseUrl + "/orgs/" + org + "/teams/" + slug + "/members?per_page=100";
    const cpr::Response resp = TrackerGetLogged("GitHubClient", membersUrl, headers, cancelled);
    if (cancelled()) {
        return MembersResult::Err(TrackerErrorCancelled());
    }
    if (resp.status_code != 200) {
        LOG_WARN("GitHubClient: team members unavailable: HTTP %s team=%s", std::to_string(resp.status_code).c_str(),
                 TruncateForLog(slug, 60).c_str());
        TrackerError error = ClassifyRejectedTrackerResponse(resp, DescribeRejectedResponse("team members", resp));
        return IsWithheld(error) ? MembersResult::Ok(std::move(outMembers)) : MembersResult::Err(std::move(error));
    }
    try {
        std::string parseErr;
        const auto members = smatchet::json_safe::ParseBounded(resp.text, parseErr);
        if (!parseErr.empty()) {
            return MembersResult::Err(UnreadableList("team members", parseErr));
        }
        if (!members.is_array()) {
            return MembersResult::Err(UnreadableList("team members", "expected array."));
        }
        for (const auto& member : members) {
            if (!member.is_object() || !member.contains("login") || !member["login"].is_string()) {
                continue;
            }
            TrackerUser u;
            u.AccountId = member["login"].get<std::string>();
            u.DisplayName = u.AccountId; // GitHub member list carries logins only
            outMembers.push_back(std::move(u));
        }
    } catch (const std::exception& ex) {
        return MembersResult::Err(UnreadableList("team members", ex.what()));
    }
    return MembersResult::Ok(std::move(outMembers));
}

void GitHubClient::ClearUserActivity() { activityCancels_.fetch_add(1); }

ITrackerIssueReader::CancelCallback GitHubClient::ActivityCancelProbe() const {
    const unsigned before = activityCancels_.load();
    return [this, before]() { return activityCancels_.load() != before; };
}
