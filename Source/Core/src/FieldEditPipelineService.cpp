#include "FieldEditPipelineService.h"

#include "TrackerFieldPayloadPure.h"

#include "EditMetaCacheService.h"         // editMeta_ ref: Ensure/CanEdit/Refresh editmeta checks
#include "IssueTransitionsCacheService.h" // transitions_ ref: invalidate after status edits
#include "IFieldEditDeps.h"
#include "ITrackerBackend.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h" // CacheBackendKeyKind (CaptureTicketSnapshots)
#include "ConfigManager.h"
#include "FieldEditAuditSource.h"
#include "FieldRereadViewPure.h"
#include "GitHubClientHelpers.h" // ParseGitHubCommitKey

#include "Logger.h"
#include "OfflineFirstPure.h" // RouteWrite (CommitOrQueue)
#include "SmatchetLocalization.h"
#include "StringUtil.h" // TruncateForLog, ToLowerAsciiCopy, TrimCopy
#include "TrackerFieldSchema.h"
#include "TrackerError.h" // TrackerErrorKind::Cancelled (ClassifyMutationFailure)
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TrackerFieldValueUtils.h"
#include "TrackerLabelsPure.h"
#include "UnappliedFieldEdits.h" // PutFieldEditValues

namespace {

bool IsEditableTimetrackingEstimateFieldId(const std::string& fieldId) {
    return TrackerFieldValueUtils::IsEditableTimetrackingEstimateFieldId(fieldId);
}

bool IsNonEditableTimetrackingFieldId(const std::string& fieldId) {
    return TrackerFieldValueUtils::IsNonEditableTimetrackingFieldId(fieldId);
}

bool ErrorTextContainsHttpStatus(const std::string& errorText, int statusCode) {
    if (statusCode < 100 || statusCode > 599) {
        return false;
    }
    const std::string needle = "HTTP " + std::to_string(statusCode);
    return errorText.find(needle) != std::string::npos;
}

// The sprint an edit names: an option id or name, or a bare numeric id.
Result<std::string> ResolveEditedSprintId(const TrackerField& field, const std::vector<std::string>& values) {
    if (values.empty()) {
        return Result<std::string>::Err("Clearing sprint is not supported by this action.");
    }
    std::string sprintId = TrackerFieldPayloadPure::ResolveSprintIdForAgile(field, values.front());
    if (sprintId.empty()) {
        return Result<std::string>::Err("Unknown sprint: " + values.front());
    }
    return Result<std::string>::Ok(std::move(sprintId));
}

// A sprint's display label: its option name, else the id.
std::string SprintDisplayValue(const TrackerField& field, const std::string& sprintId) {
    const TrackerFieldOption* option = TrackerFieldPayloadPure::FindOptionById(field.AllowedValueOptions, sprintId);
    return option != nullptr ? option->Value : sprintId;
}

// Both estimates are sent together, so both displays change together. One the row does not hold stays out of it: a
// blank would read as "none", and no refresh of that view would ever correct a value.
void PutEstimateDisplays(const FieldEditCommitRequest& req,
                         const TrackerFieldPayloadPure::TimetrackingEstimateEdit& edit,
                         std::unordered_map<std::string, std::string>& displays) {
    displays["timeoriginalestimate"] = edit.OriginalEstimate;
    displays["timeestimate"] = edit.RemainingEstimate;
    if (!req.OtherEstimateKnown) {
        displays.erase(TrackerFieldPayloadPure::OtherEstimateFieldId(req.Field.Id));
    }
}

Result<TrackerFieldPayloadPure::TimetrackingEstimateEdit> BuildEstimateEdit(const FieldEditCommitRequest& req,
                                                                            const std::vector<std::string>& values) {
    return TrackerFieldPayloadPure::BuildTimetrackingEstimateEdit(
        req.Field.Id, values.empty() ? std::string() : values.front(), req.OriginalEstimateSnapshot,
        req.RemainingEstimateSnapshot);
}

// The document a built payload writes to `fieldId`, in the form the issue mappers cache it: a Jira ADF object as
// its JSON text, Plane's `<field>_html` as the HTML. Any other payload writes no document.
void PutRichValueFromPayload(const std::string& fieldId, const nlohmann::json& fieldsPayload,
                             std::unordered_map<std::string, std::string>& richValues) {
    if (!fieldsPayload.is_object()) {
        return;
    }
    const auto valueIt = fieldsPayload.find(fieldId);
    if (valueIt != fieldsPayload.end() && valueIt->is_object()) {
        const auto typeIt = valueIt->find("type");
        if (typeIt != valueIt->end() && typeIt->is_string() && typeIt->get_ref<const std::string&>() == "doc") {
            // Typed text can hold invalid UTF-8; a strict dump would throw on it.
            richValues[fieldId] = valueIt->dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        }
        return;
    }
    const auto htmlIt = fieldsPayload.find(fieldId + "_html");
    if (htmlIt != fieldsPayload.end() && htmlIt->is_string() && !htmlIt->get_ref<const std::string&>().empty()) {
        richValues[fieldId] = htmlIt->get<std::string>();
    }
}

// Flattens a failed mutation's kind into `out`: retryable (transport / 5xx / rate limit) or cancelled by the shutdown
// token before a request or its retry was sent (raised while a quit joins the workers). CommitOrQueue queues both; a
// rejection is reported.
void ClassifyMutationFailure(const TrackerError& err, FieldEditResult& out) {
    out.ErrorTransient = err.IsRetryable();
    out.ErrorWaits = err.WaitsForSetup;
    out.ErrorCancelled = err.Kind == TrackerErrorKind::Cancelled;
    out.ErrorAuth = err.Kind == TrackerErrorKind::Auth;
    out.ErrorNotSent = err.RequestNotSent;
}

// Fills in the estimate `req` leaves alone from the tracker. False with the reason in `out` when it could not be read:
// the edit must not go out alone then, since Jira can overwrite the other estimate (JRACLOUD-94324). A retryable
// failure lets the caller queue the edit, and the replay reads the issue itself.
bool ReadOtherEstimate(ITrackerBackend& backend, FieldEditCommitRequest& req, FieldEditResult& out) {
    const Result<std::vector<CachedTicket>, TrackerError> fetched =
        backend.Reader().FetchIssuesForKeys(ConfigManager::Load(), {req.IssueId}, ViewsForFieldReread(req.Field.Id));
    if (!fetched) {
        out.Error =
            "Not saved: the current estimates of " + req.IssueId + " could not be read. " + fetched.error().Detail;
        ClassifyMutationFailure(fetched.error(), out);
        return false;
    }
    if (fetched.value().empty()) {
        out.Error = "Not saved: " + req.IssueId + " was not found, so its current estimates are unknown.";
        return false;
    }
    // One issue was asked for. Jira answers with its own spelling of the key, or the new key of a moved issue.
    const CachedTicket& row = fetched.value().front();
    req.OriginalEstimateSnapshot = row.GetFieldValue("timeoriginalestimate");
    req.RemainingEstimateSnapshot = row.GetFieldValue("timeestimate");
    req.OtherEstimateKnown = true;
    return true;
}

// Some values lose part of their meaning on the way to the payload: a pasted parent link is cut to its issue key, which
// another site can use too, and labels travel as comma-joined text, which cuts a label with a comma in its name.
// Refuses the edits that would then write something else than the user meant.
bool ValueMeansTheSameOnSite(const FieldEditCommitRequest& req, const std::string& backendKey, std::string& outError) {
    if (req.Field.Id == "parent") {
        const std::vector<std::string> parents = TrackerFieldPayloadPure::NonEmptyValues(req.Values);
        const std::string link = parents.empty() ? std::string() : TrimCopy(parents.front());
        if (TrackerParseExplain::LooksLikeUrl(link) && smatchet::cache_keys::LinkIsOnAnotherSite(link, backendKey)) {
            outError = "This link is on another site or workspace, so it cannot be the parent here. Paste an issue of "
                       "this one.";
            return false;
        }
    }
    // GitHub's own write reads the issue's labels first and decides this with them.
    if (req.Field.Id == "labels" && req.HasOriginalValue &&
        smatchet::cache_keys::CacheBackendKeyKind(backendKey) != "GitHub") {
        std::vector<std::string> known;
        known.reserve(req.Field.AllowedValueOptions.size());
        for (const TrackerFieldOption& option : req.Field.AllowedValueOptions) {
            known.push_back(option.Value);
        }
        std::string label;
        if (TrackerLabelsPure::EditCutsKnownLabel(known, TrackerLabelsPure::ParseCsv(req.OriginalValue), req.Values,
                                                  label)) {
            outError = TrackerLabelsPure::UnclearLabelError(label);
            return false;
        }
    }
    return true;
}

// True when writing `field` replaces a whole list of assignees (Jira's holds one person).
bool HoldsSeveralAssignees(const TrackerField& field, ITrackerBackend* backend) {
    const ITrackerIssueMutations* const mutations = backend ? backend->Mutations() : nullptr;
    return field.Id == "assignee" && mutations && mutations->ReplacesAllAssignees();
}

// The names in a joined display value, sorted for a comparison that ignores their order.
std::vector<std::string> SortedNames(const std::string& joined) {
    std::vector<std::string> names = SplitAndTrim(joined);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

// The assignees `stored` (a row's or a base's text) names, sorted. A row just created from a draft can still hold ids.
std::vector<std::string> ShownAssignees(const TrackerField& field, const ITrackerBackend& backend,
                                        const std::string& stored) {
    return SortedNames(backend.Reader().ResolveDisplayValue(field.Id, &field, stored));
}

// `req` with the people already assigned put before the one it adds. The client accepts names and ids in one list.
FieldEditCommitRequest KeepingAssignees(FieldEditCommitRequest req) {
    std::vector<std::string> everyone = SplitAndTrim(req.OriginalValue);
    for (std::string& added : req.Values) {
        if (std::find(everyone.begin(), everyone.end(), added) == everyone.end()) {
            everyone.push_back(std::move(added));
        }
    }
    req.Values = std::move(everyone);
    return req;
}

// Two people with one name cannot be told apart in a row, so an edit could swap one for the other. Returns false with
// the reason in `outError` when `names`, the issue's assignees, hold such a name. The reason names nobody: it is kept
// in the audit trail, which bug reports copy.
bool AssigneeNamesAreDistinct(const std::string& issueId, const TrackerField& field,
                              const std::vector<std::string>& names, std::string& outError) {
    for (const std::string& name : names) {
        const std::string* firstId = nullptr;
        for (const TrackerFieldOption& option : field.AllowedValueOptions) {
            if (option.Value != name || (firstId != nullptr && *firstId == option.Id)) {
                continue;
            }
            if (firstId != nullptr) {
                outError = "Not saved: an assignee of " + issueId +
                           " shares a name with someone else. Change its assignees on the tracker's own page.";
                return false;
            }
            firstId = &option.Id;
        }
    }
    return true;
}

// An assignee field that holds several people is written as a whole, so an edit made from an outdated row would
// remove someone the user never saw. Re-reads the issue and returns true when the edit may go out: the assignees
// are still the ones it started from, already the ones it asks for, or all kept by it. An edit with no starting value
// (the issue is not loaded) may only add people. On false `out` says why; a retryable read failure lets the caller
// queue the edit, and the replay compares again (QueuePreparedEdit refuses one it could not compare).
bool AssigneesAllowEdit(const FieldEditCommitRequest& req, ITrackerBackend& backend, const std::string& newDisplay,
                        FieldEditResult& out) {
    if (!HoldsSeveralAssignees(req.Field, &backend)) {
        return true;
    }
    const TrackerConfig cfg = ConfigManager::Load();
    const Result<std::vector<CachedTicket>, TrackerError> fetched =
        backend.Reader().FetchIssuesForKeys(cfg, {req.IssueId}, ConfigManager::LoadViewsOrBootstrap(cfg));
    if (!fetched) {
        out.Error = "Not saved: the current assignees could not be read. " + fetched.error().Detail;
        ClassifyMutationFailure(fetched.error(), out);
        return false;
    }
    const std::vector<CachedTicket>& rows = fetched.value();
    const auto row =
        std::find_if(rows.begin(), rows.end(), [&req](const CachedTicket& t) { return t.id == req.IssueId; });
    if (row == rows.end()) {
        out.Error = "Not saved: " + req.IssueId + " was not found, so its current assignees are unknown.";
        return false;
    }
    const std::string current = row->GetFieldValue(req.Field.Id);
    const std::vector<std::string> now = SortedNames(current);
    const std::vector<std::string> wanted = SortedNames(newDisplay);
    const std::vector<std::string> base = ShownAssignees(req.Field, backend, req.OriginalValue);
    if (!AssigneeNamesAreDistinct(req.IssueId, req.Field, now, out.Error)) {
        return false;
    }
    const auto contains = [](const std::vector<std::string>& all, const std::vector<std::string>& some) {
        return std::includes(all.begin(), all.end(), some.begin(), some.end());
    };
    // `contains` twice: people were only added since, and the edit keeps them all. A second tick made while the
    // first was still being sent looks like this.
    const bool allowed =
        now == wanted ||
        (req.HasOriginalValue ? now == base || (contains(now, base) && contains(wanted, now)) : contains(wanted, now));
    if (!allowed) {
        out.Error = "Not saved: the assignees of " + req.IssueId +
                    " changed since this row was read. Refresh the issue and edit it again.";
        LOG_WARN("FieldEditPipelineService: assignee edit of issue=%s refused; the assignees changed since it was read",
                 req.IssueId.c_str());
    }
    return allowed;
}

} // namespace

const char* const kFieldEditThrewMessage =
    "Saving this edit failed unexpectedly. If the cell still shows the old value, edit it again.";

FieldEditPipelineService::FieldEditPipelineService(IFieldEditDeps& deps, EditMetaCacheService& editMeta,
                                                   IssueTransitionsCacheService& transitions)
    : deps_(deps), editMeta_(editMeta), transitions_(transitions) {}

bool FieldEditPipelineService::FieldEditSupportsOfflineQueue(const TrackerField& field) {
    // Sprint and estimate edits queue in their own payload shapes (TrackerFieldPayloadPure); the
    // derived, worklog-backed time fields cannot be edited at all.
    if (TrackerFieldPayloadPure::IsSprintField(field) || IsEditableTimetrackingEstimateFieldId(field.Id)) {
        return true;
    }
    if (IsNonEditableTimetrackingFieldId(field.Id)) {
        return false;
    }
    switch (field.Family) {
    case TrackerFieldFamily::Text:
    case TrackerFieldFamily::Number:
    case TrackerFieldFamily::Date:
    case TrackerFieldFamily::DateTime:
    case TrackerFieldFamily::Labels:
    case TrackerFieldFamily::SelectSingle:
    case TrackerFieldFamily::SelectMulti:
    case TrackerFieldFamily::UserSingle:
    case TrackerFieldFamily::UserMulti:
    case TrackerFieldFamily::Status:
    case TrackerFieldFamily::CascadingSelect:
        return true;
    default:
        return false;
    }
}

void FieldEditPipelineService::CaptureTicketSnapshots(const CachedTicket& ticket, bool captureBase,
                                                      FieldEditCommitRequest& req) {
    req.OriginalEstimateSnapshot = ticket.GetFieldValue("timeoriginalestimate");
    req.RemainingEstimateSnapshot = ticket.GetFieldValue("timeestimate");
    const char* const otherEstimate = TrackerFieldPayloadPure::OtherEstimateFieldId(req.Field.Id);
    req.OtherEstimateKnown = otherEstimate != nullptr && ticket.fieldValues.count(otherEstimate) != 0;
    req.IssueTypeKeySnapshot = ToLowerAsciiCopy(TrimCopy(ticket.GetFieldValue("issuetype")));
    if (!captureBase) {
        return;
    }
    std::string rich = ticket.GetFieldRichValue(req.Field.Id);
    if (!rich.empty()) {
        req.OriginalRichValue = std::move(rich);
        req.OriginalValue.clear();
        req.HasOriginalValue = false;
        return;
    }
    req.OriginalRichValue.clear();
    req.OriginalValue = ticket.GetFieldValue(req.Field.Id);
    // A captured base, even when blank (ADR-0016). A Jira row holds every field its view asked for, so a missing one is
    // unknown, not blank: taken for blank, the replay would ask about a value nobody changed. Other trackers can leave
    // a blank field out.
    req.HasOriginalValue = ticket.fieldValues.count(req.Field.Id) != 0 ||
                           smatchet::cache_keys::CacheBackendKeyKind(req.Target.BackendKey) != "Jira";
}

void FieldEditPipelineService::RefreshSnapshots(const CachedTicket& ticket, const std::string& fieldId,
                                                FieldEditRowRequest& row) {
    FieldEditCommitRequest now;
    now.Field.Id = fieldId; // says which estimate is the other one
    CaptureTicketSnapshots(ticket, false, now);
    row.OriginalEstimateSnapshot = std::move(now.OriginalEstimateSnapshot);
    row.RemainingEstimateSnapshot = std::move(now.RemainingEstimateSnapshot);
    row.OtherEstimateKnown = now.OtherEstimateKnown;
    row.IssueTypeKeySnapshot = std::move(now.IssueTypeKeySnapshot);
}

PendingActionTarget FieldEditPipelineService::BindTarget(const PendingActionTarget& target) const {
    if (!target.PaneId.empty()) {
        return target;
    }
    PendingActionTarget focused = deps_.LatchFocusedPaneTarget();
    focused.Connectivity = target.Connectivity;
    return focused;
}

bool FieldEditPipelineService::TryBuildFieldEditPayloadForNetwork(
    const FieldEditCommitRequest& req, const PendingActionTarget& target, nlohmann::json& outFieldsPayload,
    std::unordered_map<std::string, std::string>& outDisplayValues, std::string& outError) {
    const std::shared_ptr<ITrackerBackend>& backend = target.Backend;
    const std::string& issueId = req.IssueId;
    const TrackerField& field = req.Field;
    outError.clear();
    outDisplayValues.clear();
    outFieldsPayload = nlohmann::json::object();
    if (issueId.empty()) {
        outError = "Issue id is empty.";
        return false;
    }
    if (!backend) {
        outError = "Tracker backend is not initialized.";
        return false;
    }
    // GitHub's commit rows are history. Edit metadata says so, but it may not be loaded, and it never holds back a
    // status edit; the key alone tells, and no other tracker's key has this form.
    smatchet::github::ParsedCommitKey commit;
    if (smatchet::github::ParseGitHubCommitKey(issueId, commit)) {
        outError = "This row cannot be edited.";
        return false;
    }
    if (TrackerFieldPayloadPure::IsSprintField(field) || IsNonEditableTimetrackingFieldId(field.Id) ||
        IsEditableTimetrackingEstimateFieldId(field.Id)) {
        outError = "Field type not supported for this edit path.";
        return false;
    }

    // No editmeta fetch here: the network path loads it first, while a queued edit never waits on the
    // network (Pillar 6), so this check uses whatever is loaded and is optimistic otherwise.
    if (!editMeta_.CanEditFieldForIssueWithType(target.BackendKey, issueId, field.Id, &field,
                                                req.IssueTypeKeySnapshot)) {
        outError = "Field cannot be edited for this issue (Jira edit metadata).";
        return false;
    }

    if (!ValueMeansTheSameOnSite(req, target.BackendKey, outError)) {
        return false;
    }

    nlohmann::json valuePayload;
    bool built = false;
    if (backend->Mutations()) {
        auto payloadResult = backend->Mutations()->BuildFieldPayload(field, req.Values);
        if (payloadResult) {
            valuePayload = std::move(payloadResult.value());
            built = true;
        } else {
            outError = payloadResult.error().Detail;
        }
    }
    if (!built) {
        // Not the message, which can quote what the user typed: the caller shows it.
        LOG_WARN("FieldEditPipelineService::TryBuildFieldEditPayloadForNetwork build failed issue=%s field=%s",
                 issueId.c_str(), field.Id.c_str());
        return false;
    }

    outFieldsPayload = std::move(valuePayload);

    std::string displayValue;
    const std::vector<std::string> values = TrackerFieldPayloadPure::NonEmptyValues(req.Values);
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            displayValue += ", ";
        }
        displayValue += backend->Reader().ResolveDisplayValue(field.Id, &field, values[i]);
    }
    if (HoldsSeveralAssignees(field, backend.get())) {
        // Rows from the tracker hold the names sorted, and the change monitor compares the text as it is.
        displayValue = JoinStrings(SortedNames(displayValue), ", ");
    }
    outDisplayValues[field.Id] = std::move(displayValue);
    return true;
}

