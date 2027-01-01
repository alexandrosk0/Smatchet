#include "PlaneClient.h"
#include "PlaneClient_Internal.h"
#include "PlaneCommentMappingPure.h"
#include "PlaneHistoryPure.h"
#include "ParentHierarchyPure.h"
#include "PlaneIssueMappingPure.h"

#include "AuditedCommentPost.h"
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

namespace {

// Where BuildCreatePayload puts the draft's project; CreateIssue takes it out again before it sends the body.
constexpr const char* kCreateProjectField = "project";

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

// Markdown, or the raw HTML the long-text editor keeps when it cannot round-trip it (MarkdownConvert::AsRawHtml), as
// the HTML subset Plane accepts. See docs/plans/rich-text-editing-v2-remaining.md.
std::string ToPlaneHtml(const std::string& text) {
    return text.empty() || MarkdownConvert::IsRawHtml(text) ? text : MarkdownConvert::MarkdownToHtml(text);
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
    // Rows hold the name in this form; one that has it already stays as it is.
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

// The ids and names in a payload's field, one text or a list of them. False when an entry is no text.
bool ReadIdsOrNames(const nlohmann::json& field, std::vector<std::string>& out) {
    const nlohmann::json entries = field.is_array() ? field : nlohmann::json::array({field});
    for (const nlohmann::json& entry : entries) {
        if (!entry.is_string()) {
            return false;
        }
        out.push_back(entry.get<std::string>());
    }
    return true;
}

// Puts the parts of a label whose name holds a comma together again in `values`, the ids and names for a project whose
// labels are `known`. An edit in which such a label cannot be told from its parts is refused.
TrackerError RejoinLabels(const std::vector<smatchet::plane::UserDisplayLookup>& known,
                          std::vector<std::string>& values) {
    std::vector<std::string> knownNames;
    knownNames.reserve(known.size());
    for (const smatchet::plane::UserDisplayLookup& label : known) {
        knownNames.push_back(label.DisplayName);
    }
    const auto nameOf = [&known](const std::string& value) {
        const auto label =
            std::find_if(known.begin(), known.end(), [&value](const smatchet::plane::UserDisplayLookup& entry) {
                return entry.AccountId == value;
            });
        return label != known.end() ? label->DisplayName : value;
    };
    std::vector<std::string> names;
    std::transform(values.begin(), values.end(), std::back_inserter(names), nameOf);
    names.erase(std::remove(names.begin(), names.end(), std::string()), names.end());
    std::string unclear;
    if (!TrackerLabelsPure::RejoinKnownLabels(knownNames, names, unclear)) {
        return NotSent(TrackerErrorInvalidRequest(TrackerLabelsPure::UnclearLabelError(unclear)));
    }
    std::vector<std::string> rejoined;
    std::vector<std::string> covered;
    for (std::string& value : values) { // an id stays an id: two labels can have one name
        std::string name = nameOf(value);
        const bool unnamed = name.empty() && !value.empty();
        if (unnamed || std::find(names.begin(), names.end(), name) != names.end()) {
            rejoined.push_back(std::move(value));
            covered.push_back(std::move(name));
        }
    }
    std::copy_if(names.begin(), names.end(), std::back_inserter(rejoined), [&covered](const std::string& name) {
        return std::find(covered.begin(), covered.end(), name) == covered.end();
    });
    values = std::move(rejoined);
    return TrackerError::Ok();
}

// A label of the project a write goes to, with the parts that the comma-joined text of an edit shows for it.
struct LabelChange {
    std::string Name;
    std::vector<std::string> Parts;
    bool Sent = false;
    bool Held = false;
};

// True when a text can hold a part of both labels at once, so that one can be taken for the other.
bool ShareAPart(const LabelChange& a, const LabelChange& b) {
    if (a.Parts.size() < 2 && b.Parts.size() < 2) {
        return false; // two labels of one name are told apart by their ids
    }
    return std::any_of(a.Parts.begin(), a.Parts.end(), [&b](const std::string& part) {
        return TrackerLabelsPure::ContainsLabelCaseInsensitive(b.Parts, part);
    });
}

// True when a label that is sent shares a part with another one of the project.
bool NeedsHeldLabels(const std::vector<LabelChange>& labels) {
    return std::any_of(labels.begin(), labels.end(), [&labels](const LabelChange& sent) {
        return sent.Sent && std::any_of(labels.begin(), labels.end(), [&sent](const LabelChange& other) {
                   return &other != &sent && ShareAPart(sent, other);
               });
    });
}

// The label with a comma that makes a change unclear, or nullptr: a label that goes shares a part with one that is
// sent, or a label that comes shares one with a label the issue has.
const LabelChange* FindUnclearChange(const std::vector<LabelChange>& labels) {
    for (const LabelChange& changed : labels) {
        if (changed.Sent == changed.Held) {
            continue;
        }
        const auto other = std::find_if(labels.begin(), labels.end(), [&changed](const LabelChange& label) {
            return &label != &changed && (changed.Sent ? label.Held : label.Sent) && ShareAPart(changed, label);
        });
        if (other != labels.end()) {
            return changed.Parts.size() > 1 ? &changed : &*other;
        }
    }
    return nullptr;
}

} // namespace

void PlaneClient::SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> token) {
    // Single-writer (AppController, before any worker spawns / during backend create) — plain store.
    mutationCancel_ = std::move(token);
}

