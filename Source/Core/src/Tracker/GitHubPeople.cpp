// The people of a repository: GitHubClient::SearchUsersByQuery, and watching an issue.

#include "ConfigManager.h" // TrackerConfig
#include "GitHubClient.h"
#include "GitHubClientHelpers.h"
#include "GitHubProjectsV2.h" // RunGraphQlQuery
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace {

// Who can be assigned, not everyone who can be mentioned: the ids are used for both, and whoever can be assigned can
// be mentioned. GitHub compares `query` with logins and names. One page: the search narrows as the user types.
const char* const kPeopleQuery = R"GQL(
query($owner: String!, $repo: String!, $query: String!) {
  repository(owner: $owner, name: $repo) {
    assignableUsers(first: 100, query: $query) {
      nodes { login }
    }
  }
}
)GQL";

const char* const kWatchStateQuery = R"GQL(
query($owner: String!, $repo: String!, $number: Int!) {
  repository(owner: $owner, name: $repo) {
    issueOrPullRequest(number: $number) {
      ... on Issue { id viewerSubscription }
      ... on PullRequest { id viewerSubscription }
    }
  }
}
)GQL";

const char* const kWatchMutation = R"GQL(
mutation($id: ID!) {
  updateSubscription(input: {subscribableId: $id, state: SUBSCRIBED}) {
    subscribable { viewerSubscription }
  }
}
)GQL";

// The object at `path` below `answer`, or null when a step is missing or no object.
const nlohmann::json* ObjectAt(const nlohmann::json& answer, std::initializer_list<const char*> path) {
    const nlohmann::json* at = &answer;
    for (const char* const key : path) {
        const auto next = at->find(key); // end() too when *at is no object
        if (next == at->end() || !next->is_object()) {
            return nullptr;
        }
        at = &*next;
    }
    return at;
}

bool IsSubscribed(const nlohmann::json& node) {
    const auto state = node.find("viewerSubscription");
    return state != node.end() && state->is_string() && *state == "SUBSCRIBED";
}

} // namespace

Result<std::vector<TrackerUser>, TrackerError> GitHubClient::FetchIssueWatchers(const TrackerConfig& /*cfg*/,
                                                                                const std::string& /*issueKey*/) {
    return Result<std::vector<TrackerUser>, TrackerError>::Err(
        TrackerErrorInvalidRequest("GitHub does not say who watches an issue. It can still be watched from Smatchet."));
}

TrackerError GitHubClient::AddIssueWatcher(const TrackerConfig& cfg, const std::string& issueKey) {
    const auto resolved = WriteAuth(cfg);
    TrackerError error;
    smatchet::github::ParsedIssueKey parsed;
    if (!resolved) {
        error = resolved.error();
    } else if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        error = TrackerErrorInvalidRequest("Only an issue or a pull request can be watched, not " + issueKey + ".");
    }
    if (!error.IsOk()) {
        error.RequestNotSent = true;
        return error;
    }
    const smatchet::github::GitHubRequestAuth& auth = resolved.value();
    nlohmann::json variables = nlohmann::json::object();
    variables["owner"] = parsed.Owner;
    variables["repo"] = parsed.Repo;
    variables["number"] = parsed.Number;
    const Result<nlohmann::json, TrackerError> found = smatchet::github::RunGraphQlQuery(
        auth.BaseUrl, auth.Pat, kWatchStateQuery, variables, "watch lookup", /*tolerateErrors=*/false);
    const nlohmann::json* const issue =
        found ? ObjectAt(found.value(), {"data", "repository", "issueOrPullRequest"}) : nullptr;
    const auto id = issue != nullptr ? issue->find("id") : nlohmann::json::const_iterator();
    if (issue == nullptr || id == issue->end() || !id->is_string()) {
        error = found ? TrackerErrorParse("GitHub's answer does not hold " + issueKey + ".") : found.error();
        error.RequestNotSent = true; // the write this lookup is for
        return error;
    }
    if (IsSubscribed(*issue)) {
        return TrackerError::Ok();
    }
    variables = nlohmann::json::object();
    variables["id"] = *id;
    // A lost reply is not sent again here. The offline queue may do it later, which is safe: it sets a state.
    const Result<nlohmann::json, TrackerError> answer = smatchet::github::RunGraphQlQuery(
        auth.BaseUrl, auth.Pat, kWatchMutation, variables, "watch", /*tolerateErrors=*/false);
    if (!answer) {
        return answer.error();
    }
    const nlohmann::json* const now = ObjectAt(answer.value(), {"data", "updateSubscription", "subscribable"});
    if (now == nullptr || !IsSubscribed(*now)) {
        return TrackerErrorParse("GitHub did not confirm that " + issueKey + " is watched.");
    }
    return TrackerError::Ok();
}

Result<std::vector<TrackerUser>, TrackerError> GitHubClient::SearchUsersByQuery(const TrackerConfig& cfg,
                                                                                const std::string& query) {
    using UsersResult = Result<std::vector<TrackerUser>, TrackerError>;
    const smatchet::github::GitHubRequestAuth auth = ResolveAuth(&cfg);
    if (auth.Pat.empty()) {
        return UsersResult::Err(TrackerErrorAuth("GitHub PAT is not configured."));
    }
    if (cfg.GitHubOwner.empty() || cfg.GitHubRepo.empty()) {
        return UsersResult::Err(TrackerErrorInvalidRequest(
            "Set the GitHub owner and repository in Preferences > Tracker to search for people."));
    }
    const std::string wanted = TrimCopy(query);
    if (wanted.empty()) {
        return UsersResult::Ok(std::vector<TrackerUser>());
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["owner"] = cfg.GitHubOwner;
    variables["repo"] = cfg.GitHubRepo;
    variables["query"] = wanted;
    const Result<nlohmann::json, TrackerError> answer = smatchet::github::RunGraphQlQuery(
        auth.BaseUrl, auth.Pat, kPeopleQuery, variables, "people search", /*tolerateErrors=*/false);
    if (!answer) {
        return UsersResult::Err(answer.error());
    }
    const nlohmann::json* const people = ObjectAt(answer.value(), {"data", "repository", "assignableUsers"});
    const auto nodes = people != nullptr ? people->find("nodes") : nlohmann::json::const_iterator();
    if (people == nullptr || nodes == people->end() || !nodes->is_array()) {
        return UsersResult::Err(TrackerErrorParse("GitHub people search: the answer holds no list of people."));
    }
    std::vector<TrackerUser> users;
    users.reserve(nodes->size());
    for (const nlohmann::json& node : *nodes) {
        const auto login = node.is_object() ? node.find("login") : node.end();
        if (login == node.end() || !login->is_string()) {
            continue;
        }
        TrackerUser user;
        user.AccountId = login->get<std::string>();
        if (!smatchet::github::IsGitHubLogin(user.AccountId)) {
            continue;
        }
        // The login, also as the name shown: rows hold logins, and a picked name is written into a search query.
        user.DisplayName = user.AccountId;
        users.push_back(std::move(user));
    }
    return UsersResult::Ok(std::move(users));
}
