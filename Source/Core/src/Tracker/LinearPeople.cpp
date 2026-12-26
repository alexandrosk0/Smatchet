// The people of a Linear workspace: LinearClient::SearchUsersByQuery, and the profile address a mention is sent as.

#include "ConfigManager.h" // TrackerConfig
#include "LinearClient.h"
#include "LinearIssueSearch.h" // PostLinearGraphQl
#include "LinearMentionPure.h"
#include "LinearMutationPure.h" // StringOrEmpty
#include "Logger.h"
#include "StringUtil.h"
#include "UuidPure.h"

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// One page: the search narrows as the user types, and a text names at most this many people. Disabled accounts are left
// out by Linear.
const char* const kPeopleQuery = "query($filter:UserFilter!,$first:Int!){ users(first:$first, filter:$filter){ "
                                 "nodes{ id name displayName email url isAssignable isMentionable } } }";
constexpr std::size_t kSearchRows = 100;

using PeopleResult = Result<nlohmann::json, TrackerError>;

// The `nodes` list of the people `filter` matches.
PeopleResult FetchPeople(const smatchet::linear::LinearRequestAuth& auth, nlohmann::json filter, std::size_t first) {
    nlohmann::json variables = nlohmann::json::object();
    variables["filter"] = std::move(filter);
    variables["first"] = first;
    PeopleResult answer = smatchet::linear::PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, kPeopleQuery, variables);
    if (!answer) {
        LOG_ERROR("LinearClient: reading people failed — %s", answer.error().Detail.c_str());
        return answer;
    }
    nlohmann::json* node = &answer.value();
    for (const char* const key : {"data", "users", "nodes"}) {
        const auto next = node->find(key); // end() too when *node is no object
        if (next == node->end()) {
            return PeopleResult::Err(TrackerErrorParse("Linear's answer holds no list of people."));
        }
        node = &*next;
    }
    if (!node->is_array()) {
        return PeopleResult::Err(TrackerErrorParse("Linear's answer holds no list of people."));
    }
    nlohmann::json nodes = std::move(*node);
    if (nodes.size() > first) {
        nodes.erase(nodes.begin() + static_cast<nlohmann::json::difference_type>(first), nodes.end()); // not asked for
    }
    return PeopleResult::Ok(std::move(nodes));
}

// Account id -> profile address of the people in `nodes`.
std::unordered_map<std::string, std::string> AddressesOf(const nlohmann::json& nodes) {
    std::unordered_map<std::string, std::string> addresses;
    for (const nlohmann::json& node : nodes) {
        const std::string id = smatchet::linear::StringOrEmpty(node, "id");
        std::string address = smatchet::linear::StringOrEmpty(node, "url");
        if (IsUuid(id) && smatchet::linear::IsProfileAddress(address)) {
            addresses[id] = std::move(address);
        }
    }
    return addresses;
}

bool IsTrue(const nlohmann::json& node, const char* key) {
    const auto it = node.find(key);
    return it != node.end() && it->is_boolean() && it->get<bool>();
}

nlohmann::json Condition(const char* field, const char* comparison, const std::string& text) {
    nlohmann::json condition = nlohmann::json::object();
    condition[field][comparison] = text;
    return condition;
}

} // namespace

