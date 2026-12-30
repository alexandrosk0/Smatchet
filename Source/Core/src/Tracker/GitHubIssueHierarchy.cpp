#include "GitHubIssueHierarchy.h"
#include "StringUtil.h"

#include "GitHubHistoryPure.h"
#include "GitHubIssueSearch.h" // GitHubIssueSelection
#include "GitHubIssueSearchMapping.h"
#include "GitHubProjectsV2.h" // RunGraphQlQuery
#include "Logger.h"
#include "ParentHierarchyPure.h"
#include "Tracker/TrackerHttpPure.h" // RedactHttpBodyForLog
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smatchet {
namespace github {

namespace {

constexpr std::size_t kIssuesPerRequest = 100;
constexpr std::size_t kTimelinesPerRequest = 25;
constexpr std::size_t kParentsPerRequest = 10;     // whose sub-issues are read at once
constexpr std::int64_t kSubIssuesPerRequest = 100; // as many rows as a page of the search has

// What GitHub calls a name in a query that it does not know: a field, a type, or a value of an enum.
bool IsUnknownNameCode(const std::string& code) {
    return code == "undefinedField" || code == "undefinedType" || code == "argumentLiteralsIncompatible";
}

std::string StringMember(const nlohmann::json& object, const char* key) {
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The entries of `errors`, or an empty list.
const nlohmann::json& ErrorsOf(const nlohmann::json& answer) {
    static const nlohmann::json kNone = nlohmann::json::array();
    const auto errors = answer.is_object() ? answer.find("errors") : answer.end();
    return answer.is_object() && errors != answer.end() && errors->is_array() ? *errors : kNone;
}

// True for an error that says only that something is gone or not for this user to see. Such an error names its place in
// the answer; `path` gets it, as text ("i0/issueOrPullRequest/subIssues/nodes/1").
bool IsHiddenOrGone(const nlohmann::json& error, std::vector<std::string>& path) {
    const std::string type = StringMember(error, "type");
    path.clear();
    if (type != "FORBIDDEN" && type != "NOT_FOUND") {
        return false;
    }
    const auto steps = error.find("path");
    if (steps == error.end() || !steps->is_array()) {
        return false;
    }
    for (const nlohmann::json& step : *steps) {
        path.push_back(step.is_string() ? step.get<std::string>() : std::string());
    }
    return !path.empty();
}

std::string RedactedErrors(const nlohmann::json& answer) { return RedactHttpBodyForLog(ExtractGraphQlErrors(answer)); }

// What the errors beside the data mean for the issues that were asked for. False when one is more than an issue that is
// gone (then its alias goes into `gone`), or a sub-issue, a parent or a part of an event the user may not see.
bool OnlyHarmlessErrors(const nlohmann::json& answer, std::unordered_set<std::string>& gone) {
    const auto listed = answer.find("errors");
    if (listed != answer.end() && !listed->is_null() && !listed->is_array()) {
        return false;
    }
    for (const nlohmann::json& error : ErrorsOf(answer)) {
        std::vector<std::string> path;
        if (!IsHiddenOrGone(error, path)) {
            return false;
        }
        if (path.size() <= 2) { // the repository, or the issue in it
            if (StringMember(error, "type") != "NOT_FOUND") {
                return false;
            }
            gone.insert(path[0]);
            continue;
        }
        const bool subIssue = path.size() >= 5 && path[2] == "subIssues" && path[3] == "nodes";
        const bool parent = path[2] == "parent" || (subIssue && path.size() > 5 && path[5] == "parent");
        // Something an event names, as its label or the parent it is about; not the whole timeline.
        const bool inEvent = path.size() > 5 && path[2] == "timelineItems" && path[3] == "nodes";
        if (!parent && !inEvent && !(subIssue && path.size() == 5)) {
            return false;
        }
    }
    return true;
}

// The keys that can name an issue.
std::vector<ParsedIssueKey> IssueKeys(const std::vector<std::string>& keys) {
    std::vector<ParsedIssueKey> parsed;
    for (const std::string& key : keys) {
        ParsedIssueKey one;
        if (ParseGitHubIssueKey(key, one) && one.Number <= (std::numeric_limits<std::int32_t>::max)()) {
            parsed.push_back(std::move(one));
        }
    }
    return parsed;
}

struct IssuesAnswer {
    bool Supported = true;
    std::vector<nlohmann::json> Issues; // one for each key: null when it is gone, empty when nothing was selected of it
};

// `selection` of the issues keys[begin, end), in one request, and `ofPullRequests` of the pull requests among them.
Result<IssuesAnswer, TrackerError> ReadIssues(const GitHubRequestAuth& auth, const std::vector<ParsedIssueKey>& keys,
                                              std::size_t begin, std::size_t end, const std::string& selection,
                                              const std::function<bool()>& shouldCancel,
                                              const std::string& ofPullRequests = std::string()) {
    using AnswerResult = Result<IssuesAnswer, TrackerError>;
    if (shouldCancel && shouldCancel()) {
        return AnswerResult::Err(TrackerErrorCancelled());
    }
    const std::string fragments = "... on Issue{" + selection + "}" +
                                  (ofPullRequests.empty() ? "" : " ... on PullRequest{" + ofPullRequests + "}");
    std::string declarations;
    std::string body;
    nlohmann::json variables = nlohmann::json::object();
    for (std::size_t i = begin; i < end; ++i) {
        const std::string n = std::to_string(i - begin);
        declarations += "$o" + n + ":String!,$r" + n + ":String!,$n" + n + ":Int!,";
        body += "i" + n + ":repository(owner:$o" + n + ",name:$r" + n + "){issueOrPullRequest(number:$n" + n + "){" +
                fragments + "}}\n";
        variables["o" + n] = keys[i].Owner;
        variables["r" + n] = keys[i].Repo;
        variables["n" + n] = keys[i].Number;
    }
    const std::string document = "query(" + declarations + "){\n" + body + "}";
    // One issue that is gone is an error beside the data of the others.
    Result<nlohmann::json, TrackerError> answer = RunGraphQlQuery(auth.BaseUrl, auth.Pat, document.c_str(), variables,
                                                                  "issues", /*tolerateErrors=*/true, shouldCancel);
    if (!answer) {
        TrackerError error = answer.error();
        if (error.Kind == TrackerErrorKind::InvalidRequest || error.Kind == TrackerErrorKind::NotFound) {
            error.Kind = TrackerErrorKind::Unknown;
        }
        error.Detail = RedactHttpBodyForLog(error.Detail);
        return AnswerResult::Err(std::move(error));
    }
    IssuesAnswer out;
    if (IsUnknownFieldAnswer(answer.value())) {
        out.Supported = false;
        return AnswerResult::Ok(std::move(out));
    }
    std::unordered_set<std::string> gone;
    if (!OnlyHarmlessErrors(answer.value(), gone)) {
        return AnswerResult::Err(TrackerErrorUnknown("GitHub GraphQL error: " + RedactedErrors(answer.value())));
    }
    const auto data = answer.value().find("data");
    for (std::size_t i = begin; i < end; ++i) {
        const std::string alias = "i" + std::to_string(i - begin);
        if (gone.count(alias) != 0) {
            out.Issues.push_back(nlohmann::json());
            continue;
        }
        const nlohmann::json::json_pointer path("/" + alias + "/issueOrPullRequest");
        if (data == answer.value().end() || !data->contains(path) || !data->at(path).is_object()) {
            // Taken for an issue that is gone, it would cost the cached rows below it.
            return AnswerResult::Err(TrackerErrorParse("GitHub left out an issue it was asked about"));
        }
        out.Issues.push_back(std::move(data->at(path)));
    }
    return AnswerResult::Ok(std::move(out));
}

struct ParentIssue {
    ParsedIssueKey Key;
    std::int64_t SubIssues = 0;
};

// Those of `keys` that have sub-issues. Only the numbers are read, which costs GitHub next to nothing: most issues of a
// view have none.
Result<std::vector<ParentIssue>, TrackerError> FindParents(const GitHubRequestAuth& auth,
                                                           const std::vector<ParsedIssueKey>& keys,
                                                           const std::function<bool()>& shouldCancel) {
    using ParentsResult = Result<std::vector<ParentIssue>, TrackerError>;
    std::vector<ParentIssue> parents;
    for (std::size_t begin = 0; begin < keys.size(); begin += kIssuesPerRequest) {
        const std::size_t end = (std::min)(keys.size(), begin + kIssuesPerRequest);
        const Result<IssuesAnswer, TrackerError> answer =
            ReadIssues(auth, keys, begin, end, "subIssuesSummary{total}", shouldCancel);
        if (!answer) {
            return ParentsResult::Err(answer.error());
        }
        if (!answer.value().Supported) {
            LOG_INFO("GitHubIssueHierarchy: this GitHub server has no sub-issues");
            return ParentsResult::Ok({});
        }
        for (std::size_t i = begin; i < end; ++i) {
            const nlohmann::json& issue = answer.value().Issues[i - begin];
            if (!issue.is_object() || issue.empty()) {
                continue; // gone, or a pull request
            }
            const nlohmann::json::json_pointer path("/subIssuesSummary/total");
            if (!issue.contains(path) || !issue.at(path).is_number_integer()) {
                return ParentsResult::Err(TrackerErrorParse("GitHub gave no readable number of sub-issues"));
            }
            const std::int64_t total = issue.at(path).get<std::int64_t>();
            if (total < 0) {
                return ParentsResult::Err(TrackerErrorParse("GitHub gave no readable number of sub-issues"));
            }
            ParentIssue parent;
            parent.Key = keys[i];
            parent.SubIssues = (std::min)(total, kSubIssuesPerRequest); // no more than that are read
            if (total > 0) {
                parents.push_back(std::move(parent));
            }
        }
    }
    return ParentsResult::Ok(std::move(parents));
}

// Appends the sub-issues of one parent. False when some were not read.
bool AppendSubIssues(const nlohmann::json& issue, std::vector<CachedTicket>& rows) {
    const nlohmann::json::json_pointer nodesPath("/subIssues/nodes");
    const nlohmann::json::json_pointer nextPath("/subIssues/pageInfo/hasNextPage");
    if (issue.is_null()) {
        return true; // gone since its sub-issues were counted
    }
    if (!issue.contains(nodesPath) || !issue.at(nodesPath).is_array()) {
        return false;
    }
    const nlohmann::json& nodes = issue.at(nodesPath);
    if (nodes.size() > static_cast<std::size_t>(kSubIssuesPerRequest)) {
        return false; // more than was asked for: not GitHub's answer, and no limit on the memory it would take
    }
    // A null is a sub-issue the user may not see.
    const auto hidden = static_cast<std::size_t>(
        std::count_if(nodes.begin(), nodes.end(), [](const nlohmann::json& node) { return node.is_null(); }));
    std::vector<CachedTicket> found =
        MapGraphQlNodesToTickets(nodes, std::string(), std::string(), /*includePullRequests=*/false);
    found.erase(std::remove_if(found.begin(), found.end(),
                               [](const CachedTicket& row) {
                                   ParsedIssueKey key;
                                   return !ParseGitHubIssueKey(row.id, key);
                               }),
                found.end());
    const bool allRead = found.size() + hidden == nodes.size();
    rows.insert(rows.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    return allRead && issue.contains(nextPath) && issue.at(nextPath) == false;
}

} // namespace

bool IsUnknownFieldAnswer(const nlohmann::json& answer) {
    const auto data = answer.is_object() ? answer.find("data") : answer.end();
    if (!answer.is_object() || (data != answer.end() && !data->is_null())) {
        return false; // a refused query has no data
    }
    const nlohmann::json& errors = ErrorsOf(answer);
    return std::any_of(errors.begin(), errors.end(), [](const nlohmann::json& error) {
        const auto extensions = error.is_object() ? error.find("extensions") : error.end();
        return error.is_object() && extensions != error.end() && IsUnknownNameCode(StringMember(*extensions, "code"));
    });
}

bool OnlyParentsHidden(const nlohmann::json& answer) {
    const nlohmann::json& errors = ErrorsOf(answer);
    const auto data = answer.is_object() ? answer.find("data") : answer.end();
    return !errors.empty() && data != answer.end() && data->is_object() &&
           std::all_of(errors.begin(), errors.end(), [](const nlohmann::json& error) {
               std::vector<std::string> path; // search, nodes, the index of the issue, parent
               return IsHiddenOrGone(error, path) && path.size() > 3 && path[3] == "parent";
           });
}

Result<SubIssueRows, TrackerError> FetchSubIssues(const GitHubRequestAuth& auth,
                                                  const std::vector<std::string>& parentKeys,
                                                  const std::function<bool()>& shouldCancel) {
    using RowsResult = Result<SubIssueRows, TrackerError>;
    const Result<std::vector<ParentIssue>, TrackerError> parents =
        FindParents(auth, IssueKeys(parentKeys), shouldCancel);
    if (!parents) {
        return RowsResult::Err(parents.error());
    }
    const std::string selection = "subIssues(first:" + std::to_string(kSubIssuesPerRequest) +
                                  "){pageInfo{hasNextPage} nodes{__typename " +
                                  GitHubIssueSelection(/*withParent=*/true) + "}}";
    SubIssueRows out;
    std::vector<ParsedIssueKey> batch;
    std::int64_t expected = 0;
    for (std::size_t i = 0; i < parents.value().size(); ++i) {
        batch.push_back(parents.value()[i].Key);
        expected += parents.value()[i].SubIssues;
        const bool last = i + 1 == parents.value().size();
        if (!last && batch.size() < kParentsPerRequest &&
            expected + parents.value()[i + 1].SubIssues <= kSubIssuesPerRequest) {
            continue;
        }
        const Result<IssuesAnswer, TrackerError> answer =
            ReadIssues(auth, batch, 0, batch.size(), selection, shouldCancel);
        if (!answer) {
            return RowsResult::Err(answer.error());
        }
        out.Complete = out.Complete && answer.value().Supported;
        for (const nlohmann::json& issue : answer.value().Issues) {
            out.Complete = AppendSubIssues(issue, out.Rows) && out.Complete;
        }
        batch.clear();
        expected = 0;
    }
    LOG_INFO("GitHubIssueHierarchy: %zu issues, %zu with sub-issues, %zu sub-issues", parentKeys.size(),
             parents.value().size(), out.Rows.size());
    return RowsResult::Ok(std::move(out));
}

Result<KeyedIssues, TrackerError> FetchIssuesTogether(const GitHubRequestAuth& auth,
                                                      const std::vector<std::string>& issueKeys,
                                                      const std::function<bool()>& shouldCancel) {
    using KeyedResult = Result<KeyedIssues, TrackerError>;
    const std::vector<ParsedIssueKey> keys = IssueKeys(issueKeys);
    const std::string selection = "__typename " + GitHubIssueSelection(/*withParent=*/true);
    KeyedIssues out;
    std::unordered_set<std::string> read;
    for (std::size_t begin = 0; begin < keys.size(); begin += kIssuesPerRequest) {
        const std::size_t end = (std::min)(keys.size(), begin + kIssuesPerRequest);
        Result<IssuesAnswer, TrackerError> answer = ReadIssues(auth, keys, begin, end, selection, shouldCancel);
        if (!answer) {
            const TrackerErrorKind kind = answer.error().Kind;
            if (kind == TrackerErrorKind::Cancelled || kind == TrackerErrorKind::Transport ||
                kind == TrackerErrorKind::RateLimited) {
                return KeyedResult::Err(answer.error());
            }
            LOG_WARN("GitHubIssueHierarchy: issues are read one by one: %s", answer.error().Detail.c_str());
            break;
        }
        for (std::vector<CachedTicket>::size_type i = 0; i < answer.value().Issues.size(); ++i) {
            std::vector<CachedTicket> row =
                MapGraphQlNodesToTickets(std::vector<nlohmann::json>(1, std::move(answer.value().Issues[i])),
                                         std::string(), std::string(), /*includePullRequests=*/false);
            const ParsedIssueKey& key = keys[begin + i];
            if (row.size() == 1 &&
                EqualsIgnoreCaseAscii(row[0].id, FormatGitHubIssueKey(key.Owner, key.Repo, key.Number))) {
                read.insert(ToLowerAsciiCopy(row[0].id)); // GitHub names are the same in any case
                out.Rows.push_back(std::move(row[0]));
            }
        }
        if (!answer.value().Supported) {
            break;
        }
    }
    std::copy_if(issueKeys.begin(), issueKeys.end(), std::back_inserter(out.Unread),
                 [&read](const std::string& key) { return read.count(ToLowerAsciiCopy(key)) == 0; });
    return KeyedResult::Ok(std::move(out));
}

// SMATCHET_DEVIATION(rule=duplication; reason=same signature as the Linear history fetch, an independent client; owner=tracker; revisit=never)
Result<std::vector<TrackerFieldChange>, TrackerError> FetchFieldChanges(const GitHubRequestAuth& auth,
                                                                        const std::vector<std::string>& issueKeys,
                                                                        const std::function<bool()>& shouldCancel) {
    using ChangesResult = Result<std::vector<TrackerFieldChange>, TrackerError>;
    const std::vector<ParsedIssueKey> keys = IssueKeys(issueKeys);
    const std::string ofPullRequests = GitHubTimelineSelection(/*pullRequest=*/true, /*withParent=*/false);
    bool withParent = true;
    std::vector<TrackerFieldChange> changes;
    for (std::size_t begin = 0; begin < keys.size(); begin += kTimelinesPerRequest) {
        const std::size_t end = (std::min)(keys.size(), begin + kTimelinesPerRequest);
        const auto read = [&]() {
            return ReadIssues(auth, keys, begin, end, GitHubTimelineSelection(/*pullRequest=*/false, withParent),
                              shouldCancel, ofPullRequests);
        };
        Result<IssuesAnswer, TrackerError> answer = read();
        if (answer && !answer.value().Supported && withParent) {
            withParent = false;
            answer = read();
        }
        if (!answer) {
            return ChangesResult::Err(answer.error());
        }
        if (!answer.value().Supported) {
            return ChangesResult::Err(TrackerErrorUnknown("This GitHub server cannot say what changed."));
        }
        for (std::size_t i = begin; i < end; ++i) {
            const std::string key = FormatGitHubIssueKey(keys[i].Owner, keys[i].Repo, keys[i].Number);
            for (TrackerFieldChange& change : FieldChangesFromGitHubTimeline(answer.value().Issues[i - begin], key)) {
                changes.push_back(std::move(change));
            }
        }
    }
    return ChangesResult::Ok(std::move(changes));
}

void AddParentTitles(const GitHubRequestAuth& auth, std::vector<CachedTicket>& rows,
                     const std::function<bool()>& shouldCancel) {
    const std::vector<ParsedIssueKey> keys = IssueKeys(ParentHierarchyPure::ReferencedParentIds(rows));
    std::unordered_map<std::string, std::string> withTitle;
    for (std::size_t begin = 0; begin < keys.size(); begin += kIssuesPerRequest) {
        const std::size_t end = (std::min)(keys.size(), begin + kIssuesPerRequest);
        const Result<IssuesAnswer, TrackerError> answer = ReadIssues(auth, keys, begin, end, "title", shouldCancel);
        if (!answer || !answer.value().Supported) {
            LOG_WARN("GitHubIssueHierarchy: the titles of %zu parents cannot be read", keys.size() - begin);
            break;
        }
        for (std::size_t i = begin; i < end; ++i) {
            const std::string key = FormatGitHubIssueKey(keys[i].Owner, keys[i].Repo, keys[i].Number);
            withTitle[key] = ParentFieldValue(key, StringMember(answer.value().Issues[i - begin], "title"));
        }
    }
    for (CachedTicket& row : rows) {
        const auto parent = withTitle.find(row.GetFieldValue("parent"));
        if (parent != withTitle.end()) {
            row.fieldValues["parent"] = parent->second;
        }
    }
}

TrackerError CheckNewParent(const GitHubRequestAuth& auth, const std::string& parentKey) {
    const std::vector<ParsedIssueKey> keys = IssueKeys({parentKey});
    TrackerError error;
    if (keys.empty()) {
        error = TrackerErrorInvalidRequest("'" + parentKey + "' is no GitHub issue key (owner/repo#number).");
    } else {
        const Result<IssuesAnswer, TrackerError> answer = ReadIssues(auth, keys, 0, 1, "id", nullptr);
        if (!answer) {
            error = answer.error();
        } else if (!answer.value().Supported) {
            error =
                TrackerErrorInvalidRequest("This GitHub server has no sub-issues. Remove the parent and try again.");
        } else if (StringMember(answer.value().Issues.front(), "id").empty()) {
            error = TrackerErrorInvalidRequest("The parent " + parentKey +
                                               " is no issue that can be read. Change or remove it and try again.");
        }
    }
    error.RequestNotSent = !error.IsOk();
    return error;
}

TrackerError NotLinkedError(TrackerError cause, const std::string& key, const std::string& parentKey) {
    // Any kind that names the reason (a refusal, a lost connection), and the mark that a request was not sent, would
    // let the draft be sent again and create the issue twice.
    cause.Kind = TrackerErrorKind::Unknown;
    cause.RequestNotSent = false;
    cause.WaitsForSetup = false;
    cause.Detail = key + " was created, but not confirmed as a sub-issue of " + parentKey + ": " +
                   RedactHttpBodyForLog(cause.Detail);
    return cause;
}

TrackerError AddSubIssue(const GitHubRequestAuth& auth, const std::string& parentKey, const nlohmann::json& created) {
    const auto id = created.is_object() ? created.find("id") : created.end();
    if (!created.is_object() || id == created.end() || !id->is_number_integer() || id->get<std::int64_t>() <= 0) {
        return TrackerErrorParse("GitHub's answer has no readable id for the new issue");
    }
    ParsedIssueKey parent;
    if (!ParseGitHubIssueKey(parentKey, parent)) {
        return TrackerErrorInvalidRequest("'" + parentKey + "' is no GitHub issue key (owner/repo#number).");
    }
    nlohmann::json body = nlohmann::json::object();
    body["sub_issue_id"] = id->get<std::int64_t>();
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostLogged("GitHubClient",
                                                 auth.BaseUrl + "/repos/" + parent.Owner + "/" + parent.Repo +
                                                     "/issues/" + std::to_string(parent.Number) + "/sub_issues",
                                                 BuildGitHubHeaders(auth.Pat), body.dump());
    if (resp.status_code == 201 || resp.status_code == 200) {
        return TrackerError::Ok();
    }
    return ClassifyRejectedTrackerResponse(resp,
                                           ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text));
}

} // namespace github
} // namespace smatchet