FieldEditResult FieldEditPipelineService::SubmitFieldEditNetworkOnly(const FieldEditCommitRequest& req,
                                                                     const PendingActionTarget& target) {
    // The FieldEditResult IS the outcome: on failure it carries Error + ErrorTransient, which
    // CommitOrQueue reads to decide the offline-queue fallback.
    FieldEditResult result;
    LOG_TRACE("SubmitFieldEditNetworkOnly: source=%s issue=%s field=%s raw_values=%zu", FieldEditAuditSource::Current(),
              req.IssueId.c_str(), req.Field.Id.c_str(), req.Values.size());
    if (req.IssueId.empty()) {
        result.Error = "Issue id is empty.";
        return result;
    }
    if (!target.Backend) {
        result.Error = "No tracker backend initialized.";
        return result;
    }
    ITrackerIssueMutations* const mutations = target.Backend->Mutations();
    if (!mutations) {
        result.Error = "Tracker backend does not support issue mutations.";
        return result;
    }
    const std::vector<std::string> values = TrackerFieldPayloadPure::NonEmptyValues(req.Values);
    if (TrackerFieldPayloadPure::IsSprintField(req.Field)) {
        SubmitSprintFieldEditNetworkOnly(req, values, *mutations, result);
        return result;
    }
    if (IsNonEditableTimetrackingFieldId(req.Field.Id)) {
        result.Error = "This Jira time field is derived or worklog-backed and cannot be edited directly.";
        return result;
    }
    if (IsEditableTimetrackingEstimateFieldId(req.Field.Id)) {
        SubmitTimetrackingFieldEditNetworkOnly(req, values, *target.Backend, *mutations, result);
        return result;
    }

    // Sprint and timetracking returned above; this field is permission-checked against the editmeta of
    // the edit's own backend.
    editMeta_.EnsureIssueEditMetaLoadedFor(target.Backend, target.BackendKey, req.IssueId, req.IssueTypeKeySnapshot);

    nlohmann::json fieldsPayload;
    std::unordered_map<std::string, std::string> displayValues;
    if (!TryBuildFieldEditPayloadForNetwork(req, target, fieldsPayload, displayValues, result.Error)) {
        return result;
    }
    if (!AssigneesAllowEdit(req, *target.Backend, displayValues[req.Field.Id], result)) {
        return result;
    }
    if (!ApplyFieldUpdateWithEditMetaRetry(req, target, fieldsPayload, *mutations, result)) {
        return result;
    }

    result.Ok = true;
    result.UpdatedDisplayValues = std::move(displayValues);
    PutRichValueFromPayload(req.Field.Id, fieldsPayload, result.UpdatedRichValues);
    deps_.RequestDeferredLiveTrackerBackendSuccessNotify();
    return result;
}