Result<nlohmann::json, TrackerError> PlaneClient::FetchWorkItemByKey(const TrackerConfig& cfg,
                                                                     const std::string& visualKey,
                                                                     const CancelCallback& shouldCancel) const {
    const std::string url = NormalizePlaneApiBase(cfg.PlaneUrl) + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug +
                            "/work-items/" + UrlEncode(visualKey) + "/";
    cpr::Parameters params;
    params.Add({"expand", "assignees,labels,state,parent"});
    const cpr::Response response =
        TrackerGetLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg)), params, CancelCheckOr(shouldCancel));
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
                                                                               const std::string& issueKey,
                                                                               const CancelCallback& shouldCancel) {
    using TargetResult = Result<IssueTarget, TrackerError>;
    TrackerError site = CheckSite(cfg);
    if (!site.IsOk()) {
        return TargetResult::Err(std::move(site));
    }
    IssueTarget target;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        const auto known = keyToId_.find(issueKey); // a work item without a visual key is listed by its UUID
        if (known != keyToId_.end()) {
            return TargetResult::Ok(known->second);
        }
        target.ProjectId = planeProjectId_;
    }
    if (smatchet::plane::LooksLikePlaneUuid(issueKey)) {
        target.IssueId = issueKey;
        if (!target.ProjectId.empty()) {
            return TargetResult::Ok(std::move(target));
        }
        // Before the first sync: the project the view would sync, never the one whose field list was loaded.
        const Result<std::string, TrackerError> viewProject = SyncProject(cfg, std::string());
        if (!viewProject) {
            return TargetResult::Err(NotSent(viewProject.error()));
        }
        if (viewProject.value().empty()) {
            return TargetResult::Err(ProjectNotKnownYet(issueKey));
        }
        const Result<ProjectRef, TrackerError> project = ResolveProject(cfg, viewProject.value(), shouldCancel);
        if (!project) {
            return TargetResult::Err(project.error());
        }
        target.ProjectId = project.value().Id;
        return TargetResult::Ok(std::move(target));
    }
    if (smatchet::plane::PlaneProjectIdentifierOfKey(issueKey).empty()) {
        return TargetResult::Err(NotSent(TrackerErrorInvalidRequest("'" + issueKey + "' is not a Plane issue key.")));
    }
    // Not among the loaded rows: an edit replayed after a restart, or an issue outside the view.
    const Result<nlohmann::json, TrackerError> item = FetchWorkItemByKey(cfg, issueKey, shouldCancel);
    if (!item) {
        return TargetResult::Err(NotSent(item.error()));
    }
    target.IssueId = JsonFieldToString(item.value(), "id");
    target.ProjectId = smatchet::plane::PlaneProjectIdOf(item.value());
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

