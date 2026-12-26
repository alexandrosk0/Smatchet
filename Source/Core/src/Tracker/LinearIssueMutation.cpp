#include "LinearClient.h"

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "IssueCreatePipelineHelpers.h"
#include "IssueDraft.h"
#include "LinearClientHelpers.h"
#include "LinearIssueSearch.h" // PostLinearGraphQl
#include "LinearMutationPure.h"
#include "Logger.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

// Slice 3 of docs/plans/linear-tracker-backend.md — the Linear GraphQL
// mutation surface (issueUpdate / issueCreate / commentCreate), split out of the
// read-only LinearClient shell exactly like JiraIssueMutation.cpp /
// PlaneIssueMutation.cpp split their writes out of the client TU. A thin
// HTTP-touching adapter: the cpr-free request-builders + response-parsers live in
// LinearMutationPure.{h,cpp} (hermetically unit-tested); this TU is only the auth
// resolution + POST orchestration. Every POST routes through TrackerPostLogged.

// ISSUE-ID INVARIANT: CachedTicket.id (the issueId / issueKey these methods
// receive) is the human IDENTIFIER ("ENG-123"), but every Linear mutation/comment
// needs the issue UUID. Each write first RESOLVES the UUID via a lightweight
// `query($id:String!){ issue(id:$id){ id } }` — Linear's `issue(id)` accepts the
// identifier and returns the canonical UUID — then issues the mutation against
// that UUID (ResolveIssueUuid below).

using smatchet::linear::kApiKeyMissingError;

namespace {

// Runs one mutation; Ok carries its payload's `issue` object (empty for commentCreate). An Err keeps the failure's
// kind (PostLinearGraphQl); `success: false` is a refusal.
Result<nlohmann::json, TrackerError> RunLinearMutation(const smatchet::linear::LinearRequestAuth& auth,
                                                       const char* document, const nlohmann::json& variables,
                                                       const char* mutationName) {
    Result<nlohmann::json, TrackerError> answer =
        smatchet::linear::PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, document, variables);
    if (!answer) {
        return answer;
    }
    if (!smatchet::linear::HasMutationPayload(answer.value(), mutationName)) {
        return Result<nlohmann::json, TrackerError>::Err(
            TrackerErrorParse(std::string("Linear's answer does not say whether ") + mutationName + " ran"));
    }
    nlohmann::json issue;
    if (!smatchet::linear::ParseMutationSucceeded(answer.value(), mutationName, issue)) {
        return Result<nlohmann::json, TrackerError>::Err(
            TrackerErrorInvalidRequest(std::string("Linear ") + mutationName + " returned success=false"));
    }
    return Result<nlohmann::json, TrackerError>::Ok(std::move(issue));
}

// The issue UUID behind a Linear identifier ("ENG-123"), which the grid carries (CachedTicket.id) and a write needs.
// An Err keeps its kind and has RequestNotSent, since the write it is for was not sent.
Result<std::string, TrackerError> ResolveIssueUuid(const smatchet::linear::LinearRequestAuth& auth,
                                                   const std::string& identifier) {
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = identifier;
    const Result<nlohmann::json, TrackerError> answer = smatchet::linear::PostLinearGraphQl(
        auth.ApiUrl, auth.ApiKey, smatchet::linear::ResolveIssueQueryDocument(), variables);
    TrackerError error;
    if (answer) {
        std::string uuid = smatchet::linear::ParseResolvedIssueUuid(answer.value(), identifier, error.Detail);
        if (!uuid.empty()) {
            return Result<std::string, TrackerError>::Ok(std::move(uuid));
        }
        error.Kind = TrackerErrorKind::InvalidRequest;
    } else {
        error = answer.error();
    }
    error.RequestNotSent = true;
    return Result<std::string, TrackerError>::Err(std::move(error));
}

} // namespace

// === ITrackerIssueMutations ===

