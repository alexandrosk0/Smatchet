#include "LinearClient.h"

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "LinearClientHelpers.h"
#include "LinearIssueSearch.h" // BuildLinearHeaders (cpr::Header — shared with the read path)
#include "LinearMutationPure.h"
#include "Logger.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <string>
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

using smatchet::linear::BuildLinearHeaders;

namespace {

const char* const kApiKeyMissingError =
    "Linear API key not configured (set Preferences > Tracker > Backend & credentials > API Key)";

// POST one GraphQL document + variables and return the parsed body. On any
// transport / HTTP / GraphQL-errors[] / success==false failure, `outError` is set
// (best-effort human message) and the call returns false. `outIssue` receives the
// mutation payload's nested `issue` object on success (empty for commentCreate).
// `outStatus` (optional) receives the HTTP status (0 = no response) so a caller can keep the
// failure's kind instead of reporting every failure as a rejected request.
// Pillar-2: only reachable from the create/update/offline-replay worker paths.
bool RunLinearMutation(const std::string& apiUrl, const std::string& apiKey, const std::string& document,
                       const nlohmann::json& variables, const char* mutationName, nlohmann::json& outIssue,
                       std::string& outError, long* outStatus = nullptr, TrackerError* outClassified = nullptr) {
    const std::string body = smatchet::linear::BuildGraphQLBody(document, variables);
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostLogged("LinearClient", apiUrl, BuildLinearHeaders(apiKey), body);
    if (outStatus) {
        *outStatus = resp.status_code;
    }

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string errorMessage;
    const bool hasErrors = !parsed.is_discarded() && smatchet::linear::LinearResponseHasErrors(parsed, errorMessage);
    if (resp.status_code != 200 || parsed.is_discarded() || hasErrors) {
        outError = !errorMessage.empty()
                       ? errorMessage
                       : smatchet::linear::ExtractLinearErrorMessage(static_cast<int>(resp.status_code), resp.text);
        if (outClassified) {
            // A 200 whose body is unreadable may still have run the mutation, so it is a Parse failure and
            // never resent blind. GraphQL `errors` on a 200 are a rejection.
            if (resp.status_code != 200) {
                *outClassified = ClassifyRejectedTrackerResponse(resp, outError);
            } else if (parsed.is_discarded()) {
                *outClassified = TrackerErrorParse(outError);
            } else {
                *outClassified = TrackerErrorInvalidRequest(outError);
            }
        }
        return false;
    }
    if (!smatchet::linear::ParseMutationSucceeded(parsed, mutationName, outIssue)) {
        outError = std::string("Linear ") + mutationName + " returned success=false";
        if (outClassified) {
            *outClassified = TrackerErrorInvalidRequest(outError);
        }
        return false;
    }
    return true;
}

// Resolve the issue UUID from a Linear identifier ("ENG-123") via the lightweight
// `issue(id)` query. Returns empty + sets `outError` on any failure. The mutation
// surface needs the UUID; the grid only carries the identifier (CachedTicket.id).
// `outStatus` (optional) receives the HTTP status, as in RunLinearMutation.
std::string ResolveIssueUuid(const std::string& apiUrl, const std::string& apiKey, const std::string& identifier,
                             std::string& outError, long* outStatus = nullptr) {
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = identifier;
    const std::string body =
        smatchet::linear::BuildGraphQLBody(smatchet::linear::ResolveIssueQueryDocument(), variables);
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostLogged("LinearClient", apiUrl, BuildLinearHeaders(apiKey), body);
    if (outStatus) {
        *outStatus = resp.status_code;
    }

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string errorMessage;
    if (resp.status_code != 200 || parsed.is_discarded() ||
        smatchet::linear::LinearResponseHasErrors(parsed, errorMessage)) {
        outError = !errorMessage.empty()
                       ? errorMessage
                       : smatchet::linear::ExtractLinearErrorMessage(static_cast<int>(resp.status_code), resp.text);
        return "";
    }
    return smatchet::linear::ParseResolvedIssueUuid(parsed, identifier, outError);
}

} // namespace

// === ITrackerIssueMutations ===

