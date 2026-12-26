#include "PlaneClient.h"
#include "PlaneClient_Internal.h"
#include "PlaneCommentMappingPure.h"
#include "PlaneIssueMappingPure.h"

#include "BackendAuditTrail.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "MarkdownConvert.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "TrackerHttpUtils.h"
#include "TrackerLabelsPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cpr/cpr.h>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using smatchet::plane::NormalizePlanePriority;
using smatchet::plane_detail::JsonFieldToString;
using smatchet::plane_detail::NormalizePlaneApiBase;
using smatchet::plane_detail::ResolvePlaneProject;

namespace {

constexpr const char* kCycleRemovalUnsupported = "Taking a Plane issue out of its cycle is not supported here.";

// Plane reports a rejected write as {"error": ...}, {"detail": ...} or an object of field errors.
std::string DescribeRejectedWrite(const cpr::Response& response) {
    std::string detail = response.text;
    std::string parseErr;
    const nlohmann::json body = smatchet::json_safe::ParseBounded(response.text, parseErr);
    if (parseErr.empty() && body.is_object()) {
        const nlohmann::json& shown =
            body.contains("error") ? body["error"] : (body.contains("detail") ? body["detail"] : body);
        detail = shown.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    return "Plane API error: " + std::to_string(response.status_code) + " " + RedactHttpBodyForLog(detail);
}

cpr::Header ToHeader(const std::unordered_map<std::string, std::string>& pairs) {
    cpr::Header headers;
    headers.insert(pairs.begin(), pairs.end());
    return headers;
}

std::string ProjectUrl(const TrackerConfig& cfg, const std::string& projectId) {
    return NormalizePlaneApiBase(cfg.PlaneUrl) + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/" +
           UrlEncode(projectId);
}

std::string WorkItemUrl(const TrackerConfig& cfg, const std::string& projectId, const std::string& issueId) {
    return ProjectUrl(cfg, projectId) + "/work-items/" + UrlEncode(issueId) + "/";
}

// Backend Audit names the title `summary`, so its redaction rule for titles applies to Plane too.
nlohmann::json AuditDiff(const nlohmann::json& fields) {
    nlohmann::json shown = fields;
    if (shown.is_object() && shown.contains("name")) {
        shown["summary"] = std::move(shown["name"]);
        shown.erase("name");
    }
    return nlohmann::json{{"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore(shown)}};
}

TrackerError NotSent(TrackerError error) {
    error.RequestNotSent = true;
    return error;
}

// Markdown (or the raw HTML the modal keeps when it cannot round-trip it) as the HTML subset Plane accepts. HTML is
// sniffed by "starts with `<` and contains a closing tag", which is essentially never true for typed Markdown. See
// docs/plans/rich-text-editing-v2-remaining.md.
std::string ToPlaneHtml(const std::string& text) {
    if (text.empty()) {
        return text;
    }
    const auto first =
        std::find_if(text.begin(), text.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)) == 0; });
    const bool rawHtml = first != text.end() && *first == '<' && text.find("</") != std::string::npos;
    return rawHtml ? text : MarkdownConvert::MarkdownToHtml(text);
}

// The non-blank draft value of `fieldId`, or nullptr.
const std::string* DraftValue(const IssueDraft& draft, const char* fieldId) {
    const auto it = draft.FieldValues.find(fieldId);
    return it != draft.FieldValues.end() && !TrimCopy(it->second).empty() ? &it->second : nullptr;
}

const TrackerField* FindField(const std::vector<TrackerField>& catalog, const std::string& fieldId) {
    const auto it =
        std::find_if(catalog.begin(), catalog.end(), [&fieldId](const TrackerField& f) { return f.Id == fieldId; });
    return it != catalog.end() ? &*it : nullptr;
}

// The name behind an account id; a value that is no known id is already a name and is returned as it is.
std::string UserLabel(const std::vector<TrackerUser>& users, const TrackerField& field, const std::string& value) {
    const auto user =
        std::find_if(users.begin(), users.end(), [&value](const TrackerUser& u) { return u.AccountId == value; });
    if (user != users.end()) {
        return user->DisplayName;
    }
    const auto option = std::find_if(field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(),
                                     [&value](const TrackerFieldOption& o) { return o.Id == value; });
    // A catalog saved by an older version holds the names as Plane spells them.
    return option != field.AllowedValueOptions.end() ? smatchet::plane::PlanePersonLabel(option->Value) : value;
}

template <typename Entries, typename ToLookup>
std::vector<smatchet::plane::UserDisplayLookup> KnownEntries(const Entries& cached, const TrackerField* field,
                                                             ToLookup toLookup) {
    std::vector<smatchet::plane::UserDisplayLookup> known;
    known.reserve(cached.size());
    std::transform(cached.begin(), cached.end(), std::back_inserter(known), toLookup);
    if (known.empty() && field != nullptr) {
        std::transform(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(), std::back_inserter(known),
                       [](const TrackerFieldOption& option) {
                           return smatchet::plane::UserDisplayLookup{option.Id, option.Value};
                       });
    }
    return known;
}

} // namespace