PlaneClient::OptionOrigin PlaneClient::OriginOfOptions(const std::vector<std::string>& ids,
                                                       const std::string& projectId) const {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    OptionOrigin origin = OptionOrigin::ThisProject;
    for (const std::string& id : ids) {
        if (id.empty()) {
            continue;
        }
        const auto seen = seenOptions_.find(id);
        if (seen == seenOptions_.end() || seen->second.ProjectId.empty()) {
            origin = OptionOrigin::Unknown;
            continue;
        }
        if (seen->second.ProjectId != projectId) {
            return OptionOrigin::OtherProject;
        }
        const auto hasId = [&id](const auto& option) { return option.Id == id; };
        if (std::none_of(cachedStates_.begin(), cachedStates_.end(), hasId) &&
            std::none_of(cachedLabels_.begin(), cachedLabels_.end(), hasId)) {
            origin = OptionOrigin::Unknown; // from an older list: it may be deleted by now
        }
    }
    return origin;
}

bool PlaneClient::HasRowsOfOtherProject() const {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    return std::any_of(keyToId_.begin(), keyToId_.end(), [this](const std::pair<const std::string, IssueTarget>& row) {
        return row.second.ProjectId != listsProject_.Id;
    });
}

void PlaneClient::RememberOptionNames(const TrackerField& field, const std::vector<std::string>& ids) {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    for (const TrackerFieldOption& option : field.AllowedValueOptions) {
        if (std::find(ids.begin(), ids.end(), option.Id) != ids.end()) {
            seenOptions_[option.Id].Name = option.Value;
        }
    }
}

TrackerError PlaneClient::ResolveOtherProjectIds(const std::vector<smatchet::plane::UserDisplayLookup>& known,
                                                 const char* noun, std::vector<std::string>& values) const {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    for (std::string& value : values) {
        if (!smatchet::plane::LooksLikePlaneUuid(value) ||
            std::any_of(known.begin(), known.end(), [&value](const smatchet::plane::UserDisplayLookup& entry) {
                return entry.AccountId == value;
            })) {
            continue; // a name, or already an id of this project
        }
        const auto seen = seenOptions_.find(value);
        if (seen == seenOptions_.end()) {
            TrackerError error = NotSent(TrackerErrorInvalidRequest(std::string("A chosen ") + noun +
                                                                    " does not belong to this issue's Plane project."));
            if (listsProject_.Id.empty()) { // right after a start
                error.Detail += " It is looked up by its name once the field list is loaded.";
                error.WaitsForSetup = true;
            }
            return error;
        }
        // The whole name, and never through ResolvePlaneIds: that one splits what a user typed at its commas.
        const std::string& name = seen->second.Name;
        const auto isNamed = [&name](const smatchet::plane::UserDisplayLookup& entry) {
            return !name.empty() && entry.DisplayName == name;
        };
        if (std::count_if(known.begin(), known.end(), isNamed) != 1) {
            return NotSent(TrackerErrorInvalidRequest("This issue's Plane project does not have exactly one " +
                                                      std::string(noun) + " called '" + name + "'."));
        }
        value = std::find_if(known.begin(), known.end(), isNamed)->AccountId;
    }
    return TrackerError::Ok();
}

TrackerError PlaneClient::CheckLabelChange(const TrackerConfig& cfg, const IssueTarget& issue,
                                           const std::vector<smatchet::plane::UserDisplayLookup>& known,
                                           const std::vector<std::string>& ids) const {
    std::vector<LabelChange> changes(known.size());
    for (std::size_t i = 0; i < known.size(); ++i) {
        changes[i].Name = known[i].DisplayName;
        changes[i].Parts = TrackerLabelsPure::ParseCsv(known[i].DisplayName);
        changes[i].Sent = std::find(ids.begin(), ids.end(), known[i].AccountId) != ids.end();
    }
    if (issue.IssueId.empty() || !NeedsHeldLabels(changes)) {
        return TrackerError::Ok();
    }
    const Result<nlohmann::json, TrackerError> item = TrackerGetJson(
        "PlaneClient", WorkItemUrl(cfg, issue.ProjectId, issue.IssueId), ToHeader(BuildPlaneHeaders(cfg)),
        "Reading the labels of a Plane issue", cpr::Parameters(), CancelCheck());
    if (!item) {
        return NotSent(item.error());
    }
    const auto labels = item.value().is_object() ? item.value().find("labels") : item.value().end();
    if (labels == item.value().end() || !labels->is_array()) {
        return NotSent(TrackerErrorParse("Plane's answer does not say which labels the issue has."));
    }
    for (const nlohmann::json& label : *labels) {
        const std::string id = label.is_string() ? label.get<std::string>() : JsonFieldToString(label, "id");
        for (std::size_t i = 0; i < known.size(); ++i) {
            changes[i].Held = changes[i].Held || known[i].AccountId == id;
        }
    }
    const LabelChange* const unclear = FindUnclearChange(changes);
    return unclear == nullptr
               ? TrackerError::Ok()
               : NotSent(TrackerErrorInvalidRequest(TrackerLabelsPure::UnclearLabelError(unclear->Name)));
}

