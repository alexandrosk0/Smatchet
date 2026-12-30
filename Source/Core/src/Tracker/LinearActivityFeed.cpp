// What the User Info window shows about a person on Linear: recent changes, teams, and who is in a team.

#include "ConfigManager.h" // TrackerConfig
#include "LinearClient.h"
#include "LinearGraphQl.h"
#include "LinearIssueMappingPure.h"
#include "LinearIssueSearch.h"
#include "LinearMutationPure.h" // StringOrEmpty
#include "Logger.h"
#include "UuidPure.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kMaxTeams = 50;
constexpr std::size_t kMaxMembers = 250; // the most one page holds

const char* const kUserTeamsQuery =
    "query($id:String!,$first:Int!){ user(id:$id){ teams(first:$first){ nodes{ name key } } } }";
const char* const kTeamMembersQuery =
    "query($filter:TeamFilter!,$first:Int!){ teams(first:1, filter:$filter){ nodes{ key "
    "members(first:$first){ nodes{ id name displayName email } } } } }";

using RowsResult = Result<nlohmann::json, TrackerError>;

// `connection.nodes`, at most `limit` of them; an answer without that list is an error and never "none".
RowsResult NodesOf(const nlohmann::json& owner, const char* connection, std::size_t limit) {
    const nlohmann::json::json_pointer path(std::string("/") + connection + "/nodes");
    if (!owner.contains(path) || !owner.at(path).is_array()) {
        return RowsResult::Err(TrackerErrorParse(std::string("Linear's answer holds no list of ") + connection + "."));
    }
    nlohmann::json nodes = owner.at(path);
    if (nodes.size() > limit) {
        nodes.erase(nodes.begin() + static_cast<nlohmann::json::difference_type>(limit), nodes.end());
    }
    return RowsResult::Ok(std::move(nodes));
}

// "Engine (ENG)" -> "ENG"; empty when there is no key.
std::string TeamKeyOf(const std::string& groupName) {
    const std::size_t open = groupName.rfind(" (");
    if (open == std::string::npos || groupName.back() != ')') {
        return std::string();
    }
    return groupName.substr(open + 2, groupName.size() - open - 3);
}

TrackerError UnknownPerson() {
    return TrackerErrorInvalidRequest("Linear's id of this person is not known. Reload the fields and try again.");
}

} // namespace

// SMATCHET_DEVIATION(rule=duplication; reason=same ITrackerActivity signature as the other clients; owner=tracker-backend; revisit=never)
Result<std::vector<TrackerActivityEntry>, TrackerError>
LinearClient::FetchUserActivity(const TrackerConfig& cfg, const std::string& accountId, const std::string& dayFrom,
                                const std::string& dayTo, const std::string& /*projectScope*/,
                                TrackerActivityProgress& progress, const ActivityCancelled& cancelled) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    const std::function<bool()> stopped = activityCancels_.Probe(cancelled);
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return FeedResult::Err(auth.error());
    }
    if (!IsUuid(accountId)) {
        return FeedResult::Err(UnknownPerson());
    }
    smatchet::linear::ActivityQuery wanted;
    wanted.TeamId = cfg.LinearTeamId;
    wanted.TeamKey = cfg.LinearTeamKey;
    wanted.AccountId = accountId;
    wanted.DayFrom = dayFrom;
    wanted.DayTo = dayTo;
    return smatchet::linear::FetchActivityViaGraphQl(auth.value(), wanted, progress, stopped);
}

Result<std::vector<std::string>, TrackerError> LinearClient::FetchUserGroupNames(const TrackerConfig& cfg,
                                                                                 const std::string& accountId,
                                                                                 const ActivityCancelled& cancelled) {
    using NamesResult = Result<std::vector<std::string>, TrackerError>;
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return NamesResult::Err(auth.error());
    }
    if (!IsUuid(accountId)) {
        return NamesResult::Err(UnknownPerson());
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = accountId;
    variables["first"] = kMaxTeams;
    const RowsResult user =
        smatchet::linear::PostLinearObjectQuery(auth.value(), kUserTeamsQuery, variables, "user", cancelled);
    if (!user) {
        return NamesResult::Err(user.error());
    }
    const RowsResult teams = NodesOf(user.value(), "teams", kMaxTeams);
    if (!teams) {
        return NamesResult::Err(teams.error());
    }
    std::vector<std::string> names;
    for (const nlohmann::json& team : teams.value()) {
        const std::string key = smatchet::linear::StringOrEmpty(team, "key");
        if (!key.empty()) { // two teams can have one name, so the key is part of it
            names.push_back(smatchet::linear::StringOrEmpty(team, "name") + " (" + key + ")");
        }
    }
    return NamesResult::Ok(std::move(names));
}

Result<std::vector<TrackerUser>, TrackerError> LinearClient::FetchGroupMembers(const TrackerConfig& cfg,
                                                                               const std::string& groupName,
                                                                               const ActivityCancelled& cancelled) {
    using MembersResult = Result<std::vector<TrackerUser>, TrackerError>;
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return MembersResult::Err(auth.error());
    }
    const std::string key = TeamKeyOf(groupName);
    if (key.empty()) {
        return MembersResult::Err(TrackerErrorInvalidRequest("Not a Linear team (expected \"Name (KEY)\")."));
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["filter"]["key"]["eq"] = key;
    variables["first"] = kMaxMembers;
    const Result<nlohmann::json, TrackerError> data =
        smatchet::linear::PostLinearQuery(auth.value(), kTeamMembersQuery, variables, cancelled);
    if (!data) {
        return MembersResult::Err(data.error());
    }
    const RowsResult teams = NodesOf(data.value(), "teams", 1);
    if (!teams) {
        return MembersResult::Err(teams.error());
    }
    if (teams.value().empty() || smatchet::linear::StringOrEmpty(teams.value()[0], "key") != key) {
        return MembersResult::Err(TrackerErrorNotFound("Linear does not show this team."));
    }
    const RowsResult people = NodesOf(teams.value()[0], "members", kMaxMembers);
    if (!people) {
        return MembersResult::Err(people.error());
    }
    if (people.value().size() == kMaxMembers) {
        LOG_WARN("LinearClient: only the first %zu members of a team are listed", kMaxMembers);
    }
    std::vector<TrackerUser> members;
    members.reserve(people.value().size());
    for (const nlohmann::json& person : people.value()) {
        TrackerUser member;
        member.AccountId = smatchet::linear::StringOrEmpty(person, "id");
        member.DisplayName = smatchet::linear::LinearPersonName(person);
        member.EmailAddress = smatchet::linear::StringOrEmpty(person, "email");
        if (!member.AccountId.empty()) {
            members.push_back(std::move(member));
        }
    }
    return MembersResult::Ok(std::move(members));
}

void LinearClient::ClearUserActivity() { activityCancels_.CancelRunning(); }