TrackerError LinearClient::UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) {
    // `fields` is a ready IssueUpdateInput (built by BuildFieldPayload). Resolve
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

    // A failure keeps its HTTP kind (Quality Pillar 6): an unreachable host (status 0) is Transport,
    // so the edit is retryable and reaches the offline queue. issueUpdate is a set-replace, so a
    // replay after a lost response is safe. A 200 carrying GraphQL errors stays InvalidRequest.
    std::string resolveError;
    long resolveStatus = 200;
    const std::string uuid = ResolveIssueUuid(auth.ApiUrl, auth.ApiKey, issueId, resolveError, &resolveStatus);
    if (uuid.empty()) {
        LOG_ERROR("LinearClient::UpdateIssueFields: resolve %s failed — %s", issueId.c_str(), resolveError.c_str());
        return resolveStatus != 200 ? ClassifyRejectedHttpStatus(resolveStatus, resolveError)
                                    : TrackerErrorInvalidRequest(resolveError);
    }

    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = uuid;
    variables["input"] = fields;
    nlohmann::json updatedIssue;
    std::string outError;
    long mutationStatus = 200;
    if (!RunLinearMutation(auth.ApiUrl, auth.ApiKey, smatchet::linear::IssueUpdateMutationDocument(), variables,
                           "issueUpdate", updatedIssue, outError, &mutationStatus)) {
        LOG_ERROR("LinearClient::UpdateIssueFields: issueUpdate %s failed — %s", issueId.c_str(), outError.c_str());
        return mutationStatus != 200 ? ClassifyRejectedHttpStatus(mutationStatus, outError)
                                     : TrackerErrorInvalidRequest(outError);
    }
    LOG_INFO("LinearClient::UpdateIssueFields: updated %s (uuid=%s)", issueId.c_str(), uuid.c_str());
    return TrackerError::Ok();
}

Result<nlohmann::json, TrackerError> LinearClient::BuildFieldPayload(const TrackerField& field,
                                                                     const std::vector<std::string>& values) {
    // Pure — maps the Smatchet field id + set-replace values to a single
    // IssueUpdateInput key. Unknown ids → Err "field not editable on Linear".
    return smatchet::linear::BuildIssueUpdateInput(field, values);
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

    nlohmann::json variables = nlohmann::json::object();
    variables["input"] = std::move(input);
    nlohmann::json createdIssue;
    std::string outError;
    TrackerError classified;
    if (!RunLinearMutation(auth.ApiUrl, auth.ApiKey, smatchet::linear::IssueCreateMutationDocument(), variables,
                           "issueCreate", createdIssue, outError, nullptr, &classified)) {
        LOG_ERROR("LinearClient::CreateIssue: issueCreate failed — %s", outError.c_str());
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false, outError);
        return CreateResult::Err(std::move(classified));
    }

    // issueCreate{ issue{ identifier } } — the identifier ("ENG-123") is the
    // CachedTicket.id the grid keys by. A 2xx success with no identifier is a
    // "created, key unknown" case → Ok(empty), matching the Plane/GitHub contract.
    const std::string identifier = smatchet::linear::ParseCreatedIssueIdentifier(createdIssue);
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
    // commentCreate with the body. Direct-post: comments are exempt from the
    // offline-queue + audit-trail wiring (mirrors the Jira/GitHub comment post).
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    if (auth.ApiKey.empty()) {
        return TrackerErrorAuth(kApiKeyMissingError);
    }

    std::string resolveError;
    const std::string uuid = ResolveIssueUuid(auth.ApiUrl, auth.ApiKey, issueKey, resolveError);
    if (uuid.empty()) {
        LOG_ERROR("LinearClient::AddIssueCommentPlain: resolve %s failed — %s", issueKey.c_str(), resolveError.c_str());
        return TrackerErrorInvalidRequest(resolveError);
    }

    nlohmann::json variables = nlohmann::json::object();
    variables["input"] = smatchet::linear::BuildCommentCreateInput(uuid, plainText);
    nlohmann::json ignoredIssue;
    std::string outError;
    if (!RunLinearMutation(auth.ApiUrl, auth.ApiKey, smatchet::linear::CommentCreateMutationDocument(), variables,
                           "commentCreate", ignoredIssue, outError)) {
        LOG_ERROR("LinearClient::AddIssueCommentPlain: commentCreate %s failed — %s", issueKey.c_str(),
                  outError.c_str());
        return TrackerErrorInvalidRequest(outError);
    }
    LOG_INFO("LinearClient::AddIssueCommentPlain: commented on %s (uuid=%s)", issueKey.c_str(), uuid.c_str());
    return TrackerError::Ok();
}