TrackerError PlaneClient::ResolveNamesInPlace(const TrackerConfig& cfg, const IssueTarget& target,
                                              nlohmann::json& wire) {
    const std::string& projectId = target.ProjectId;
    bool foreignLists = false;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        foreignLists = !listsProject_.Id.empty() && listsProject_.Id != projectId;
    }
    for (const char* key : {"state", "labels", "assignees"}) {
        const auto field = wire.find(key);
        if (field == wire.end() || !(field->is_string() || field->is_array())) {
            continue;
        }
        const bool people = std::string(key) == "assignees";
        std::vector<std::string> values;
        if (!ReadIdsOrNames(*field, values)) {
            return NotSent(TrackerErrorInvalidRequest(std::string("The Plane ") + key + " are not ids or names."));
        }
        const bool any = !std::all_of(values.begin(), values.end(), [](const std::string& v) { return v.empty(); });
        const bool named = std::any_of(values.begin(), values.end(), [](const std::string& value) {
            return !value.empty() && !smatchet::plane::LooksLikePlaneUuid(value);
        });
        const OptionOrigin origin = people ? OptionOrigin::ThisProject : OriginOfOptions(values, projectId);
        const bool unproven = people ? any && foreignLists : origin != OptionOrigin::ThisProject;
        // An id is checked too unless it is known to be this project's: it may have been picked in another one, and a
        // server that drops the labels it does not know would clear the rest.
        if (!named && !unproven) {
            continue;
        }
        const Result<std::vector<smatchet::plane::UserDisplayLookup>, TrackerError> known =
            FetchProjectOptions(cfg, projectId, key);
        if (!known) {
            if (!named && origin != OptionOrigin::OtherProject && !known.error().KeepsCachedData()) {
                continue; // a list this account may not read: Plane decides
            }
            return NotSent(known.error());
        }
        const bool state = field->is_string();
        const char* const noun = state ? "state" : (people ? smatchet::plane::kPlaneMemberNoun : "label");
        // People are not looked up by name: their ids are the same in every project, and two can have one name.
        TrackerError lookup = people ? TrackerError::Ok() : ResolveOtherProjectIds(known.value(), noun, values);
        if (lookup.IsOk() && !people && !state) {
            lookup = RejoinLabels(known.value(), values);
        }
        if (!lookup.IsOk()) {
            return lookup;
        }
        const Result<std::vector<std::string>> ids = smatchet::plane::ResolvePlaneIds(values, known.value(), noun);
        if (!ids) {
            return NotSent(TrackerErrorInvalidRequest(ids.error()));
        }
        const auto isKnown = [&known](const std::string& id) {
            return std::any_of(
                known.value().begin(), known.value().end(),
                [&id](const smatchet::plane::UserDisplayLookup& entry) { return entry.AccountId == id; });
        };
        if (!std::all_of(ids.value().begin(), ids.value().end(), isKnown)) {
            return NotSent(TrackerErrorInvalidRequest(std::string("A chosen ") + noun +
                                                      " does not belong to this issue's Plane project."));
        }
        if (!state) {
            if (!people) {
                TrackerError unclear = CheckLabelChange(cfg, target, known.value(), ids.value());
                if (!unclear.IsOk()) {
                    return unclear;
                }
            }
            *field = ids.value();
        } else if (ids.value().size() == 1) {
            *field = ids.value().front();
        } else {
            return NotSent(TrackerErrorInvalidRequest("A Plane issue has exactly one state."));
        }
    }
    return TrackerError::Ok();
}

