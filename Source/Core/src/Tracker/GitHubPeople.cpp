// The people of a repository: GitHubClient::SearchUsersByQuery.

#include "ConfigManager.h" // TrackerConfig
#include "GitHubClient.h"
#include "GitHubClientHelpers.h"
#include "GitHubProjectsV2.h" // RunGraphQlQuery
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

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

} // namespace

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
    const nlohmann::json* nodes = &answer.value();
    for (const char* const key : {"data", "repository", "assignableUsers", "nodes"}) {
        const auto next = nodes->find(key); // end() too when *nodes is no object
        if (next == nodes->end()) {
            nodes = nullptr;
            break;
        }
        nodes = &*next;
    }
    if (nodes == nullptr || !nodes->is_array()) {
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