void PlaneClient::SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> token) {
    // Single-writer (AppController, before any worker spawns / during backend create) — plain store.
    mutationCancel_ = std::move(token);
}

Result<nlohmann::json, TrackerError> PlaneClient::FetchWorkItemByKey(const TrackerConfig& cfg,
                                                                     const std::string& visualKey) const {
    const std::string url = NormalizePlaneApiBase(cfg.PlaneUrl) + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug +
                            "/work-items/" + UrlEncode(visualKey) + "/";
    cpr::Parameters params;
    params.Add({"expand", "assignees,labels,state"});
    const cpr::Response response =
        TrackerGetLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg)), params, CancelCheck());
    const std::string what = "Looking up Plane issue " + visualKey;
    if (response.status_code != 200) {
        return Result<nlohmann::json, TrackerError>::Err(
            ClassifyRejectedTrackerResponse(response, DescribeRejectedResponse(what, response)));
    }
    std::string parseErr;
    nlohmann::json item = smatchet::json_safe::ParseBounded(response.text, parseErr);
    return parseErr.empty() ? Result<nlohmann::json, TrackerError>::Ok(std::move(item))
                            : Result<nlohmann::json, TrackerError>::Err(TrackerErrorParse(what + ": " + parseErr));
}

Result<PlaneClient::IssueTarget, TrackerError> PlaneClient::ResolveIssueTarget(const TrackerConfig& cfg,
                                                                               const std::string& issueKey) {
    using TargetResult = Result<IssueTarget, TrackerError>;
    IssueTarget target;
    if (smatchet::plane::LooksLikePlaneUuid(issueKey)) {
        target.IssueId = issueKey;
        {
            std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
            target.ProjectId = planeProjectId_;
        }
        if (!target.ProjectId.empty()) {
            return TargetResult::Ok(std::move(target));
        }
        // No global cfg.PlaneProjectId: the active view's query carries the project.
        std::string identifier;
        std::string error;
        TrackerError classified;
        if (!ResolvePlaneProject(NormalizePlaneApiBase(cfg.PlaneUrl), cfg, ExtractProjectFromQuery(cfg.JqlQuery),
                                 ToHeader(BuildPlaneHeaders(cfg)), target.ProjectId, identifier, &error, &classified)) {
            return TargetResult::Err(NotSent(classified.IsOk() ? TrackerErrorUnknown(error) : classified));
        }
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        if (planeProjectId_.empty()) { // a sync may have set it meanwhile
            planeProjectId_ = target.ProjectId;
            planeProjectIdentifier_ = identifier;
        }
        return TargetResult::Ok(std::move(target));
    }
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        const auto known = keyToId_.find(issueKey);
        if (known != keyToId_.end()) {
            return TargetResult::Ok(known->second);
        }
    }
    if (smatchet::plane::PlaneProjectIdentifierOfKey(issueKey).empty()) {
        return TargetResult::Err(NotSent(TrackerErrorInvalidRequest("'" + issueKey + "' is not a Plane issue key.")));
    }
    // Not among the loaded rows: an edit replayed after a restart, or an issue outside the view.
    const Result<nlohmann::json, TrackerError> item = FetchWorkItemByKey(cfg, issueKey);
    if (!item) {
        return TargetResult::Err(NotSent(item.error()));
    }
    target.IssueId = JsonFieldToString(item.value(), "id");
    // `project` is an id, or an object when the server expands it.
    const auto project = item.value().is_object() ? item.value().find("project") : item.value().end();
    target.ProjectId = project != item.value().end() && project->is_object()
                           ? JsonFieldToString(*project, "id")
                           : JsonFieldToString(item.value(), "project");
    if (target.IssueId.empty() || target.ProjectId.empty()) {
        return TargetResult::Err(
            NotSent(TrackerErrorParse("Plane's answer for " + issueKey + " names no issue id or no project.")));
    }
    if (JsonFieldToString(item.value(), "sequence_id") != issueKey.substr(issueKey.rfind('-') + 1)) {
        return TargetResult::Err(
            NotSent(TrackerErrorParse("Plane answered with another issue than " + issueKey + ".")));
    }
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    keyToId_[issueKey] = target;
    return TargetResult::Ok(std::move(target));
}