std::function<bool()> PlaneClient::CancelCheck() const {
    const std::shared_ptr<std::atomic<bool>> token = mutationCancel_;
    if (!token) {
        return nullptr;
    }
    return [token]() { return token->load(); };
}

TrackerError PlaneClient::SendAudited(const TrackerConfig& cfg, const Result<IssueWrite, TrackerError>& prepared,
                                      const char* action, const char* operation, const std::string& issueKey,
                                      const nlohmann::json& auditData, const nlohmann::json& resultData) {
    if (!prepared && prepared.error().WaitsForSetup) {
        return prepared.error(); // nothing was sent, and a waiting row would add two entries on every pass
    }
    const std::string auditOp = BackendAuditTrail::MakeOperationId(operation);
    BackendAuditTrail::AppendBegin(action, "plane_client", issueKey, auditOp, auditData);
    const TrackerError error = prepared ? SendIssueWrite(cfg, prepared.value()) : prepared.error();
    BackendAuditTrail::AppendResult(action, "plane_client", issueKey, auditOp, error.IsOk(), error.Detail, resultData);
    return error;
}

TrackerError PlaneClient::SendIssueWrite(const TrackerConfig& cfg, const IssueWrite& write) {
    // §B2 decision (2026-07-05): this stays a SINGLE HTTP attempt — do NOT wrap in
    // TrackerHttpRequestWithRetry. The offline-queue replay loop (OfflineQueueService::ReplayOneFieldEdit) already
    // retries transient failures on its own tick with attempt bookkeeping; adding per-call retry here would stack two
    // retry loops and block the replay worker for the internal backoff. Direct (online) callers accept a single
    // attempt and surface a retryable TrackerError to the user.
    const auto send = write.Post ? TrackerPostLogged : TrackerPatchLogged;
    const cpr::Response response =
        send("PlaneClient", write.Url, ToHeader(BuildPlaneHeaders(cfg)), write.Body.dump(), CancelCheck());
    LogTrackerHttpResult("PlaneClient", write.Post ? "POST" : "PATCH", write.Url, response);
    const bool accepted = response.status_code == 200 || response.status_code == (write.Post ? 201 : 204);
    return accepted ? TrackerError::Ok() : ClassifyRejectedTrackerResponse(response, DescribeRejectedWrite(response));
}

Result<PlaneClient::IssueWrite, TrackerError>
PlaneClient::PrepareIssueUpdate(const TrackerConfig& cfg, const std::string& issueId, const nlohmann::json& fields) {
    using WriteResult = Result<IssueWrite, TrackerError>;
    nlohmann::json wire = smatchet::plane::ToPlaneWireFields(fields);
    const auto cycle = wire.find("cycle");
    if (cycle != wire.end()) {
        if (cycle->is_null()) {
            return WriteResult::Err(TrackerErrorInvalidRequest(kCycleRemovalUnsupported));
        }
        if (wire.size() != 1 || !cycle->is_string()) {
            return WriteResult::Err(
                TrackerErrorInvalidRequest("A Plane cycle is set on its own, not together with other fields."));
        }
        return PrepareIssueToCycle(cfg, issueId, cycle->get<std::string>());
    }
    // The lookups run without the cache lock, so UI-thread display-name lookups never wait on them.
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueId);
    if (!target) {
        return WriteResult::Err(target.error());
    }
    TrackerError error = ResolveParentInPlace(cfg, wire);
    if (error.IsOk()) {
        error = ResolveNamesInPlace(cfg, target.value(), wire);
    }
    if (!error.IsOk()) {
        return WriteResult::Err(std::move(error));
    }
    IssueWrite write;
    write.Url = WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId);
    write.Body = std::move(wire);
    return WriteResult::Ok(std::move(write));
}