TrackerError LinearClient::UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) {
    // `fields` is what BuildFieldPayload made (ToIssueUpdateInput gives it Linear's names). Resolve
    // the issue UUID from the identifier, then issueUpdate against it. cfg-less
    // interface — resolve credentials from the settled on-disk config (issue #979,
    // same per-request pattern Jira/Plane mutations use).
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(nullptr);
    if (auth.ApiKey.empty()) {
        return TrackerErrorAuth(kApiKeyMissingError);
    }
    if (!fields.is_object() || fields.empty()) {
        return TrackerErrorInvalidRequest("LinearClient::UpdateIssueFields: empty IssueUpdateInput");
    }

    // A failure keeps its kind (Quality Pillar 6), so an edit an unreachable Linear did not take reaches the offline
    // queue. issueUpdate is a set-replace, so a replay after a lost response is safe.
    nlohmann::json input = smatchet::linear::ToIssueUpdateInput(fields);
    const TrackerError mentions = PutMentionsIn(auth, input);
    if (!mentions.IsOk()) {
        return mentions;
    }
    const Result<std::string, TrackerError> uuid = ResolveIssueUuid(auth, issueId);
    if (!uuid) {
        LOG_ERROR("LinearClient::UpdateIssueFields: resolve %s failed — %s", issueId.c_str(),
                  uuid.error().Detail.c_str());
        return uuid.error();
    }

    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = uuid.value();
    variables["input"] = std::move(input);
    const Result<nlohmann::json, TrackerError> updated =
        RunLinearMutation(auth, smatchet::linear::IssueUpdateMutationDocument(), variables, "issueUpdate");
    if (!updated) {
        LOG_ERROR("LinearClient::UpdateIssueFields: issueUpdate %s failed — %s", issueId.c_str(),
                  updated.error().Detail.c_str());
        return updated.error();
    }
    LOG_INFO("LinearClient::UpdateIssueFields: updated %s (uuid=%s)", issueId.c_str(), uuid.value().c_str());
    return TrackerError::Ok();
}

Result<nlohmann::json, TrackerError> LinearClient::BuildFieldPayload(const TrackerField& field,
                                                                     const std::vector<std::string>& values) {
    // Pure — maps the Smatchet field id + set-replace values to a single
    // IssueUpdateInput key. Unknown ids → Err "field not editable on Linear".
    return smatchet::linear::BuildIssueUpdateInput(field, values);
}

Result<nlohmann::json, TrackerError> LinearClient::BuildUpdatePayload(const IssueDraft& draft,
                                                                      const std::vector<TrackerField>& catalog) {
    return IssueCreatePipelineHelpers::BuildUpdatePayloadFromFields(*this, draft, catalog);
}

Result<nlohmann::json, TrackerError> LinearClient::BuildCreatePayload(const IssueDraft& draft,
                                                                      const std::vector<TrackerField>& catalog) {
    // The team is required. The configured team id wins; otherwise the draft's own team key, then the configured
    // one, goes along for CreateIssue to look up, the order FetchFieldCatalog uses. cfg-less interface → settled
    // on-disk config (issue #979). No request is made here.
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string& teamKey = !draft.ProjectKey.empty() ? draft.ProjectKey : cfg.LinearTeamKey;
    return smatchet::linear::BuildIssueCreateInput(draft, catalog, cfg.LinearTeamId, teamKey);
}

Result<std::string, TrackerError> LinearClient::CreateIssue(const nlohmann::json& fields) {
    using CreateResult = Result<std::string, TrackerError>;
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-create");
    BackendAuditTrail::AppendBegin("issue_create", "linear_client", std::string(), auditOp,
                                   nlohmann::json{{"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore(fields)}});

    // cfg-less interface — resolve credentials from the settled on-disk config
    // (issue #979). `fields` is a ready IssueCreateInput from BuildCreatePayload.
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(nullptr);
    if (auth.ApiKey.empty()) {
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false,
                                        kApiKeyMissingError);
        return CreateResult::Err(TrackerErrorAuth(kApiKeyMissingError));
    }
    const char* const teamKeyField = smatchet::linear::kCreateTeamKeyField;
    const bool hasTeamKey = fields.is_object() && fields.contains(teamKeyField) && fields[teamKeyField].is_string();
    if (!fields.is_object() || (!fields.contains("teamId") && !hasTeamKey) || !fields.contains("title")) {
        const std::string msg = "LinearClient::CreateIssue: payload missing team/title (call BuildCreatePayload first)";
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false, msg);
        return CreateResult::Err(TrackerErrorInvalidRequest(msg));
    }

    nlohmann::json input = fields;
    input.erase(teamKeyField);
    if (!input.contains("teamId")) {
        Result<std::string, TrackerError> team = smatchet::linear::ResolveLinearTeamIdByKey(
            auth.ApiUrl, auth.ApiKey, fields[teamKeyField].get<std::string>());
        if (!team) {
            TrackerError error = team.error();
            error.RequestNotSent = true; // the lookup failed before the issueCreate POST
            LOG_ERROR("LinearClient::CreateIssue: %s", error.Detail.c_str());
            BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false,
                                            error.Detail);
            return CreateResult::Err(std::move(error));
        }
        input["teamId"] = std::move(team.value());
    }

    const TrackerError mentions = PutMentionsIn(auth, input);
    if (!mentions.IsOk()) {
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false,
                                        mentions.Detail);
        return CreateResult::Err(mentions);
    }

    nlohmann::json variables = nlohmann::json::object();
    variables["input"] = std::move(input);
    const Result<nlohmann::json, TrackerError> created =
        RunLinearMutation(auth, smatchet::linear::IssueCreateMutationDocument(), variables, "issueCreate");
    if (!created) {
        LOG_ERROR("LinearClient::CreateIssue: issueCreate failed — %s", created.error().Detail.c_str());
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false,
                                        created.error().Detail);
        return CreateResult::Err(created.error());
    }

    // issueCreate{ issue{ identifier } } — the identifier ("ENG-123") is the
    // CachedTicket.id the grid keys by. A 2xx success with no identifier is a
    // "created, key unknown" case → Ok(empty), matching the Plane/GitHub contract.
    const std::string identifier = smatchet::linear::ParseCreatedIssueIdentifier(created.value());
    if (identifier.empty()) {
        LOG_WARN("LinearClient::CreateIssue: created but response carried no identifier");
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, true, std::string());
        return CreateResult::Ok(std::string());
    }
    LOG_INFO("LinearClient::CreateIssue: created Linear issue %s", identifier.c_str());
    BackendAuditTrail::AppendResult("issue_create", "linear_client", identifier, auditOp, true, std::string());
    return CreateResult::Ok(identifier);
}