TrackerError PlaneClient::ResolveParentInPlace(const TrackerConfig& cfg, nlohmann::json& wire) {
    const auto parent = wire.find("parent");
    if (parent == wire.end() || !parent->is_string() ||
        smatchet::plane::LooksLikePlaneUuid(parent->get<std::string>())) {
        return TrackerError::Ok();
    }
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, parent->get<std::string>());
    if (!target) {
        return target.error();
    }
    *parent = target.value().IssueId;
    return TrackerError::Ok();
}

std::function<bool()> PlaneClient::CancelCheck() const {
    const std::shared_ptr<std::atomic<bool>> token = mutationCancel_;
    if (!token) {
        return nullptr;
    }
    return [token]() { return token->load(); };
}

TrackerError PlaneClient::UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) {
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-update");
    BackendAuditTrail::AppendBegin("issue_update_fields", "plane_client", issueId, auditOp, AuditDiff(fields));
    const TrackerError error = SendIssueUpdate(issueId, fields);
    BackendAuditTrail::AppendResult("issue_update_fields", "plane_client", issueId, auditOp, error.IsOk(),
                                    error.Detail);
    return error;
}

TrackerError PlaneClient::SendIssueUpdate(const std::string& issueId, const nlohmann::json& fields) {
    const TrackerConfig cfg = ConfigManager::Load();
    nlohmann::json wire = smatchet::plane::ToPlaneWireFields(fields);
    const auto cycle = wire.find("cycle");
    if (cycle != wire.end()) {
        if (cycle->is_null()) {
            return TrackerErrorInvalidRequest(kCycleRemovalUnsupported);
        }
        if (wire.size() != 1 || !cycle->is_string()) {
            return TrackerErrorInvalidRequest("A Plane cycle is set on its own, not together with other fields.");
        }
        return SendIssueToCycle(cfg, issueId, cycle->get<std::string>());
    }
    // The lookups run without the cache lock, so UI-thread display-name lookups never wait on them.
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueId);
    if (!target) {
        return target.error();
    }
    const TrackerError parentError = ResolveParentInPlace(cfg, wire);
    if (!parentError.IsOk()) {
        return parentError;
    }

    const std::string url = WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId);
    // §B2 decision (2026-07-05): this stays a SINGLE HTTP attempt — do NOT wrap in
    // TrackerHttpRequestWithRetry. UpdateIssueFields is driven by the offline-queue replay loop
    // (OfflineQueueService::ReplayOneFieldEdit), which already retries transient failures on its
    // own tick with attempt bookkeeping; adding per-call retry here would stack two retry loops
    // and block the replay worker for the internal backoff. Direct (online) callers accept a
    // single attempt and surface a retryable TrackerError to the user.
    const cpr::Response response =
        TrackerPatchLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg)), wire.dump(), CancelCheck());
    LogTrackerHttpResult("PlaneClient", "PATCH", url, response);
    if (response.status_code != 200 && response.status_code != 204) {
        return ClassifyRejectedTrackerResponse(response, DescribeRejectedWrite(response));
    }
    return TrackerError::Ok();
}

Result<bool, TrackerError> PlaneClient::ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) {
    using ProbeResult = Result<bool, TrackerError>;
    // ticket-change-monitor: one work-item GET to tell a deletion (404 → Ok(false)) apart from an
    // issue that merely left the view (still 200 → Ok(true)). Mirrors UpdateIssueFields' project +
    // visual-key→UUID resolution. Any other non-200 is an inconclusive Err the reconcile treats
    // non-destructively (keeps the shared cache row).
    if (issueKey.empty()) {
        return ProbeResult::Err(TrackerErrorInvalidRequest("ProbeIssueExists: empty issue key"));
    }
    if (!smatchet::plane::LooksLikePlaneUuid(issueKey)) {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        if (keyToId_.count(issueKey) == 0) {
            // Not among the loaded rows. A 404 from the lookup by key cannot tell a deleted issue from a server
            // without that route, and "deleted" erases the cached row, so say "still exists" instead of asking.
            LOG_INFO("PlaneClient::ProbeIssueExists: no cached UUID for '%s'; treating as still-exists",
                     issueKey.c_str());
            return ProbeResult::Ok(true);
        }
    }
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKey);
    if (!target) {
        return ProbeResult::Err(target.error());
    }
    const std::string url = WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId);
    return TrackerHttpPure::ClassifyIssueExistsProbe(
        TrackerGetLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg))).status_code);
}