bool FieldEditPipelineService::ApplyFieldUpdateWithEditMetaRetry(const FieldEditCommitRequest& req,
                                                                 const PendingActionTarget& target,
                                                                 const nlohmann::json& fieldsPayload,
                                                                 ITrackerIssueMutations& mutations,
                                                                 FieldEditResult& outResult) {
    const std::string& issueId = req.IssueId;
    const TrackerField& field = req.Field;
    TrackerError updateErr = mutations.UpdateIssueFields(issueId, fieldsPayload);
    outResult.Error = updateErr.Detail;
    ClassifyMutationFailure(updateErr, outResult);
    bool updateOk = updateErr.IsOk();
    bool didRetryAfter400 = false;
    if (!updateOk && ErrorTextContainsHttpStatus(outResult.Error, 400)) {
        didRetryAfter400 = true;
        editMeta_.RefreshIssueEditMetaFor(target.Backend, target.BackendKey, issueId, req.IssueTypeKeySnapshot);
        if (!editMeta_.CanEditFieldForIssueWithType(target.BackendKey, issueId, field.Id, &field,
                                                    req.IssueTypeKeySnapshot)) {
            outResult.Error =
                "Field cannot be edited for this issue (Jira edit metadata refreshed after validation failure).";
            outResult.ErrorTransient = false;
            outResult.ErrorWaits = false;
            outResult.ErrorCancelled = false;
            outResult.ErrorAuth = false;
            outResult.ErrorNotSent = false;
            LOG_WARN("FieldEditPipelineService::SubmitFieldEditNetworkOnly blocked after editmeta refresh issue=%s "
                     "field=%s",
                     issueId.c_str(), field.Id.c_str());
            return false;
        }
        if (TargetChanged(ConfigManager::Load(), target, field.Id)) {
            outResult.ErrorOtherTarget = true; // the retry would use the new key or site
            return false;
        }
        updateErr = mutations.UpdateIssueFields(issueId, fieldsPayload);
        outResult.Error = updateErr.Detail;
        ClassifyMutationFailure(updateErr, outResult);
        updateOk = updateErr.IsOk();
    }
    if (!updateOk) {
        std::string payloadForLog;
        try {
            payloadForLog = fieldsPayload.dump();
        } catch (...) { // catch-all-ok: best-effort payload dump for the adjacent LOG_ERROR; fallback string on any
                        // json dump failure
            payloadForLog = "(payload dump failed)";
        }
        LOG_ERROR("FieldEditPipelineService::SubmitFieldEditNetworkOnly failed issue=%s field=%s retried_after_400=%d "
                  "tracker_error=%s request=%s",
                  issueId.c_str(), field.Id.c_str(), didRetryAfter400 ? 1 : 0, outResult.Error.c_str(),
                  TruncateForLog(payloadForLog, 1200).c_str());
        return false;
    }
    return true;
}

