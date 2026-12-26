// A fake tracker that answers a keyed read as JiraClient does: only the fields the views ask for are in the answer,
// built with Jira's own field list and mapping code from one scripted issue.
#pragma once

#include "FakeTrackerClient.h"

#include "Tracker/JiraIssueMappingPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {

class JiraFieldListTracker : public FakeTrackerClient {
  public:
    /// The issue's `fields` on the server. The issue answers to any key it is asked for.
    nlohmann::json ServerFields = nlohmann::json::object();
    /// The key it answers with, when that is not the one it was asked for (a moved issue).
    std::string AnswerKey;
    int KeyedReads = 0;

    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& /*cfg*/,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override {
        ++KeyedReads;
        std::vector<std::string> requested;
        std::vector<std::string> selected;
        smatchet::jira::BuildFetchFieldListsFromView(views, requested, selected);
        REQUIRE(issueKeys.size() == 1);
        nlohmann::json issue = {{"key", AnswerKey.empty() ? issueKeys.front() : AnswerKey},
                                {"fields", nlohmann::json::object()}};
        for (const std::string& field : requested) {
            if (ServerFields.contains(field)) {
                issue["fields"][field] = ServerFields[field];
            }
        }
        std::vector<CachedTicket> out;
        REQUIRE(smatchet::jira::AppendCachedTicketFromJiraSearchIssue(
            issue, selected, [](const std::string&, nlohmann::json&) { return false; }, out));
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(out));
    }
};

} // namespace smatchet_tests