Result<std::vector<std::string>> PlaneClient::ResolveMemberIds(const TrackerField* field,
                                                               const std::vector<std::string>& values) const {
    std::vector<smatchet::plane::UserDisplayLookup> known;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        known = KnownEntries(cachedUsers_, field, [](const TrackerUser& u) {
            return smatchet::plane::UserDisplayLookup{u.AccountId, u.DisplayName};
        });
    }
    return smatchet::plane::ResolvePlaneIds(values, known, smatchet::plane::kPlaneMemberNoun);
}

Result<std::vector<std::string>> PlaneClient::ResolveLabelIds(const TrackerField* field,
                                                              const std::vector<std::string>& values) const {
    std::vector<smatchet::plane::UserDisplayLookup> known;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        known = KnownEntries(cachedLabels_, field,
                             [](const CachedLabel& l) { return smatchet::plane::UserDisplayLookup{l.Id, l.Name}; });
    }
    // The value is comma-joined text, so a label with a comma in its name arrives as its parts.
    std::vector<std::string> names;
    names.reserve(known.size());
    std::transform(known.begin(), known.end(), std::back_inserter(names),
                   [](const smatchet::plane::UserDisplayLookup& label) { return label.DisplayName; });
    std::vector<std::string> wanted = values;
    std::string unclearLabel;
    if (!TrackerLabelsPure::RejoinKnownLabels(names, wanted, unclearLabel)) {
        return Result<std::vector<std::string>>::Err(TrackerLabelsPure::UnclearLabelError(unclearLabel));
    }
    return smatchet::plane::ResolvePlaneIds(wanted, known, "label");
}

Result<nlohmann::json, TrackerError> PlaneClient::BuildFieldPayload(const TrackerField& field,
                                                                    const std::vector<std::string>& values) {
    using PayloadResult = Result<nlohmann::json, TrackerError>;
    const std::string first = values.empty() ? std::string() : values.front();
    nlohmann::json payload = nlohmann::json::object();
    if (field.Id == "summary") {
        payload["name"] = first;
    } else if (field.Id == "description") {
        payload["description_html"] = ToPlaneHtml(first);
    } else if (field.Id == "priority") {
        const Result<std::string> priority = NormalizePlanePriority(first);
        if (!priority) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(priority.error()));
        }
        payload["priority"] = priority.value();
    } else if (field.Id == "status") {
        payload["state"] = first;
    } else if (field.Id == "assignee") {
        const Result<std::vector<std::string>> people = ResolveMemberIds(&field, values);
        if (!people) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(people.error()));
        }
        payload["assignee"] = JoinStrings(people.value(), ", "); // ToPlaneWireFields sends it as the `assignees` list
    } else if (field.Id == "labels") {
        const Result<std::vector<std::string>> labels = ResolveLabelIds(&field, values);
        if (!labels) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(labels.error()));
        }
        payload["labels"] = labels.value();
    } else if (field.Id == "sprint") {
        if (first.empty()) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(kCycleRemovalUnsupported));
        }
        payload["cycle"] = first; // sent on its own, through the cycle's route
    } else {
        return PayloadResult::Err(TrackerErrorInvalidRequest("Field not supported for update in Plane: " + field.Id));
    }
    return PayloadResult::Ok(std::move(payload));
}