bool FieldEditPipelineService::SubmitSprintFieldEditNetworkOnly(const FieldEditCommitRequest& req,
                                                                const std::vector<std::string>& values,
                                                                ITrackerIssueMutations& mutations,
                                                                FieldEditResult& outResult) {
    const Result<std::string> sprintId = ResolveEditedSprintId(req.Field, values);
    if (!sprintId) {
        outResult.Error = sprintId.error();
        return false;
    }
    const TrackerError sprintErr = mutations.AddIssueToSprint(req.IssueId, sprintId.value());
    if (!sprintErr.IsOk()) {
        outResult.Error = sprintErr.Detail;
        ClassifyMutationFailure(sprintErr, outResult);
        return false;
    }
    outResult.Ok = true;
    outResult.UpdatedDisplayValues[req.Field.Id] = SprintDisplayValue(req.Field, sprintId.value());
    deps_.RequestDeferredLiveTrackerBackendSuccessNotify();
    return true;
}

bool FieldEditPipelineService::SubmitTimetrackingFieldEditNetworkOnly(const FieldEditCommitRequest& req,
                                                                      const std::vector<std::string>& values,
                                                                      ITrackerBackend& backend,
                                                                      ITrackerIssueMutations& mutations,
                                                                      FieldEditResult& outResult) {
    FieldEditCommitRequest complete = req;
    // An empty value is refused below; it needs no read.
    if (!req.OtherEstimateKnown && !values.empty() && !ReadOtherEstimate(backend, complete, outResult)) {
        return false;
    }
    const Result<TrackerFieldPayloadPure::TimetrackingEstimateEdit> edit = BuildEstimateEdit(complete, values);
    if (!edit) {
        outResult.Error = edit.error();
        return false;
    }
    const TrackerError updateErr = mutations.UpdateIssueFields(req.IssueId, edit.value().FieldsPayload);
    if (!updateErr.IsOk()) {
        outResult.Error = updateErr.Detail;
        ClassifyMutationFailure(updateErr, outResult);
        return false;
    }
    outResult.Ok = true;
    PutEstimateDisplays(req, edit.value(), outResult.UpdatedDisplayValues);
    deps_.RequestDeferredLiveTrackerBackendSuccessNotify();
    return true;
}