// SMATCHET_DEVIATION(rule=duplication; reason=user-search prologue shared with GitHubPeople.cpp, an independent client; owner=tracker-backend; revisit=never)
Result<std::vector<TrackerUser>, TrackerError> LinearClient::SearchUsersByQuery(const TrackerConfig& cfg,
                                                                                const std::string& query) {
    using UsersResult = Result<std::vector<TrackerUser>, TrackerError>;
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    if (auth.ApiKey.empty()) {
        return UsersResult::Err(TrackerErrorAuth(smatchet::linear::kApiKeyMissingError));
    }
    const std::string wanted = TrimCopy(query);
    if (wanted.empty()) {
        return UsersResult::Ok(std::vector<TrackerUser>());
    }
    nlohmann::json filter = nlohmann::json::object();
    filter["or"] = nlohmann::json::array({Condition("name", "containsIgnoreCaseAndAccent", wanted),
                                          Condition("displayName", "containsIgnoreCaseAndAccent", wanted),
                                          Condition("email", "startsWithIgnoreCase", wanted)});
    const PeopleResult people = FetchPeople(auth, std::move(filter), kSearchRows);
    if (!people) {
        return UsersResult::Err(people.error());
    }
    std::vector<TrackerUser> users;
    users.reserve(people.value().size());
    for (const nlohmann::json& node : people.value()) {
        TrackerUser user;
        user.AccountId = smatchet::linear::StringOrEmpty(node, "id");
        // The ids are used for both, so whoever can only be mentioned or only be assigned is left out.
        if (!IsUuid(user.AccountId) || !IsTrue(node, "isAssignable") || !IsTrue(node, "isMentionable")) {
            continue;
        }
        // The display name, as rows and the assignee list show it.
        user.DisplayName = smatchet::linear::StringOrEmpty(node, "displayName");
        if (user.DisplayName.empty()) {
            user.DisplayName = smatchet::linear::StringOrEmpty(node, "name");
        }
        user.EmailAddress = smatchet::linear::StringOrEmpty(node, "email");
        users.push_back(std::move(user));
    }
    RememberProfileAddresses(AddressesOf(people.value()));
    return UsersResult::Ok(std::move(users));
}

void LinearClient::RememberProfileAddresses(const ProfileAddresses& addresses) {
    constexpr std::size_t kMaxRemembered = 5000; // far more than anybody looks up in one session
    std::lock_guard<std::mutex> lock(profileAddressesMutex_);
    if (profileAddresses_.size() > kMaxRemembered) {
        profileAddresses_.clear();
    }
    for (const auto& person : addresses) {
        profileAddresses_[person.first] = person.second;
    }
}

std::string LinearClient::WithKnownMentions(const std::string& markdown) const {
    return smatchet::linear::MentionTokensToAddresses(
        markdown,
        [this](const std::string& id) {
            std::lock_guard<std::mutex> lock(profileAddressesMutex_);
            const auto known = profileAddresses_.find(id);
            return known == profileAddresses_.end() ? std::string() : known->second;
        },
        smatchet::linear::UnknownMention::Keep);
}

Result<std::string, TrackerError> LinearClient::MentionsForSending(const smatchet::linear::LinearRequestAuth& auth,
                                                                   const std::string& markdown) {
    // Asked anew every time, not taken from the remembered ones: an address holds a name, which can have passed to
    // somebody else, and the key can be of another workspace by now.
    const std::vector<std::string> ids = smatchet::linear::MentionedPeople(markdown);
    ProfileAddresses addresses;
    if (!ids.empty()) {
        nlohmann::json filter = nlohmann::json::object();
        filter["id"]["in"] = ids;
        const PeopleResult people = FetchPeople(auth, std::move(filter), ids.size());
        if (!people) {
            TrackerError error = people.error();
            error.RequestNotSent = true; // the write this text is for
            return Result<std::string, TrackerError>::Err(std::move(error));
        }
        addresses = AddressesOf(people.value());
        RememberProfileAddresses(addresses);
    }
    return Result<std::string, TrackerError>::Ok(smatchet::linear::MentionTokensToAddresses(
        markdown,
        [&addresses](const std::string& id) {
            const auto known = addresses.find(id);
            return known == addresses.end() ? std::string() : known->second;
        },
        smatchet::linear::UnknownMention::PlainName));
}

TrackerError LinearClient::PutMentionsIn(const smatchet::linear::LinearRequestAuth& auth, nlohmann::json& issueInput) {
    const auto description = issueInput.is_object() ? issueInput.find("description") : issueInput.end();
    if (description == issueInput.end() || !description->is_string()) {
        return TrackerError::Ok();
    }
    Result<std::string, TrackerError> text = MentionsForSending(auth, description->get<std::string>());
    if (!text) {
        return text.error();
    }
    *description = std::move(text.value());
    return TrackerError::Ok();
}