std::string PlaneClient::ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                             const std::string& value) const {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    if (fieldId == "status") {
        auto sIt =
            std::find_if(cachedStates_.begin(), cachedStates_.end(), [&](const auto& s) { return s.Id == value; });
        if (sIt != cachedStates_.end())
            return sIt->Name;
    }

    if (!field) {
        return value;
    }
    if (field->Id == "sprint") {
        auto cIt =
            std::find_if(cachedCycles_.begin(), cachedCycles_.end(), [&](const auto& c) { return c.Id == value; });
        if (cIt != cachedCycles_.end())
            return cIt->Name;
    }
    if (field->Id == "issuetype") {
        auto optIt = std::find_if(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(),
                                  [&](const auto& opt) { return opt.Id == value; });
        if (optIt != field->AllowedValueOptions.end())
            return optIt->Value;
    }
    if (field->Id == "assignee" || field->IsUserType) {
        std::string shown;
        for (const std::string& part : SplitAndTrim(value)) { // several assignees are one joined text
            if (!shown.empty()) {
                shown += ", ";
            }
            shown += UserLabel(cachedUsers_, *field, part);
        }
        return shown;
    }
    if (field->Id == "labels") {
        // Multi-select labels might be comma-separated or single UUID
        if (value.find(',') != std::string::npos) {
            std::vector<std::string> parts = SplitAndTrim(value);
            std::string resolved;
            for (size_t i = 0; i < parts.size(); ++i) {
                if (i > 0)
                    resolved += ", ";
                auto lIt = std::find_if(cachedLabels_.begin(), cachedLabels_.end(),
                                        [&](const auto& l) { return l.Id == parts[i]; });
                if (lIt != cachedLabels_.end()) {
                    resolved += lIt->Name;
                } else {
                    auto optIt = std::find_if(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(),
                                              [&](const auto& opt) { return opt.Id == parts[i]; });
                    if (optIt != field->AllowedValueOptions.end()) {
                        resolved += optIt->Value;
                    } else {
                        resolved += parts[i];
                    }
                }
            }
            return resolved;
        } else {
            auto lIt =
                std::find_if(cachedLabels_.begin(), cachedLabels_.end(), [&](const auto& l) { return l.Id == value; });
            if (lIt != cachedLabels_.end())
                return lIt->Name;

            auto optIt = std::find_if(field->AllowedValueOptions.begin(), field->AllowedValueOptions.end(),
                                      [&](const auto& opt) { return opt.Id == value; });
            if (optIt != field->AllowedValueOptions.end())
                return optIt->Value;
        }
    }

    return value;
}

Result<std::string, TrackerError> PlaneClient::CreateIssue(const nlohmann::json& fields) {
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-create");
    BackendAuditTrail::AppendBegin("issue_create", "plane_client", std::string(), auditOp, AuditDiff(fields));
    Result<std::string, TrackerError> created = SendIssueCreate(fields);
    BackendAuditTrail::AppendResult("issue_create", "plane_client", created ? created.value() : std::string(), auditOp,
                                    created.has_value(), created ? std::string() : created.error().Detail);
    return created;
}