bool FieldEditPipelineService::TryPrepareOfflineFieldEdit(const FieldEditCommitRequest& req,
                                                          const PendingActionTarget& target, FieldEditResult& outResult,
                                                          std::string& outFieldsPayloadJson, std::string& outError) {
    outResult = FieldEditResult{};
    outFieldsPayloadJson.clear();
    outError.clear();
    nlohmann::json fieldsPayload;
    std::unordered_map<std::string, std::string> displayValues;
    const std::vector<std::string> values = TrackerFieldPayloadPure::NonEmptyValues(req.Values);
    if (TrackerFieldPayloadPure::IsSprintField(req.Field)) {
        // Replay sends {"sprint_add": id} with AddIssueToSprint, as the live edit does.
        const Result<std::string> sprintId = ResolveEditedSprintId(req.Field, values);
        if (!sprintId) {
            outError = sprintId.error();
            return false;
        }
        fieldsPayload = TrackerFieldPayloadPure::MakeSprintAddPayload(sprintId.value());
        displayValues[req.Field.Id] = SprintDisplayValue(req.Field, sprintId.value());
    } else if (IsEditableTimetrackingEstimateFieldId(req.Field.Id)) {
        Result<TrackerFieldPayloadPure::TimetrackingEstimateEdit> edit = BuildEstimateEdit(req, values);
        if (!edit) {
            outError = edit.error();
            return false;
        }
        PutEstimateDisplays(req, edit.value(), displayValues);
        fieldsPayload = std::move(edit.value().FieldsPayload);
    } else if (!TryBuildFieldEditPayloadForNetwork(req, target, fieldsPayload, displayValues, outError)) {
        return false;
    }
    try {
        outFieldsPayloadJson = fieldsPayload.dump();
    } catch (const std::exception& ex) {
        outError = ex.what();
        return false;
    } catch (...) {
        LOG_WARN("BuildFieldEditPayload: unknown exception serializing field payload");
        outError = "Failed to serialize field payload.";
        return false;
    }
    outResult.Ok = true;
    outResult.UpdatedDisplayValues = std::move(displayValues);
    PutRichValueFromPayload(req.Field.Id, fieldsPayload, outResult.UpdatedRichValues);
    return true;
}

