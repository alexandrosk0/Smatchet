#pragma once

// A scripted GitHub server on the loopback address, with a client for it, and the answers its GraphQL API gives.

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace smatchet_tests {
namespace github {

const char* const kGraphQlPath = "/graphql";

inline nlohmann::json Node(const std::string& repo, int number, const std::string& title) {
    nlohmann::json node = nlohmann::json::object();
    node["__typename"] = "Issue";
    node["number"] = number;
    node["title"] = title;
    node["state"] = "OPEN";
    node["repository"]["name"] = repo;
    node["repository"]["owner"]["login"] = "o";
    return node;
}

inline nlohmann::json SearchPage(const std::vector<nlohmann::json>& nodes) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["search"]["issueCount"] = nodes.size();
    page["data"]["search"]["nodes"] = nodes;
    page["data"]["search"]["pageInfo"]["hasNextPage"] = false;
    return page;
}

// Gives each GraphQL request the answer of `Answer(request)`.
struct GitHubSite {
    // Declared before the fixture, whose server thread uses them until it stops.
    std::function<nlohmann::json(const nlohmann::json&)> Answer;
    smatchet_tests::HttpRequestCapture Capture;
    JiraCatalogHttpFixture Fixture;
    TrackerConfig Config;
    GitHubClient Client{"http://bogus.invalid", "ctor-pat"};

    GitHubSite() {
        Config.TrackerType = "GitHub";
        Config.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(Fixture.Port());
        Config.GitHubPat = "live-pat";
        Config.GitHubOwner = "o";
        Config.GitHubRepo = "r";
        Fixture.ScriptHandler(
            kGraphQlPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                return Answer(nlohmann::json::parse(req.body));
            },
            "POST");
    }

    std::vector<CachedTicket> View(std::string& error, bool& complete) {
        return Client.FetchIssues(&complete, &Config, nullptr, &error, nullptr, nullptr);
    }

    Result<std::vector<CachedTicket>, TrackerError> Children(const std::vector<std::string>& parents, bool& truncated) {
        return Client.FetchChildrenOfKeysReportingTruncation(
            Config, parents, ViewsStore(), []() { return false; }, truncated);
    }
};

inline nlohmann::json NotFound(const std::string& alias) {
    nlohmann::json error = nlohmann::json::object();
    error["type"] = "NOT_FOUND";
    error["message"] = "Could not resolve to a Repository";
    error["path"] = std::vector<std::string>{alias};
    return error;
}

inline bool Asks(const nlohmann::json& request, const char* what) {
    return request["query"].get<std::string>().find(what) != std::string::npos;
}

// Answers a query over aliased issues: `issueOf(number)` for each of them, null when it is gone.
inline nlohmann::json PerIssue(const nlohmann::json& request, const std::function<nlohmann::json(int)>& issueOf) {
    nlohmann::json answer = nlohmann::json::object();
    for (int i = 0; request["variables"].contains("n" + std::to_string(i)); ++i) {
        const std::string alias = "i" + std::to_string(i);
        const nlohmann::json issue = issueOf(request["variables"]["n" + std::to_string(i)].get<int>());
        answer["data"][alias]["issueOrPullRequest"] = issue;
        if (issue.is_null()) {
            answer["errors"].push_back(NotFound(alias));
        }
    }
    return answer;
}

} // namespace github
} // namespace smatchet_tests