// === ITrackerCollaboration ===

TrackerError LinearClient::AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                                const std::string& plainText) {
    // cfg-carrying mutation — resolve credentials from the live cfg (the cfg-less
    // writes resolve from the on-disk config). Resolve the issue UUID from the identifier, then
    // commentCreate with the body. The caller queues a retryable failure and writes the audit trail
    // (PendingActionQueueService).
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    if (auth.ApiKey.empty()) {
        return TrackerErrorAuth(kApiKeyMissingError);
    }

    const Result<std::string, TrackerError> uuid = ResolveIssueUuid(auth, issueKey);
    if (!uuid) {
        LOG_ERROR("LinearClient::AddIssueCommentPlain: resolve %s failed — %s", issueKey.c_str(),
                  uuid.error().Detail.c_str());
        return uuid.error();
    }

    const Result<std::string, TrackerError> body = MentionsForSending(auth, plainText);
    if (!body) {
        return body.error();
    }

    // After a lost reply the comment may be there: the error then lacks RequestNotSent, so the offline queue looks for
    // it (FetchIssueComments) before it sends the comment again.
    nlohmann::json variables = nlohmann::json::object();
    variables["input"] = smatchet::linear::BuildCommentCreateInput(uuid.value(), body.value());
    const Result<nlohmann::json, TrackerError> posted =
        RunLinearMutation(auth, smatchet::linear::CommentCreateMutationDocument(), variables, "commentCreate");
    if (!posted) {
        LOG_ERROR("LinearClient::AddIssueCommentPlain: commentCreate %s failed — %s", issueKey.c_str(),
                  posted.error().Detail.c_str());
        return posted.error();
    }
    LOG_INFO("LinearClient::AddIssueCommentPlain: commented on %s (uuid=%s)", issueKey.c_str(), uuid.value().c_str());
    return TrackerError::Ok();
}

Result<std::vector<TrackerIssueComment>, TrackerError> LinearClient::FetchIssueComments(const std::string& issueKey) {
    using CommentsResult = Result<std::vector<TrackerIssueComment>, TrackerError>;
    constexpr int kMaxPages = 40;
    // No cfg parameter on this interface: the settled on-disk config, as the cfg-less writes use.
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(nullptr);
    if (auth.ApiKey.empty()) {
        return CommentsResult::Err(TrackerErrorAuth(kApiKeyMissingError));
    }
    std::vector<TrackerIssueComment> comments;
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = issueKey;
    for (int page = 0; page < kMaxPages; ++page) {
        const Result<nlohmann::json, TrackerError> answer = smatchet::linear::PostLinearGraphQl(
            auth.ApiUrl, auth.ApiKey, smatchet::linear::IssueCommentsQueryDocument(), variables);
        if (!answer) {
            LOG_ERROR("LinearClient::FetchIssueComments: %s failed — %s", issueKey.c_str(),
                      answer.error().Detail.c_str());
            return CommentsResult::Err(answer.error());
        }
        std::string cursor;
        if (!smatchet::linear::AppendLinearCommentsPage(answer.value(), comments, cursor)) {
            return CommentsResult::Err(TrackerErrorParse("Linear's comment list of " + issueKey + " is unreadable."));
        }
        if (cursor.empty()) {
            smatchet::linear::SortCommentsOldestFirst(comments);
            LOG_INFO("LinearClient::FetchIssueComments: %s → %zu comments", issueKey.c_str(), comments.size());
            return CommentsResult::Ok(std::move(comments));
        }
        variables["after"] = cursor;
    }
    // A cut list would tell the offline queue that a comment is missing, and it would be posted twice.
    return CommentsResult::Err(TrackerErrorParse(issueKey + " has more comments than can be read."));
}