FieldEditCommitOutcome FieldEditPipelineService::CommitOrQueue(const FieldEditCommitRequest& req) {
    return RunAudited(req, false);
}

FieldEditCommitOutcome FieldEditPipelineService::QueueWithoutSending(const FieldEditCommitRequest& req) {
    return RunAudited(req, true);
}

FieldEditCommitOutcome FieldEditPipelineService::RunAudited(const FieldEditCommitRequest& asked, bool queueOnly) {
    PendingActionTarget target = BindTarget(asked.Target);
    StampAccount(target);
    const bool addsToSeveral = asked.AddsAssignee && HoldsSeveralAssignees(asked.Field, target.Backend.get());
    const FieldEditCommitRequest merged = addsToSeveral ? KeepingAssignees(asked) : FieldEditCommitRequest();
    const FieldEditCommitRequest& req = addsToSeveral ? merged : asked;
    const std::string auditOp = AuditBegin(req, target.BackendKey);
    const FieldEditCommitOutcome out = queueOnly ? QueueBound(req, target) : CommitOrQueueBound(req, target);
    AuditEnd(req, auditOp, out);
    return out;
}

void FieldEditPipelineService::StampAccount(PendingActionTarget& target) {
    if (target.QueuedAccount.empty()) {
        target.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), target.BackendKey);
    }
}

bool FieldEditPipelineService::AccountChanged(const TrackerConfig& cfg, const PendingActionTarget& target) {
    return smatchet::cache_keys::HoldsLiveWrite(cfg, target.BackendKey, target.QueuedAccount);
}

bool FieldEditPipelineService::TargetChanged(const TrackerConfig& cfg, const PendingActionTarget& target,
                                             const std::string& fieldId) {
    return AccountChanged(cfg, target) ||
           !smatchet::cache_keys::QueuedSiteHoldReason(cfg, target.BackendKey, fieldId).empty();
}

std::string FieldEditPipelineService::AuditBegin(const FieldEditCommitRequest& req, const std::string& backendKey) {
    const std::string auditOp = BackendAuditTrail::MakeOperationId("field-edit");
    BackendAuditTrail::AppendBegin("field_edit_diff", FieldEditAuditSource::Current(), req.IssueId, auditOp,
                                   nlohmann::json{{"field_id", req.Field.Id}, {"backend_key", backendKey}});
    return auditOp;
}

void FieldEditPipelineService::AuditEnd(const FieldEditCommitRequest& req, const std::string& auditOp,
                                        const FieldEditCommitOutcome& out) {
    const std::string& before = req.HasReplacedValue ? req.ReplacedValue : req.OriginalValue;
    BackendAuditTrail::AppendResult("field_edit_diff", FieldEditAuditSource::Current(), req.IssueId, auditOp,
                                    out.Kind != FieldEditCommitKind::Failed, out.Error,
                                    nlohmann::json{{"field_id", req.Field.Id},
                                                   {"before", before},
                                                   {"after", req.Values},
                                                   {"queued", out.Kind == FieldEditCommitKind::QueuedOffline}});
}

FieldEditCommitOutcome FieldEditPipelineService::QueueBound(const FieldEditCommitRequest& req,
                                                            const PendingActionTarget& target) {
    FieldEditCommitOutcome refused;
    if (!FieldEditSupportsOfflineQueue(req.Field)) {
        refused.Error = "This field cannot be saved offline.";
        return refused;
    }
    if (ConfigManager::Load().ReadOnlyMode) {
        refused.Error = "Read-only mode is enabled in Preferences.";
        return refused;
    }
    return QueuePreparedEdit(req, target, false);
}