TrackerError PlaneClient::UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) {
    const TrackerConfig cfg = ConfigManager::Load();
    return SendAudited(cfg, PrepareIssueUpdate(cfg, issueId, fields), "issue_update_fields", "issue-update", issueId,
                       AuditDiff(fields), nlohmann::json::object());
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

Result<std::vector<TrackerFieldChange>, TrackerError>
PlaneClient::FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                    const CancelCallback& shouldCancel) {
    using ChangesResult = Result<std::vector<TrackerFieldChange>, TrackerError>;
    std::vector<smatchet::plane::UserDisplayLookup> users;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        users.reserve(cachedUsers_.size());
        for (const TrackerUser& user : cachedUsers_) {
            users.push_back(smatchet::plane::UserDisplayLookup{user.AccountId, user.DisplayName});
        }
    }
    const cpr::Header headers = ToHeader(BuildPlaneHeaders(cfg));
    const cpr::Parameters params{{"per_page", std::to_string(smatchet::plane::kMaxPlaneHistoryEntries)},
                                 {"order_by", "-created_at"}};
    std::vector<TrackerFieldChange> changes;
    const std::size_t count = (std::min)(issueKeys.size(), smatchet::plane::kMaxPlaneHistoryIssues);
    for (std::size_t i = 0; i < count; ++i) {
        if (shouldCancel && shouldCancel()) {
            return ChangesResult::Err(TrackerErrorCancelled());
        }
        const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKeys[i], shouldCancel);
        const auto answer =
            target ? TrackerGetJson("PlaneClient",
                                    WorkItemUrl(cfg, target.value().ProjectId, target.value().IssueId) + "activities/",
                                    headers, "issue history", params, shouldCancel)
                   : Result<nlohmann::json, TrackerError>::Err(target.error());
        if (!answer) {
            const TrackerErrorKind kind = answer.error().Kind;
            if (kind == TrackerErrorKind::NotFound || kind == TrackerErrorKind::InvalidRequest) {
                continue; // about this issue alone, so the others keep their history; the caller compares its row
            }
            return ChangesResult::Err(shouldCancel && shouldCancel() ? TrackerErrorCancelled() : answer.error());
        }
        const auto results = answer.value().find("results");
        if (results == answer.value().end() || !results->is_array()) {
            return ChangesResult::Err(TrackerErrorParse("Plane's issue history had no results array."));
        }
        for (TrackerFieldChange& change :
             smatchet::plane::FieldChangesFromPlaneActivities(*results, issueKeys[i], users)) {
            changes.push_back(std::move(change));
        }
    }
    return ChangesResult::Ok(std::move(changes));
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
    for (const smatchet::plane::UserDisplayLookup& label : known) {
        names.push_back(label.DisplayName);
    }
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
        RememberOptionNames(field, {first});
    } else if (field.Id == "assignee") {
        const Result<std::vector<std::string>> people = ResolveMemberIds(&field, values);
        if (!people) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(people.error()));
        }
        payload["assignee"] = JoinStrings(people.value(), ", "); // ToPlaneWireFields sends it as the `assignees` list
    } else if (field.Id == "labels") {
        const Result<std::vector<std::string>> labels = ResolveLabelIds(&field, values);
        if (!labels && HasRowsOfOtherProject()) {
            // The cell sends all labels of its issue, also those that are not in the list on screen. The sending call
            // looks the names up in the issue's project, and puts one with a comma together there.
            payload["labels"] = values;
            return PayloadResult::Ok(std::move(payload));
        }
        if (!labels) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(labels.error()));
        }
        payload["labels"] = labels.value();
        RememberOptionNames(field, labels.value());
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
    const TrackerConfig cfg = ConfigManager::Load();
    ProjectRef project;
    const Result<IssueWrite, TrackerError> prepared = PrepareIssueCreate(cfg, fields, project);
    if (!prepared && prepared.error().WaitsForSetup) {
        return Result<std::string, TrackerError>::Err(prepared.error()); // the queue asks again on every pass
    }
    const std::string auditOp = BackendAuditTrail::MakeOperationId("issue-create");
    BackendAuditTrail::AppendBegin("issue_create", "plane_client", std::string(), auditOp, AuditDiff(fields));
    const Result<std::string, TrackerError> created = prepared
                                                          ? SendIssueCreate(cfg, project, prepared.value())
                                                          : Result<std::string, TrackerError>::Err(prepared.error());
    BackendAuditTrail::AppendResult("issue_create", "plane_client", created ? created.value() : std::string(), auditOp,
                                    created.has_value(), created ? std::string() : created.error().Detail);
    return created;
}

