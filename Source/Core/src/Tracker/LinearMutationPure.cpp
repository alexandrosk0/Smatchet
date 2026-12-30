#include "LinearMutationPure.h"

#include "CommentNodeArrayPure.h"
#include "GitHubClientHelpers.h" // ParseIso8601CreatedUpdated
#include "JsonParseUtil.h"
#include "LinearClientHelpers.h" // ParseLinearIssueKey
#include "LinearMentionPure.h"
#include "ParentHierarchyPure.h"
#include "StringUtil.h"
#include "TrackerLabelsPure.h"
#include "UuidPure.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace smatchet {
namespace linear {

std::string StringOrEmpty(const nlohmann::json& node, const char* key) {
    return node.is_object() ? JsonStringFieldOr(node, key) : std::string();
}

// === GraphQL documents (hand-written, mirroring LinearIssueSearch.cpp) ===

const char* ResolveIssueQueryDocument() { return "query($id:String!){ issue(id:$id){ id } }"; }

const char* IssueUpdateMutationDocument() {
    return "mutation($id: String!, $input: IssueUpdateInput!){ "
           "issueUpdate(id:$id, input:$input){ success issue{ id identifier } } }";
}

const char* IssueCreateMutationDocument() {
    return "mutation($input: IssueCreateInput!){ "
           "issueCreate(input:$input){ success issue{ id identifier url } } }";
}

const char* CommentCreateMutationDocument() {
    return "mutation($input: CommentCreateInput!){ commentCreate(input:$input){ success comment{ id } } }";
}

const char* IssueCommentsQueryDocument() {
    return "query($id:String!,$after:String){ issue(id:$id){ comments(first:100, after:$after){ "
           "nodes{ id body createdAt updatedAt user{ name displayName } } pageInfo{ hasNextPage endCursor } } } }";
}

// === Option / priority resolution ===

std::string ResolveOptionUuid(const TrackerField& field, const std::string& value) {
    for (std::size_t i = 0; i < field.AllowedValueOptions.size(); ++i) {
        if (field.AllowedValueOptions[i].Id == value) {
            return value; // already a UUID
        }
    }
    for (std::size_t i = 0; i < field.AllowedValueOptions.size(); ++i) {
        if (field.AllowedValueOptions[i].Value == value) {
            return field.AllowedValueOptions[i].Id; // display → UUID
        }
    }
    return value;
}

bool MapPriorityValueToInt(const std::string& value, int& outPriority) {
    if (value == "0" || value == "No priority" || value == "None") {
        outPriority = 0;
        return true;
    }
    if (value == "1" || value == "Urgent") {
        outPriority = 1;
        return true;
    }
    if (value == "2" || value == "High") {
        outPriority = 2;
        return true;
    }
    if (value == "3" || value == "Medium") {
        outPriority = 3;
        return true;
    }
    if (value == "4" || value == "Low") {
        outPriority = 4;
        return true;
    }
    return false;
}

// === Input builders ===

Result<nlohmann::json, TrackerError> BuildIssueUpdateInput(const TrackerField& field,
                                                           const std::vector<std::string>& values) {
    nlohmann::json input = nlohmann::json::object();
    const std::string& id = field.Id;
    const std::string first = values.empty() ? std::string() : values.front();

    if (id == "summary") {
        input["summary"] = first; // ToIssueUpdateInput renames it when it is sent
    } else if (id == "description") {
        input["description"] = first; // Linear stores markdown verbatim
    } else if (id == "status") {
        input["stateId"] = ResolveOptionUuid(field, first);
    } else if (id == "assignee") {
        // Empty clears the assignee (IssueUpdateInput accepts null assigneeId).
        if (first.empty()) {
            input["assigneeId"] = nullptr;
        } else {
            input["assigneeId"] = ResolveOptionUuid(field, first);
        }
    } else if (id == "labels") {
        std::vector<std::string> known;
        known.reserve(field.AllowedValueOptions.size());
        for (const TrackerFieldOption& option : field.AllowedValueOptions) {
            known.push_back(option.Value);
        }
        std::vector<std::string> wanted = values;
        std::string unclearLabel;
        if (!TrackerLabelsPure::RejoinKnownLabels(known, wanted, unclearLabel)) {
            return Result<nlohmann::json, TrackerError>::Err(
                TrackerErrorInvalidRequest(TrackerLabelsPure::UnclearLabelError(unclearLabel)));
        }
        nlohmann::json labelIds = nlohmann::json::array();
        for (const std::string& label : wanted) {
            labelIds.push_back(ResolveOptionUuid(field, label));
        }
        input["labelIds"] = labelIds; // set-replace: full intended set
    } else if (id == "priority") {
        int priorityInt = 0;
        if (first.empty()) {
            input["priority"] = 0; // cleared → No priority
        } else if (MapPriorityValueToInt(first, priorityInt)) {
            input["priority"] = priorityInt;
        } else {
            return Result<nlohmann::json, TrackerError>::Err(
                TrackerErrorInvalidRequest(std::string("LinearClient: unrecognised priority value '") + first + "'"));
        }
    } else if (id == "project") {
        if (first.empty()) {
            input["projectId"] = nullptr;
        } else {
            input["projectId"] = ResolveOptionUuid(field, first);
        }
    } else {
        return Result<nlohmann::json, TrackerError>::Err(
            TrackerErrorInvalidRequest(std::string("LinearClient: field '") + id + "' is not editable on Linear"));
    }
    return Result<nlohmann::json, TrackerError>::Ok(std::move(input));
}

nlohmann::json BuildLabelIdsFromCsv(const std::string& labelsCsv, const TrackerField* labelsField) {
    nlohmann::json labelIds = nlohmann::json::array();
    std::size_t start = 0;
    while (start <= labelsCsv.size()) {
        const std::size_t comma = labelsCsv.find(',', start);
        const std::size_t end = (comma == std::string::npos) ? labelsCsv.size() : comma;
        const std::string token = labelsCsv.substr(start, end - start);
        const std::size_t first = token.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            const std::size_t last = token.find_last_not_of(" \t\r\n");
            const std::string trimmed = token.substr(first, last - first + 1);
            labelIds.push_back(labelsField != nullptr ? ResolveOptionUuid(*labelsField, trimmed) : trimmed);
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return labelIds;
}

const char* const kCreateTeamKeyField = "__teamKey";

bool IsTeamKeyShaped(const std::string& scope) {
    return !scope.empty() && std::all_of(scope.begin(), scope.end(),
                                         [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

namespace {

// True when `scope` is the name of a project in `catalog` and cannot be a team key (capitals and digits): the Project
// column of an imported row holds either.
bool NamesListedProject(const std::vector<TrackerField>& catalog, const std::string& scope) {
    if (IsTeamKeyShaped(scope)) {
        return false;
    }
    return std::any_of(catalog.begin(), catalog.end(), [&scope](const TrackerField& field) {
        return field.Id == "project" &&
               std::any_of(field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(),
                           [&scope](const TrackerFieldOption& option) { return option.Value == scope; });
    });
}

} // namespace

CreateTarget ResolveCreateTarget(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                 const std::string& ownTeamId, const std::string& ownTeamKey) {
    CreateTarget target;
    target.Draft = draft;
    const std::string& asked = draft.ProjectKey;
    const bool ownTeam = asked.empty() || asked == ownTeamId || EqualsIgnoreCaseAscii(asked, ownTeamKey);
    if (ownTeam || NamesListedProject(catalog, asked)) {
        target.TeamId = ownTeamId;
        target.TeamKey = ownTeamKey;
        if (!ownTeam) {
            target.Draft.ProjectKey.clear();
            target.Draft.FieldValues.emplace("project", asked); // a project the row sets itself wins
        }
        return target;
    }
    target.TeamId = IsUuid(asked) ? asked : std::string();
    target.TeamKey = asked;
    return target;
}

Result<nlohmann::json, TrackerError> BuildIssueCreateInput(const IssueDraft& draft,
                                                           const std::vector<TrackerField>& catalog,
                                                           const std::string& teamId, const std::string& teamKey) {
    using PayloadResult = Result<nlohmann::json, TrackerError>;
    if (teamId.empty() && teamKey.empty()) {
        return PayloadResult::Err(
            TrackerErrorInvalidRequest("Linear issue create requires a configured Team (set "
                                       "Preferences > Tracker > Backend & credentials > Team Key, or Team)"));
    }

    auto fieldOr = [&draft](const char* key) -> std::string {
        const std::unordered_map<std::string, std::string>::const_iterator it = draft.FieldValues.find(key);
        return it == draft.FieldValues.end() ? std::string() : it->second;
    };
    auto fieldForId = [&catalog](const std::string& id) -> const TrackerField* {
        for (std::size_t i = 0; i < catalog.size(); ++i) {
            if (catalog[i].Id == id) {
                return &catalog[i];
            }
        }
        return nullptr;
    };
    auto resolveViaCatalog = [&fieldForId](const std::string& id, const std::string& value) -> std::string {
        if (value.empty()) {
            return value;
        }
        const TrackerField* f = fieldForId(id);
        return f != nullptr ? ResolveOptionUuid(*f, value) : value;
    };

    const std::string summary = fieldOr("summary");
    if (summary.empty()) {
        return PayloadResult::Err(
            TrackerErrorInvalidRequest("Linear issue create requires a non-empty title (summary)"));
    }

    const std::string parentKey = ParentHierarchyPure::ParentKeyFromFieldValue(draft.ParentKey);
    ParsedLinearIssueKey parsedParent;
    if (!parentKey.empty() && !ParseLinearIssueKey(parentKey, parsedParent)) {
        return PayloadResult::Err(
            TrackerErrorInvalidRequest("'" + parentKey + "' is not a Linear issue. A parent is given as TEAM-123."));
    }

    nlohmann::json input = nlohmann::json::object();
    if (!teamId.empty()) {
        input["teamId"] = teamId;
    } else {
        input[kCreateTeamKeyField] = teamKey;
    }
    input["title"] = summary;
    if (!parentKey.empty()) {
        input["parentId"] = parentKey; // Linear takes the key as well as the id
    }

    const std::string description = fieldOr("description");
    if (!description.empty()) {
        input["description"] = description; // markdown verbatim
    }
    const std::string priority = fieldOr("priority");
    if (!priority.empty()) {
        int priorityInt = 0;
        if (MapPriorityValueToInt(priority, priorityInt)) {
            input["priority"] = priorityInt;
        }
    }
    const std::string status = fieldOr("status");
    if (!status.empty()) {
        input["stateId"] = resolveViaCatalog("status", status);
    }
    const std::string assignee = fieldOr("assignee");
    if (!assignee.empty()) {
        input["assigneeId"] = resolveViaCatalog("assignee", assignee);
    }
    const std::string project = fieldOr("project");
    // The new-issue form writes the draft's scope (a team, on Linear) into "project" as well; that is no project id.
    if (!project.empty() && project != draft.ProjectKey) {
        input["projectId"] = resolveViaCatalog("project", project);
    }
    const std::string labelsCsv = fieldOr("labels");
    if (!labelsCsv.empty()) {
        const nlohmann::json labelIds = BuildLabelIdsFromCsv(labelsCsv, fieldForId("labels"));
        if (!labelIds.empty()) {
            input["labelIds"] = labelIds;
        }
    }
    return PayloadResult::Ok(std::move(input));
}

nlohmann::json BuildCommentCreateInput(const std::string& issueUuid, const std::string& body) {
    nlohmann::json input = nlohmann::json::object();
    input["issueId"] = issueUuid;
    input["body"] = body; // markdown verbatim
    return input;
}

// === Response parsers ===

bool ParseMutationSucceeded(const nlohmann::json& parsed, const char* mutationName, nlohmann::json& outIssue) {
    outIssue = nlohmann::json();
    if (!HasMutationPayload(parsed, mutationName)) {
        return false;
    }
    const nlohmann::json& payload = parsed["data"][mutationName];
    nlohmann::json::const_iterator issueIt = payload.find("issue");
    if (issueIt != payload.end() && issueIt->is_object()) {
        outIssue = *issueIt;
    }
    const auto success = payload.find("success");
    return success != payload.end() && success->is_boolean() && success->get<bool>();
}

std::string ParseResolvedIssueUuid(const nlohmann::json& parsed, const std::string& identifier, std::string& outError) {
    if (!parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_object() ||
        !parsed["data"].contains("issue") || !parsed["data"]["issue"].is_object()) {
        outError = std::string("Linear issue '") + identifier + "' not found";
        return "";
    }
    const std::string uuid = StringOrEmpty(parsed["data"]["issue"], "id");
    if (uuid.empty()) {
        outError = std::string("Linear issue '") + identifier + "' resolved to an empty UUID";
    }
    return uuid;
}

std::string ParseCreatedIssueIdentifier(const nlohmann::json& createdIssue) {
    return StringOrEmpty(createdIssue, "identifier");
}

TrackerErrorKind LinearResponseErrorKind(const nlohmann::json& parsed) {
    const auto errors = parsed.is_object() ? parsed.find("errors") : parsed.end();
    if (!parsed.is_object() || errors == parsed.end() || !errors->is_array() || errors->empty()) {
        return TrackerErrorKind::None;
    }
    TrackerErrorKind kind = TrackerErrorKind::InvalidRequest;
    for (const nlohmann::json& error : *errors) {
        const auto extensions = error.is_object() ? error.find("extensions") : error.end();
        if (!error.is_object() || extensions == error.end()) {
            continue;
        }
        const std::string code = StringOrEmpty(*extensions, "code");
        if (code == "RATELIMITED") {
            return TrackerErrorKind::RateLimited;
        }
        if (code == "INTERNAL_SERVER_ERROR" || StringOrEmpty(*extensions, "type") == "internal error") {
            kind = TrackerErrorKind::ServerError;
        }
    }
    return kind;
}

nlohmann::json ToIssueUpdateInput(const nlohmann::json& fields) {
    nlohmann::json input = fields;
    const auto summary = input.is_object() ? input.find("summary") : input.end();
    if (input.is_object() && summary != input.end()) {
        nlohmann::json title = std::move(*summary);
        input.erase(summary);
        input["title"] = std::move(title);
    }
    return input;
}

bool MutationSaysFailed(const nlohmann::json& parsed, const char* mutationName) {
    if (!HasMutationPayload(parsed, mutationName)) {
        return false;
    }
    const nlohmann::json& payload = parsed["data"][mutationName];
    const auto success = payload.find("success");
    return success != payload.end() && success->is_boolean() && !success->get<bool>();
}

bool LinearErrorFollowsMutation(const nlohmann::json& parsed, const char* mutationName) {
    const auto errors = parsed.is_object() ? parsed.find("errors") : parsed.end();
    if (!parsed.is_object() || errors == parsed.end() || !errors->is_array()) {
        return false;
    }
    return std::any_of(errors->begin(), errors->end(), [mutationName](const nlohmann::json& error) {
        const auto path = error.is_object() ? error.find("path") : error.end();
        return error.is_object() && path != error.end() && path->is_array() && path->size() > 1 &&
               path->front() == mutationName;
    });
}

bool HasMutationPayload(const nlohmann::json& parsed, const char* mutationName) {
    const auto data = parsed.is_object() ? parsed.find("data") : parsed.end();
    if (!parsed.is_object() || data == parsed.end() || !data->is_object()) {
        return false;
    }
    const auto payload = data->find(mutationName);
    return payload != data->end() && payload->is_object();
}

std::string NextLinearCursor(const nlohmann::json& connection) {
    const auto info = connection.is_object() ? connection.find("pageInfo") : connection.end();
    if (!connection.is_object() || info == connection.end() || !info->is_object()) {
        return std::string();
    }
    const auto more = info->find("hasNextPage");
    return more != info->end() && more->is_boolean() && more->get<bool>() ? StringOrEmpty(*info, "endCursor")
                                                                          : std::string();
}

bool AppendLinearCommentsPage(const nlohmann::json& parsed, std::vector<TrackerIssueComment>& comments,
                              std::string& outNextCursor) {
    outNextCursor.clear();
    const nlohmann::json::json_pointer listPath("/data/issue/comments");
    if (!parsed.is_object() || !parsed.contains(listPath) || !parsed.at(listPath).is_object()) {
        return false;
    }
    const nlohmann::json& list = parsed.at(listPath);
    const auto nodes = list.find("nodes");
    if (nodes == list.end() || !nodes->is_array()) {
        return false;
    }
    std::vector<TrackerIssueComment> page =
        smatchet::tracker::MapCommentNodeArray(*nodes, [](const nlohmann::json& node) {
            TrackerIssueComment comment;
            comment.Id = StringOrEmpty(node, "id");
            comment.Body = ProfileAddressesToNames(StringOrEmpty(node, "body"));
            const auto user = node.find("user"); // null for a comment an integration made
            if (user != node.end()) {
                comment.Author = StringOrEmpty(*user, "displayName");
                if (comment.Author.empty()) {
                    comment.Author = StringOrEmpty(*user, "name");
                }
            }
            smatchet::github::ParseIso8601CreatedUpdated(StringOrEmpty(node, "createdAt"),
                                                         StringOrEmpty(node, "updatedAt"), comment.CreatedAtSec,
                                                         comment.UpdatedAtSec);
            return comment;
        });
    comments.insert(comments.end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
    outNextCursor = NextLinearCursor(list);
    const auto info = list.find("pageInfo");
    const bool more = info != list.end() && info->is_object() && info->value("hasNextPage", nlohmann::json()) == true;
    return !more || !outNextCursor.empty(); // more pages that cannot be asked for
}

void SortCommentsOldestFirst(std::vector<TrackerIssueComment>& comments) {
    std::stable_sort(comments.begin(), comments.end(), [](const TrackerIssueComment& a, const TrackerIssueComment& b) {
        return a.CreatedAtSec < b.CreatedAtSec;
    });
}

} // namespace linear
} // namespace smatchet