FieldEditCommitOutcome FieldEditPipelineService::HoldForTarget(const TrackerConfig& cfg,
                                                               const FieldEditCommitRequest& req,
                                                               const PendingActionTarget& target) {
    // The same issue key may be another workspace's, or another server's.
    const bool otherSite = !smatchet::cache_keys::QueuedSiteHoldReason(cfg, target.BackendKey, req.Field.Id).empty();
    LOG_INFO("FieldEditPipelineService: the %s changed before issue=%s field=%s was sent",
             otherSite ? "site" : "account", req.IssueId.c_str(), req.Field.Id.c_str());
    if (FieldEditSupportsOfflineQueue(req.Field)) {
        FieldEditCommitOutcome held = QueuePreparedEdit(req, target, false);
        const bool queued = held.Kind == FieldEditCommitKind::QueuedOffline;
        held.HeldForAccount = queued && AccountChanged(cfg, target); // the settings can be back by now
        held.HeldForSite = queued && otherSite;
        return held;
    }
    FieldEditCommitOutcome refused;
    refused.Error = otherSite
                        ? "Not saved: the settings name another site than this issue's. Make the edit again once they "
                          "name its own."
                        : "Not saved: the account of the API key has changed or is not known yet. Make the edit again.";
    return refused;
}

FieldEditCommitOutcome FieldEditPipelineService::CommitOrQueueBound(const FieldEditCommitRequest& req,
                                                                    const PendingActionTarget& target) {
    using smatchet::offline::WriteRoute;
    const bool queueable = FieldEditSupportsOfflineQueue(req.Field);
    const TrackerConfig cfg = ConfigManager::Load();
    const WriteRoute route = smatchet::offline::RouteWrite(target.Connectivity, queueable, cfg.ReadOnlyMode);
    if (route == WriteRoute::Reject) {
        FieldEditCommitOutcome rejected;
        rejected.Error = "Read-only mode is enabled in Preferences.";
        return rejected;
    }
    if (TargetChanged(cfg, target, req.Field.Id)) {
        return HoldForTarget(cfg, req, target); // for one, it waited behind another edit while the settings changed
    }
    if (route == WriteRoute::QueueImmediately) {
        LOG_DEBUG("FieldEditPipelineService::CommitOrQueue tracker offline; queueing issue=%s field=%s",
                  req.IssueId.c_str(), req.Field.Id.c_str());
        return QueuePreparedEdit(req, target, false);
    }
    if (req.QueueBehindPending && queueable && deps_.HasQueuedFieldEdit(target.BackendKey, req.IssueId, req.Field.Id)) {
        LOG_DEBUG("FieldEditPipelineService::CommitOrQueue queueing behind a queued edit issue=%s field=%s",
                  req.IssueId.c_str(), req.Field.Id.c_str());
        return QueuePreparedEdit(req, target, false);
    }

    FieldEditCommitOutcome out;
    out.Apply = SubmitFieldEditNetworkOnly(req, target);
    if (out.Apply.Ok) {
        out.Kind = FieldEditCommitKind::SavedOnline;
        return out;
    }
    const TrackerConfig after = ConfigManager::Load();
    // Also when the client itself found another site in the settings and refused. A failure that may have reached the
    // tracker is not "not sent": it takes the path below.
    if (out.Apply.ErrorOtherTarget ||
        (queueable && out.Apply.ErrorTransient && out.Apply.ErrorNotSent &&
         !smatchet::cache_keys::QueuedSiteHoldReason(after, target.BackendKey, req.Field.Id).empty())) {
        return HoldForTarget(after, req, target);
    }
    out.Error = out.Apply.Error;
    // Only a retryable failure (transport / 5xx / rate limit) or a send cancelled by a quit (#2697; a field edit
    // replaces the value, so replaying it is safe) falls back to the queue; a rejection the user must act on (auth,
    // validation) is reported, never queued to fail again on replay.
    if ((!out.Apply.ErrorTransient && !out.Apply.ErrorCancelled) || !queueable) {
        return out;
    }
    // A cancel or an edit held back says nothing about the tracker's reachability: no probe for it.
    FieldEditCommitOutcome queued = QueuePreparedEdit(req, target, out.Apply.ErrorTransient && !out.Apply.ErrorWaits);
    if (queued.Kind == FieldEditCommitKind::QueuedOffline) {
        return queued;
    }
    if (!queued.Error.empty()) {
        out.Error = queued.Error; // the edit is lost unless the user retries: say why it was not queued
    }
    return out;
}

KeptFieldEdit FieldEditPipelineService::PrepareKeptEdit(const FieldEditCommitRequest& asked) {
    KeptFieldEdit kept;
    if (!FieldEditSupportsOfflineQueue(asked.Field)) {
        kept.Error = "This field cannot be saved offline.";
        return kept;
    }
    PendingActionTarget target = BindTarget(asked.Target);
    StampAccount(target);
    const bool addsToSeveral = asked.AddsAssignee && HoldsSeveralAssignees(asked.Field, target.Backend.get());
    FieldEditResult prepared;
    kept.Ok = PrepareQueueRow(addsToSeveral ? KeepingAssignees(asked) : asked, target, prepared, kept.Row, kept.Error);
    if (kept.Ok) {
        kept.Row.HasSentDisplayValue = true;
        kept.Row.SentDisplayValue = prepared.UpdatedDisplayValues[asked.Field.Id];
        kept.SentRichValue = prepared.UpdatedRichValues[asked.Field.Id];
    }
    return kept;
}