Result<PlaneClient::IssueWrite, TrackerError>
PlaneClient::PrepareIssueCreate(const TrackerConfig& cfg, const nlohmann::json& fields, ProjectRef& outProject) {
    using WriteResult = Result<IssueWrite, TrackerError>;
    nlohmann::json wire = smatchet::plane::ToPlaneWireFields(fields);
    // BuildCreatePayload names the draft's own project; the view may show another one by now (#2928).
    std::string projectKey;
    const auto projectField = wire.find(kCreateProjectField);
    if (projectField != wire.end()) {
        projectKey = projectField->is_string() ? projectField->get<std::string>() : std::string();
        wire.erase(projectField);
    }
    // The lookups run without the cache lock, so UI-thread display-name lookups never wait on them (#2931).
    const Result<ProjectRef, TrackerError> project = ResolveProject(cfg, projectKey);
    if (!project) {
        return WriteResult::Err(project.error());
    }
    TrackerError error = ResolveParentInPlace(cfg, wire);
    if (error.IsOk()) {
        error = ResolveNamesInPlace(cfg, IssueTarget{project.value().Id, std::string()}, wire);
    }
    if (!error.IsOk()) {
        return WriteResult::Err(std::move(error));
    }
    outProject = project.value();
    IssueWrite write;
    write.Post = true;
    write.Url = ProjectUrl(cfg, outProject.Id) + "/work-items/";
    write.Body = std::move(wire);
    return WriteResult::Ok(std::move(write));
}