Result<std::string, TrackerError> PlaneClient::SendIssueCreate(const nlohmann::json& fields) {
    std::string outError;
    // Resolve config + headers + project under the cache lock, then drop the lock before the HTTP
    // POST so UI display-name lookups are not blocked during the round trip. Re-acquire briefly at
    // the end to record `visualKey -> uuid` in `keyToId_`.
    // Backlog #12: the cfg snapshot and the cache read must happen under the same lock.
    // Snapshotting cfg before the lock would let a concurrent ConfigManager::Save() rotate
    // credentials or workspace identifiers between the snapshot and the cache lookup — the
    // request would then go out with stale auth while the cache was inspected with fresh state.
    std::string planeApi;
    cpr::Header headers;
    std::string workspaceSlug;
    std::string resolvedProjectId;
    std::string projectIdentifier;
    TrackerConfig cfg;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        cfg = ConfigManager::Load();
        // No global cfg.PlaneProjectId (see remove-global-project-key.md §2.5).
        // Resolve from the active view's query — same pattern as UpdateIssueFields above.
        const std::string projectKey = ExtractProjectFromQuery(cfg.JqlQuery);
        planeApi = NormalizePlaneApiBase(cfg.PlaneUrl);
        for (const auto& kv : BuildPlaneHeaders(cfg)) {
            headers.insert({kv.first, kv.second});
        }
        workspaceSlug = cfg.PlaneWorkspaceSlug;
        TrackerError resolveClassified;
        if (planeProjectId_.empty()) {
            ResolvePlaneProject(planeApi, cfg, projectKey, headers, planeProjectId_, planeProjectIdentifier_, &outError,
                                &resolveClassified);
        }
        if (planeProjectId_.empty()) {
            // Classified at the resolve failure site (N12 slice 3) so a transport failure stays retryable.
            if (resolveClassified.IsOk()) {
                resolveClassified = TrackerErrorInvalidRequest(outError);
            }
            resolveClassified.RequestNotSent = true; // Project lookup failed before the create POST.
            return Result<std::string, TrackerError>::Err(resolveClassified);
        }
        resolvedProjectId = planeProjectId_;
        projectIdentifier = planeProjectIdentifier_;
    }

    nlohmann::json wire = smatchet::plane::ToPlaneWireFields(fields);
    const TrackerError parentError = ResolveParentInPlace(cfg, wire);
    if (!parentError.IsOk()) {
        return Result<std::string, TrackerError>::Err(parentError);
    }

    const std::string url =
        planeApi + "/api/v1/workspaces/" + workspaceSlug + "/projects/" + resolvedProjectId + "/work-items/";

    // §B2 decision (2026-07-05): SINGLE HTTP attempt — do NOT add retry. CreateIssue is a
    // non-idempotent POST: a retry after the server already committed the create (5xx / timeout
    // after receipt) would duplicate the issue. Durability/retry for queued creates is owned by
    // OfflineQueueService::ReplayOneCreate (which de-dups via the pending-create latch), not here.
    auto response = TrackerPostLogged("PlaneClient", url, headers, wire.dump());
    LogTrackerHttpResult("PlaneClient", "POST", url, response);

    if (response.status_code != 200 && response.status_code != 201) {
        return Result<std::string, TrackerError>::Err(
            ClassifyRejectedTrackerResponse(response, DescribeRejectedWrite(response)));
    }

    try {
        std::string parseErr;
        auto j = smatchet::json_safe::ParseBounded(response.text, parseErr);
        if (!parseErr.empty()) {
            // Network/API tier (exception-handling-policy.md): the create succeeded server-side
            // (2xx above) but its response body did not parse — surface it instead of swallowing,
            // then fall through to an empty key so the caller treats it as "created, key unknown".
            LOG_WARN("PlaneClient::CreateIssue: issue created but response JSON failed to parse: %s", parseErr.c_str());
        } else {
            const std::string uuid = JsonFieldToString(j, "id");
            const std::string visualKey =
                smatchet::plane::PlaneVisualIssueKey(projectIdentifier, JsonFieldToString(j, "sequence_id"), uuid);

            if (!uuid.empty() && !visualKey.empty()) {
                std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
                keyToId_[visualKey] = IssueTarget{resolvedProjectId, uuid};
            }

            return Result<std::string, TrackerError>::Ok(visualKey);
        }
    } catch (const std::exception& ex) {
        // Network/API tier (exception-handling-policy.md): the create succeeded server-side
        // (2xx above) but its response body did not parse — surface it instead of swallowing,
        // then fall through to an empty key so the caller treats it as "created, key unknown".
        LOG_WARN("PlaneClient::CreateIssue: issue created but response JSON failed to parse: %s", ex.what());
    } catch (...) {
        LOG_WARN("PlaneClient::CreateIssue: issue created but response JSON failed to parse: unknown exception");
    }

    // "Created, key unknown" — preserve the prior empty-key-no-error contract: Ok(empty) (NOT Err),
    // so the caller's existing empty-key check reports "Create failed." exactly as before.
    return Result<std::string, TrackerError>::Ok(std::string());
}

Result<std::vector<std::pair<std::string, std::string>>, TrackerError>
PlaneClient::AttachFilesToIssue(const std::string& /*issueKey*/, const std::vector<std::string>& /*absolutePaths*/) {
    return Result<std::vector<std::pair<std::string, std::string>>, TrackerError>::Err(
        TrackerErrorInvalidRequest("AttachFilesToIssue not implemented for Plane"));
}

TrackerError PlaneClient::AddIssueToSprint(const std::string& issueKey, const std::string& sprintId) {
    const std::string auditOp = BackendAuditTrail::MakeOperationId("sprint");
    const nlohmann::json auditData{{"sprint_id", sprintId}};
    BackendAuditTrail::AppendBegin("issue_add_to_sprint", "plane_client", issueKey, auditOp, auditData);
    const TrackerError error = SendIssueToCycle(ConfigManager::Load(), issueKey, sprintId);
    BackendAuditTrail::AppendResult("issue_add_to_sprint", "plane_client", issueKey, auditOp, error.IsOk(),
                                    error.Detail, auditData);
    return error;
}

TrackerError PlaneClient::SendIssueToCycle(const TrackerConfig& cfg, const std::string& issueKey,
                                           const std::string& cycleId) {
    if (cycleId.empty()) {
        return TrackerErrorInvalidRequest("No Plane cycle was named.");
    }
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKey);
    if (!target) {
        return target.error();
    }
    // The work item has no writable cycle field: a cycle takes issues through its own route, and Plane moves an
    // issue that is in another cycle. Adding the same issue twice changes nothing, so a replay is safe.
    const std::string url =
        ProjectUrl(cfg, target.value().ProjectId) + "/cycles/" + UrlEncode(cycleId) + "/cycle-issues/";
    const nlohmann::json body = {{"issues", nlohmann::json::array({target.value().IssueId})}};
    const cpr::Response response =
        TrackerPostLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg)), body.dump(), CancelCheck());
    LogTrackerHttpResult("PlaneClient", "POST", url, response);
    if (response.status_code != 200 && response.status_code != 201) {
        return ClassifyRejectedTrackerResponse(response, DescribeRejectedWrite(response));
    }
    return TrackerError::Ok();
}