bool FieldEditPipelineService::PrepareQueueRow(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                                               FieldEditResult& outPrepared, PendingFieldEditRecord& outRow,
                                               std::string& outError) {
    if (target.BackendKey.empty()) {
        // No queue namespace means replay could never pick the row up: refuse rather than orphan it.
        outError = "This edit is not tied to a tracker, so it cannot be saved offline.";
        return false;
    }
    if (HoldsSeveralAssignees(req.Field, target.Backend.get())) {
        // The replay only compares the starting text with the tracker's: without one it would replace people nobody
        // saw, and with a shared name it could swap two people.
        if (!req.HasOriginalValue) {
            outError = "Not saved: the current assignees of " + req.IssueId +
                       " are unknown. Try again when the tracker is reachable.";
            return false;
        }
        if (!AssigneeNamesAreDistinct(req.IssueId, req.Field,
                                      ShownAssignees(req.Field, *target.Backend, req.OriginalValue), outError)) {
            return false;
        }
    }
    if (!TryPrepareOfflineFieldEdit(req, target, outPrepared, outRow.FieldsPayloadJson, outError)) {
        return false;
    }
    outRow.BackendKey = target.BackendKey;
    outRow.IssueKey = req.IssueId;
    outRow.FieldId = req.Field.Id;
    outRow.OriginalRichValue = req.OriginalRichValue;
    outRow.OriginalValue = req.OriginalValue;
    outRow.HasOriginalValue = req.HasOriginalValue;
    outRow.QueuedAccount = target.QueuedAccount;
    return true;
}

FieldEditCommitOutcome FieldEditPipelineService::QueuePreparedEdit(const FieldEditCommitRequest& req,
                                                                   const PendingActionTarget& target,
                                                                   bool afterTransportFailure) {
    FieldEditCommitOutcome out;
    FieldEditResult prepared;
    PendingFieldEditRecord edit;
    if (!PrepareQueueRow(req, target, prepared, edit, out.Error)) {
        return out;
    }
    const std::int64_t queueId = deps_.EnqueueOfflineFieldEdit(edit, out.Error);
    if (queueId <= 0) {
        if (out.Error.empty()) {
            out.Error = SmatchetLocalization::T("toast.offline_queue_failed", "Failed to queue offline field edit.");
        }
        return out;
    }
    out.Kind = FieldEditCommitKind::QueuedOffline;
    out.Apply = std::move(prepared);
    out.Apply.Queued = true;
    out.QueueId = queueId;
    out.QueuedAfterTransportFailure = afterTransportFailure;
    out.Error.clear();
    return out;
}

VoidResult FieldEditPipelineService::ApplyFieldEditResult(const PendingActionTarget& target, const std::string& issueId,
                                                          const FieldEditResult& result) {
    if (!result.Ok) {
        return VoidResult::Err(result.Error.empty() ? std::string("Failed to save field update.") : result.Error);
    }
    if (!deps_.HasCache()) {
        return VoidResult::Err(SmatchetLocalization::T(
            "fieldedit.cache_unavailable", "Local cache is unavailable, so this edit cannot be applied. Restart "
                                           "Smatchet or check Preferences -> General -> Local "
                                           "database."));
    }
    if (issueId.empty()) {
        return VoidResult::Err("Issue id is empty.");
    }
    const PendingActionTarget bound = BindTarget(target);

    // Invalidate cached transitions if a status field was updated (must come before cache update).
    if (result.UpdatedDisplayValues.count("status") != 0) {
        transitions_.InvalidateIssueTransitions(bound.BackendKey, issueId);
    }

    const std::shared_ptr<const std::vector<CachedTicket>> tickets = deps_.TicketsSnapshotFor(bound);
    if (!tickets) {
        // Saved or queued all the same; that pane's next sync shows the new value.
        LOG_INFO("FieldEditPipelineService::ApplyFieldEditResult pane '%s' was closed or switched tracker; "
                 "issue=%s is not updated locally",
                 bound.PaneId.c_str(), issueId.c_str());
        return VoidOk();
    }
    const auto ticketIt = std::find_if(tickets->begin(), tickets->end(),
                                       [&](const CachedTicket& ticket) { return ticket.id == issueId; });
    if (ticketIt == tickets->end()) {
        return VoidOk(); // not a row this pane shows: nothing to update in place
    }

    CachedTicket updatedTicket = *ticketIt;
    PutFieldEditValues(result.UpdatedDisplayValues, result.UpdatedRichValues, updatedTicket);
    deps_.UpdateTicketFor(bound, updatedTicket, result.Queued);
    return VoidOk();
}

namespace {

// One QueueWithoutSending call that never throws: a refusal or a throw is logged and reported as false.
bool QueueOneUnsent(FieldEditPipelineService& svc, const FieldEditCommitRequest& req) {
    std::string error;
    try {
        const FieldEditCommitOutcome out = svc.QueueWithoutSending(req);
        if (out.Kind == FieldEditCommitKind::QueuedOffline) {
            return true;
        }
        error = out.Error;
    } catch (const std::exception& ex) {
        error = ex.what();
    } catch (...) {
        error = "unknown exception";
    }
    LOG_WARN("cache.shutdown: an unsent field edit could not be queued and is lost issue=%s field=%s: %s",
             req.IssueId.c_str(), req.Field.Id.c_str(), error.c_str());
    return false;
}

} // namespace

UnsentFieldEditsSummary QueueUnsentFieldEdits(FieldEditPipelineService& svc, const UnsentFieldEdits& edits) {
    UnsentFieldEditsSummary summary;
    const auto count = [&summary](bool queued) { ++(queued ? summary.Queued : summary.NotQueued); };
    // A started commit queued or sent itself before its worker was joined; only one that never ran is ours to queue,
    // and it goes first: replay sends rows oldest first, so a later edit of the same cell must land after it.
    if (edits.InFlightStarted && !edits.InFlightStarted->load()) {
        for (const FieldEditCommitRequest& req : edits.InFlight) {
            count(QueueOneUnsent(svc, req));
        }
    }
    for (const FieldEditCommitRequest& req : edits.Waiting) {
        count(QueueOneUnsent(svc, req));
    }
    if (edits.DropKeptRows && summary.NotQueued == 0) { // else those rows are all that is left of an edit
        edits.DropKeptRows();
    }
    if (summary.Queued + summary.NotQueued > 0) {
        LOG_INFO("cache.shutdown: queued %zu unsent field edit(s) for the next start; %zu could not be queued",
                 summary.Queued, summary.NotQueued);
    }
    return summary;
}