Result<std::string, TrackerError> PlaneClient::SendIssueCreate(const TrackerConfig& cfg, const ProjectRef& project,
                                                               const IssueWrite& write) {
    using CreateResult = Result<std::string, TrackerError>;
    const std::string& url = write.Url;
    // §B2 decision (2026-07-05): SINGLE HTTP attempt — do NOT add retry. CreateIssue is a
    // non-idempotent POST: a retry after the server already committed the create (5xx / timeout
    // after receipt) would duplicate the issue. Durability/retry for queued creates is owned by
    // OfflineQueueService::ReplayOneCreate (which de-dups via the pending-create latch), not here.
    auto response =
        TrackerPostLogged("PlaneClient", url, ToHeader(BuildPlaneHeaders(cfg)), write.Body.dump(), CancelCheck());
    LogTrackerHttpResult("PlaneClient", "POST", url, response);

    if (response.status_code != 200 && response.status_code != 201) {
        return CreateResult::Err(ClassifyRejectedTrackerResponse(response, DescribeRejectedWrite(response)));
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
                smatchet::plane::PlaneVisualIssueKey(project.Identifier, JsonFieldToString(j, "sequence_id"), uuid);

            if (!uuid.empty() && !visualKey.empty()) {
                std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
                keyToId_[visualKey] = IssueTarget{project.Id, uuid};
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
    const TrackerConfig cfg = ConfigManager::Load();
    const nlohmann::json auditData{{"sprint_id", sprintId}};
    return SendAudited(cfg, PrepareIssueToCycle(cfg, issueKey, sprintId), "issue_add_to_sprint", "sprint", issueKey,
                       auditData, auditData);
}

Result<PlaneClient::IssueWrite, TrackerError>
PlaneClient::PrepareIssueToCycle(const TrackerConfig& cfg, const std::string& issueKey, const std::string& cycleId) {
    using WriteResult = Result<IssueWrite, TrackerError>;
    if (cycleId.empty()) {
        return WriteResult::Err(TrackerErrorInvalidRequest("No Plane cycle was named."));
    }
    const Result<IssueTarget, TrackerError> target = ResolveIssueTarget(cfg, issueKey);
    if (!target) {
        return WriteResult::Err(target.error());
    }
    // The work item has no writable cycle field: a cycle takes issues through its own route, and Plane moves an
    // issue that is in another cycle. Adding the same issue twice changes nothing, so a replay is safe.
    IssueWrite write;
    write.Post = true;
    write.Url = ProjectUrl(cfg, target.value().ProjectId) + "/cycles/" + UrlEncode(cycleId) + "/cycle-issues/";
    write.Body["issues"] = nlohmann::json::array({target.value().IssueId});
    return WriteResult::Ok(std::move(write));
}

TrackerError PlaneClient::AddDraftFields(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                         nlohmann::json& payload) {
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
        if (const TrackerField* const field = FindField(catalog, "status")) {
            RememberOptionNames(*field, {*state}); // it can be one of the view's project, for a draft of another
        }
    }
    if (smatchet::plane::LooksLikePlaneUuid(draft.IssueTypeId)) {
        payload["type_id"] = draft.IssueTypeId;
    } else if (!draft.IssueTypeId.empty() || !draft.IssueTypeName.empty()) {
        // Plane takes a type by id only, and many projects have no types: the project's default applies.
        LOG_INFO("PlaneClient: issue type '%s' has no Plane id; the project's default type is used",
                 draft.IssueTypeName.empty() ? draft.IssueTypeId.c_str() : draft.IssueTypeName.c_str());
    }
    if (!draft.ParentKey.empty()) {
        // The sending call turns the key into the id.
        payload["parent"] = ParentHierarchyPure::ParentKeyFromFieldValue(draft.ParentKey);
    }
    const std::string* const assignee = DraftValue(draft, "assignee");
    const std::string* const names = DraftValue(draft, "labels");
    if (!draft.ProjectKey.empty() && !ListsAreOf(draft.ProjectKey)) {
        // The loaded people and labels are another project's: the sending call looks the names up in the draft's.
        if (assignee != nullptr) {
            payload["assignee"] = nlohmann::json::array({*assignee});
        }
        if (names != nullptr) {
            payload["labels"] = nlohmann::json::array({*names});
        }
        return TrackerError::Ok();
    }
    if (assignee != nullptr) {
        const Result<std::vector<std::string>> people = ResolveMemberIds(FindField(catalog, "assignee"), {*assignee});
        if (!people) {
            return TrackerErrorInvalidRequest(people.error());
        }
        payload["assignee"] = JoinStrings(people.value(), ", ");
    }
    if (names != nullptr) {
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
    if (!draft.ProjectKey.empty()) {
        payload[kCreateProjectField] = draft.ProjectKey;
    }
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

    std::vector<smatchet::plane::UserDisplayLookup> people;
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        people = KnownEntries(cachedUsers_, nullptr, [](const TrackerUser& u) {
            return smatchet::plane::UserDisplayLookup{u.AccountId, u.DisplayName};
        });
    }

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
            return CommentsResult::Err(ClassifyRejectedTrackerResponse(resp, msg));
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
        std::vector<TrackerIssueComment> pageComments = smatchet::plane::MapPlaneIssueComments(nodes, people);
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
    // cfg-carrying mutation: the credentials come from the live cfg. The caller queues a retryable failure
    // (PendingActionQueueService).
    const bool configured = !cfg.PlaneUrl.empty() && !cfg.PlaneApiKey.empty() && !cfg.PlaneWorkspaceSlug.empty();
    const Result<IssueTarget, TrackerError> target =
        configured ? ResolveIssueTarget(cfg, issueKey)
                   : Result<IssueTarget, TrackerError>::Err(
                         TrackerErrorAuth("Missing Plane URL, API key, or workspace slug."));
    if (!target && target.error().WaitsForSetup) {
        return target.error(); // as in SendAudited: nothing was sent, and the queue asks again on every pass
    }
    return smatchet::tracker::PostCommentAudited("plane_client", issueKey, plainText, [&]() {
        return target ? SendIssueComment(cfg, target.value(), issueKey, plainText) : target.error();
    });
}

TrackerError PlaneClient::SendIssueComment(const TrackerConfig& cfg, const IssueTarget& target,
                                           const std::string& issueKey, const std::string& plainText) {
    const cpr::Header headers = ToHeader(BuildPlaneHeaders(cfg));
    const std::string commentsUrl = WorkItemUrl(cfg, target.ProjectId, target.IssueId) + "comments/";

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
