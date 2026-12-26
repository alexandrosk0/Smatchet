#include "LinearClient.h"

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "IssueCreatePipelineHelpers.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "LinearClientHelpers.h"
#include "LinearGraphQl.h"
#include "LinearIssueSearch.h" // BuildLinearHeaders
#include "LinearMutationPure.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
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

namespace {

// True when a 200 with `errors` says the mutation did not run: Linear blames the input, or the reply has no `data`,
// which GraphQL sends only when nothing was executed. Any other error may come from after the write.
bool MutationWasRefused(const nlohmann::json& parsed) {
    if (!parsed.is_object()) {
        return false;
    }
    const nlohmann::json::const_iterator errors = parsed.find("errors");
    if (errors == parsed.end() || !errors->is_array() || errors->empty()) {
        return false;
    }
    if (parsed.find("data") == parsed.end()) {
        return true;
    }
    return std::all_of(errors->begin(), errors->end(), [](const nlohmann::json& error) {
        if (!error.is_object()) {
            return false;
        }
        const nlohmann::json::const_iterator extensions = error.find("extensions");
        if (extensions == error.end() || !extensions->is_object()) {
            return false;
        }
        const nlohmann::json::const_iterator userError = extensions->find("userError");
        return userError != extensions->end() && userError->is_boolean() && userError->get<bool>();
    });
}

// Sends one mutation and returns the `issue` object of its payload (null for commentCreate). A failure keeps its kind,
// so an unreachable host is retryable. InvalidRequest is only for a write Linear says it did not make; a 200 that
// leaves it open (unreadable, no answer for the mutation, an error from after the write) is Parse, ServerError or
// Unknown, never resent blind. Pillar-2: only reachable from the create/update/offline-replay worker paths.
Result<nlohmann::json, TrackerError> RunLinearMutation(const smatchet::linear::LinearRequestAuth& auth,
                                                       const char* document, const nlohmann::json& variables,
                                                       const char* mutationName) {
    using MutationResult = Result<nlohmann::json, TrackerError>;
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp =
        TrackerPostLogged("LinearClient", auth.ApiUrl, smatchet::linear::BuildLinearHeaders(auth.ApiKey),
                          smatchet::linear::BuildGraphQLBody(document, variables));
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    const nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    nlohmann::json issue;
    if (resp.status_code == 200 && smatchet::linear::ParseMutationSucceeded(parsed, mutationName, issue)) {
        return MutationResult::Ok(std::move(issue)); // `errors` beside it are about a field of the reply
    }
    std::string errors;
    if (resp.status_code != 200 || parsed.is_discarded() || smatchet::linear::LinearResponseHasErrors(parsed, errors)) {
        TrackerError error = smatchet::linear::ClassifyLinearFailure(resp, parsed);
        const bool started = parsed.is_object() && parsed.contains("data") && parsed["data"].is_object();
        const bool open = error.Kind == TrackerErrorKind::InvalidRequest || (started && error.ProvablyNotApplied());
        if (resp.status_code == 200 && open && !MutationWasRefused(parsed)) {
            // A rate limit passes, so it stays retryable, but not as proof that nothing was written.
            error.Kind =
                error.Kind == TrackerErrorKind::RateLimited ? TrackerErrorKind::ServerError : TrackerErrorKind::Unknown;
        }
        return MutationResult::Err(std::move(error));
    }
    if (smatchet::linear::MutationSaysFailed(parsed, mutationName)) {
        return MutationResult::Err(
            TrackerErrorInvalidRequest(std::string("Linear ") + mutationName + " returned success=false"));
    }
    return MutationResult::Err(TrackerErrorParse(std::string("Linear did not say whether ") + mutationName + " ran"));
}

// The issue UUID behind a Linear identifier ("ENG-123"), which the grid carries (CachedTicket.id) and a write needs.
// An Err keeps its kind and has RequestNotSent, since the write it is for was not sent.
Result<std::string, TrackerError> ResolveIssueUuid(const smatchet::linear::LinearRequestAuth& auth,
                                                   const std::string& identifier) {
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = identifier;
    const Result<nlohmann::json, TrackerError> answer =
        smatchet::linear::PostLinearQuery(auth, smatchet::linear::ResolveIssueQueryDocument(), variables);
    TrackerError error;
    if (answer) {
        std::string uuid = smatchet::linear::ParseResolvedIssueUuid(nlohmann::json{{"data", answer.value()}},
                                                                    identifier, error.Detail);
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
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> site = SiteAuth(ConfigManager::Load());
    if (!site) {
        return site.error();
    }
    const smatchet::linear::LinearRequestAuth& auth = site.value();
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

namespace {

// True when `scope` is the name of a project in `catalog` and cannot be a team key (capitals and digits): the Project
// column of an imported row holds either.
bool NamesListedProject(const std::vector<TrackerField>& catalog, const std::string& scope) {
    const auto inTeamKey = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    if (std::all_of(scope.begin(), scope.end(), inTeamKey)) {
        return false;
    }
    return std::any_of(catalog.begin(), catalog.end(), [&scope](const TrackerField& field) {
        return field.Id == "project" &&
               std::any_of(field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(),
                           [&scope](const TrackerFieldOption& option) { return option.Value == scope; });
    });
}

} // namespace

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
    // The issue belongs to the team the draft names (ProjectKey). A draft without one goes to the team this client was
    // made for, never to one configured since (#2922); a client tied to no team uses the settled on-disk config
    // (issue #979). No request is made here: a team known by its key only is left for CreateIssue to look up.
    std::string ownId = teamId_;
    std::string ownKey = teamKey_;
    if (ownId.empty() && ownKey.empty()) {
        const TrackerConfig cfg = ConfigManager::Load();
        ownId = cfg.LinearTeamId;
        ownKey = cfg.LinearTeamKey;
    }
    const std::string& asked = draft.ProjectKey;
    const bool ownTeam = asked.empty() || asked == ownId || EqualsIgnoreCaseAscii(asked, ownKey);
    if (ownTeam) {
        return smatchet::linear::BuildIssueCreateInput(draft, catalog, ownId, ownKey);
    }
    if (NamesListedProject(catalog, asked)) {
        IssueDraft inProject = draft;
        inProject.ProjectKey.clear();
        inProject.FieldValues.emplace("project", asked); // a project the row sets itself wins
        return smatchet::linear::BuildIssueCreateInput(inProject, catalog, ownId, ownKey);
    }
    const bool isId = asked.find('-') != std::string::npos; // a team key has no '-'
    return smatchet::linear::BuildIssueCreateInput(draft, catalog, isId ? asked : std::string(), asked);
}

Result<std::string, TrackerError> LinearClient::CreateIssue(const nlohmann::json& fields) {
    using CreateResult = Result<std::string, TrackerError>;
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-create");
    BackendAuditTrail::AppendBegin("issue_create", "linear_client", std::string(), auditOp,
                                   nlohmann::json{{"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore(fields)}});

    // cfg-less interface — resolve credentials from the settled on-disk config
    // (issue #979). `fields` is a ready IssueCreateInput from BuildCreatePayload.
    const TrackerConfig cfg = ConfigManager::Load();
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> site = SiteAuth(cfg);
    if (!site) {
        BackendAuditTrail::AppendResult("issue_create", "linear_client", std::string(), auditOp, false,
                                        site.error().Detail);
        return CreateResult::Err(site.error());
    }
    const smatchet::linear::LinearRequestAuth& auth = site.value();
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
        Result<std::string, TrackerError> team = ResolveTeamId(auth, cfg, fields[teamKeyField].get<std::string>());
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
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> site = SiteAuth(cfg);
    if (!site) {
        return site.error();
    }
    const smatchet::linear::LinearRequestAuth& auth = site.value();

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
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(ConfigManager::Load());
    if (!auth) {
        return CommentsResult::Err(auth.error());
    }
    std::vector<TrackerIssueComment> comments;
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = issueKey;
    for (int page = 0; page < kMaxPages; ++page) {
        const Result<nlohmann::json, TrackerError> answer =
            smatchet::linear::PostLinearQuery(auth.value(), smatchet::linear::IssueCommentsQueryDocument(), variables);
        if (!answer) {
            LOG_ERROR("LinearClient::FetchIssueComments: %s failed — %s", issueKey.c_str(),
                      answer.error().Detail.c_str());
            return CommentsResult::Err(answer.error());
        }
        std::string cursor;
        if (!smatchet::linear::AppendLinearCommentsPage(nlohmann::json{{"data", answer.value()}}, comments, cursor)) {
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