TrackerError PlaneClient::AddDraftFields(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                         nlohmann::json& payload) const {
    // Custom fields are read-only (their values have their own endpoint, not covered yet): refuse a draft that sets
    // one instead of dropping the value.
    for (const auto& entry : draft.FieldValues) {
        const TrackerField* const field = FindField(catalog, entry.first);
        const bool custom = field != nullptr ? field->IsCustom : smatchet::plane::LooksLikePlaneUuid(entry.first);
        if (custom && !TrimCopy(entry.second).empty()) {
            return TrackerErrorInvalidRequest("Plane custom fields are read-only here. Remove the value of '" +
                                              (field != nullptr ? field->Name : entry.first) + "' and try again.");
        }
    }
    if (const std::string* title = DraftValue(draft, "summary")) {
        payload["name"] = *title;
    }
    if (const std::string* description = DraftValue(draft, "description")) {
        payload["description_html"] = MarkdownConvert::MarkdownToHtml(*description);
    }
    if (const std::string* raw = DraftValue(draft, "priority")) {
        const Result<std::string> priority = NormalizePlanePriority(*raw);
        if (!priority) {
            return TrackerErrorInvalidRequest(priority.error());
        }
        payload["priority"] = priority.value();
    }
    if (const std::string* state = DraftValue(draft, "status")) {
        payload["state"] = *state;
    }
    if (smatchet::plane::LooksLikePlaneUuid(draft.IssueTypeId)) {
        payload["type_id"] = draft.IssueTypeId;
    } else if (!draft.IssueTypeId.empty() || !draft.IssueTypeName.empty()) {
        // Plane takes a type by id only, and many projects have no types: the project's default applies.
        LOG_INFO("PlaneClient: issue type '%s' has no Plane id; the project's default type is used",
                 draft.IssueTypeName.empty() ? draft.IssueTypeId.c_str() : draft.IssueTypeName.c_str());
    }
    if (!draft.ParentKey.empty()) {
        payload["parent"] = draft.ParentKey; // the sending call turns the key into the id
    }
    if (const std::string* assignee = DraftValue(draft, "assignee")) {
        const Result<std::vector<std::string>> people = ResolveMemberIds(FindField(catalog, "assignee"), {*assignee});
        if (!people) {
            return TrackerErrorInvalidRequest(people.error());
        }
        payload["assignee"] = JoinStrings(people.value(), ", ");
    }
    if (const std::string* names = DraftValue(draft, "labels")) {
        const Result<std::vector<std::string>> labels = ResolveLabelIds(FindField(catalog, "labels"), {*names});
        if (!labels) {
            return TrackerErrorInvalidRequest(labels.error());
        }
        payload["labels"] = labels.value();
    }
    return TrackerError::Ok();
}

Result<nlohmann::json, TrackerError> PlaneClient::BuildCreatePayload(const IssueDraft& draft,
                                                                     const std::vector<TrackerField>& catalog) {
    nlohmann::json payload = {{"name", ""}}; // required by Plane, so a missing title gets its message
    const TrackerError error = AddDraftFields(draft, catalog, payload);
    return error.IsOk() ? Result<nlohmann::json, TrackerError>::Ok(std::move(payload))
                        : Result<nlohmann::json, TrackerError>::Err(error);
}

Result<nlohmann::json, TrackerError> PlaneClient::BuildUpdatePayload(const IssueDraft& draft,
                                                                     const std::vector<TrackerField>& catalog) {
    nlohmann::json payload = nlohmann::json::object();
    const TrackerError error = AddDraftFields(draft, catalog, payload);
    return error.IsOk() ? Result<nlohmann::json, TrackerError>::Ok(std::move(payload))
                        : Result<nlohmann::json, TrackerError>::Err(error);
}

Result<std::vector<TrackerIssueComment>, TrackerError> PlaneClient::FetchIssueComments(const std::string& issueKey) {
    using CommentsResult = Result<std::vector<TrackerIssueComment>, TrackerError>;
    // No cfg parameter on this interface — resolve from the settled on-disk config
    // (same per-request pattern UpdateIssueFields / CreateIssue use).
    TrackerConfig cfg = ConfigManager::Load();
    if (cfg.PlaneUrl.empty() || cfg.PlaneApiKey.empty() || cfg.PlaneWorkspaceSlug.empty()) {
        return CommentsResult::Err(TrackerErrorAuth("Missing Plane URL, API key, or workspace slug."));
    }

    const cpr::Header headers = ToHeader(BuildPlaneHeaders(cfg));
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKey);
    if (!target) {
        return CommentsResult::Err(target.error());
    }
    const std::string commentsUrl = WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId) + "comments/";

    std::vector<TrackerIssueComment> mapped;
    // The Plane cursor-pagination loop is the uniform tracker idiom; the per-page bodies differ, so a
    // shared callback helper across independent fetches is not worth the coupling.
    // SMATCHET_DEVIATION(rule=duplication; reason=Plane cursor-pagination idiom; owner=tracker-backend; revisit=2027-07-15)
    std::string cursor;
    // Follow Plane's cursor pagination so comments beyond the first page are returned (DR25).
    // The page cap bounds a cursor that never signals end-of-list.
    for (int page = 0; page < 100; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", "100"});
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        const cpr::Response resp = TrackerGetLogged("PlaneClient", commentsUrl, headers, params);
        LogTrackerHttpResult("PlaneClient", "GET", commentsUrl, resp);
        if (resp.status_code != 200) {
            const std::string msg = "Plane API error: " + std::to_string(resp.status_code);
            LOG_ERROR("PlaneClient::FetchIssueComments: HTTP %ld for %s", resp.status_code, issueKey.c_str());
            return CommentsResult::Err(ClassifyRejectedHttpStatus(resp.status_code, msg));
        }

        std::string parseErr;
        const nlohmann::json parsedJson = smatchet::json_safe::ParseBounded(StripUtf8BomCopy(resp.text), parseErr);
        if (!parseErr.empty()) {
            LOG_ERROR("PlaneClient::FetchIssueComments: invalid JSON for %s: %s", issueKey.c_str(), parseErr.c_str());
            return CommentsResult::Err(TrackerErrorParse("Plane issue-comments response was not valid JSON."));
        }
        // Plane returns either a bare array or a paginated `{ "results": [...] }` envelope.
        const nlohmann::json& nodes =
            (parsedJson.is_object() && parsedJson.contains("results")) ? parsedJson["results"] : parsedJson;
        std::vector<TrackerIssueComment> pageComments = smatchet::plane::MapPlaneIssueComments(nodes);
        mapped.insert(mapped.end(), std::make_move_iterator(pageComments.begin()),
                      std::make_move_iterator(pageComments.end()));
        cursor = smatchet::plane::NextPaginationCursor(parsedJson);
        if (cursor.empty()) {
            break;
        }
    }
    LOG_INFO("PlaneClient::FetchIssueComments: %s → %zu comments", issueKey.c_str(), mapped.size());
    return CommentsResult::Ok(std::move(mapped));
}

TrackerError PlaneClient::AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                               const std::string& plainText) {
    // cfg-carrying mutation — resolve credentials from the live cfg (matches CreateIssue /
    // UpdateIssueFields). Direct-post: comments are exempt from the offline-queue + audit-trail
    // wiring (mirrors the existing GitHub / Jira comment post paths).
    if (cfg.PlaneUrl.empty() || cfg.PlaneApiKey.empty() || cfg.PlaneWorkspaceSlug.empty()) {
        return TrackerErrorAuth("Missing Plane URL, API key, or workspace slug.");
    }

    const cpr::Header headers = ToHeader(BuildPlaneHeaders(cfg));
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKey);
    if (!target) {
        return target.error();
    }
    const std::string commentsUrl = WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId) + "comments/";

    nlohmann::json body = nlohmann::json::object();
    // Plane stores comment bodies as HTML; convert the plain/Markdown text the modal produced
    // into the HTML subset Plane accepts (same converter the description field uses).
    body["comment_html"] = MarkdownConvert::MarkdownToHtml(plainText);

    const cpr::Response resp = TrackerPostLogged("PlaneClient", commentsUrl, headers, body.dump());
    LogTrackerHttpResult("PlaneClient", "POST", commentsUrl, resp);
    if (resp.status_code != 200 && resp.status_code != 201) {
        const std::string msg = "Plane API error: " + std::to_string(resp.status_code);
        LOG_ERROR("PlaneClient::AddIssueCommentPlain: HTTP %ld for %s", resp.status_code, issueKey.c_str());
        return ClassifyRejectedTrackerResponse(resp, msg);
    }
    return TrackerError::Ok();
}
