#include "IssueCreatePipeline.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: IssueCreatePipeline.h dropped json.hpp for json_fwd; BuildFieldsPayload constructs json here.

#include "AttachmentCachePure.h"
#include "ITrackerIssueMutations.h"
#include "IssueCreatePipelineHelpers.h"
#include "TrackerFieldPayload.h"

#include "ISyncCache.h"
#include "Logger.h"
#include "StringUtil.h"
#include "TunableLimits.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <ctime>
#include <unordered_set>
#include <utility>

namespace {

const TrackerField* FindFieldById(const std::vector<TrackerField>& catalog, const std::string& id) {
    auto it = std::find_if(catalog.begin(), catalog.end(), [&](const auto& field) { return field.Id == id; });
    return it == catalog.end() ? nullptr : &(*it);
}

/** Synthesize a minimal field for fields that aren't in the catalog (unlikely, but safe). */
TrackerField MakeSyntheticField(const std::string& id) {
    TrackerField f;
    f.Id = id;
    f.Type = "string";
    f.Family = TrackerFieldFamily::Text;
    return f;
}

/** PUT /issue fields: mutable custom + system fields; no project/type swap; status/sprint handled elsewhere. */
// BuildUpdateFieldsPayload removed, logic moved to Backend::BuildUpdatePayload

struct PostIssueStepsOutcome {
    bool mergeStatusFromDraft = false;
    bool mergeSprintFieldsFromDraft = false;
};

bool IsSprintCatalogFieldId(const std::string& fieldId, const std::vector<TrackerField>& catalog) {
    if (fieldId == "status") {
        return false;
    }
    const TrackerField* sprintField = FindFieldById(catalog, fieldId);
    if (!sprintField) {
        return false;
    }
    return TrackerFieldPayload::IsSprintField(*sprintField);
}

// Whether every member of `part` is in `whole` with the same value; false for an empty `part`.
bool CarriesAll(const nlohmann::json& whole, const nlohmann::json& part) {
    if (!whole.is_object() || !part.is_object() || part.empty()) {
        return false;
    }
    for (auto it = part.begin(); it != part.end(); ++it) {
        const auto found = whole.find(it.key());
        if (found == whole.end() || *found != it.value()) {
            return false;
        }
    }
    return true;
}

// Apply the draft's "status" via UpdateIssueFields, unless `sent` (the fields already written) carries it. Returns
// true when the issue has the status, letting the caller merge it into the cached ticket.
bool ApplyPostIssueStatusStep(ITrackerIssueMutations& client, const std::string& issueKey, const IssueDraft& draft,
                              const std::vector<TrackerField>& catalog, const nlohmann::json& sent) {
    const auto statusIt = draft.FieldValues.find("status");
    if (statusIt == draft.FieldValues.end()) {
        return false;
    }
    const std::string statusRaw = TrimCopy(statusIt->second);
    if (statusRaw.empty()) {
        return false;
    }
    const TrackerField* statusField = FindFieldById(catalog, "status");
    TrackerField statusSynthetic;
    if (!statusField) {
        statusSynthetic = MakeSyntheticField("status");
        statusField = &statusSynthetic;
    }
    // The backend names its own status key and value (Jira a transition, GitHub `state`, Linear `stateId`).
    const Result<nlohmann::json, TrackerError> statusUpdate = client.BuildFieldPayload(*statusField, {statusRaw});
    if (!statusUpdate) {
        LOG_WARN("IssueCreatePipeline: issue %s: status payload invalid: %s", issueKey.c_str(),
                 statusUpdate.error().Detail.c_str());
        return false;
    }
    if (CarriesAll(sent, statusUpdate.value())) {
        return true;
    }
    const TrackerError transitionErr = client.UpdateIssueFields(issueKey, statusUpdate.value());
    if (!transitionErr.IsOk()) {
        LOG_WARN("IssueCreatePipeline: issue %s: status not applied: %s", issueKey.c_str(),
                 transitionErr.Detail.c_str());
        return false;
    }
    return true;
}

// Apply one sprint-typed draft field, adding the issue to each resolved sprint id.
// Returns false if any segment failed to resolve / apply (so the caller withholds the merge).
bool ApplySprintFieldSegments(ITrackerIssueMutations& client, const std::string& issueKey, const std::string& fieldId,
                              const TrackerField& jiraSprintField, const std::string& raw,
                              std::unordered_set<std::string>& appliedSprintIds) {
    bool allOk = true;
    bool sprintSegmentSeen = false;
    for (const std::string& seg : TrackerFieldPayload::SplitCommaSeparatedValues(raw)) {
        sprintSegmentSeen = true;
        const std::string sprintId = TrackerFieldPayload::ResolveSprintIdForAgile(jiraSprintField, seg);
        if (sprintId.empty()) {
            allOk = false;
            LOG_WARN("IssueCreatePipeline: issue %s: sprint segment could not be resolved to id "
                     "(field %s, value '%s').",
                     issueKey.c_str(), fieldId.c_str(), seg.c_str());
            continue;
        }
        if (!appliedSprintIds.insert(sprintId).second) {
            continue;
        }
        const TrackerError sprintErr = client.AddIssueToSprint(issueKey, sprintId);
        if (!sprintErr.IsOk()) {
            allOk = false;
            LOG_WARN("IssueCreatePipeline: issue %s: AddIssueToSprint failed: %s", issueKey.c_str(),
                     sprintErr.Detail.c_str());
        }
    }
    if (!sprintSegmentSeen) {
        allOk = false;
    }
    return allOk;
}

// Apply all sprint-typed draft fields. Returns true iff at least one sprint field did
// work AND every segment resolved/applied cleanly (gating the cached-ticket merge).
bool ApplyPostIssueSprintSteps(ITrackerIssueMutations& client, const std::string& issueKey, const IssueDraft& draft,
                               const std::vector<TrackerField>& catalog) {
    bool sprintWork = false;
    bool sprintAllOk = true;
    std::unordered_set<std::string> appliedSprintIds;
    for (const auto& kv : draft.FieldValues) {
        const std::string& fieldId = kv.first;
        if (fieldId.size() >= 2 && fieldId[0] == '_' && fieldId[1] == '_') {
            continue;
        }
        if (fieldId.empty() || IssueDraftHelpers::IsCreateSuppressedFieldId(fieldId) ||
            IssueDraftHelpers::IsSpecialDraftFieldId(fieldId) || fieldId == "project" || fieldId == "issuetype" ||
            fieldId == "parent") {
            continue;
        }
        const TrackerField* sprintField = FindFieldById(catalog, fieldId);
        if (sprintField == nullptr) {
            continue;
        }
        const TrackerField jiraSprintField = *sprintField;
        if (!TrackerFieldPayload::IsSprintField(jiraSprintField)) {
            continue;
        }
        const std::string raw = TrimCopy(kv.second);
        if (raw.empty()) {
            continue;
        }
        sprintWork = true;
        if (!ApplySprintFieldSegments(client, issueKey, fieldId, jiraSprintField, raw, appliedSprintIds)) {
            sprintAllOk = false;
        }
    }
    return sprintWork && sprintAllOk;
}

// The issue exists without this file: report it, and keep it for the caller to queue.
void AddAttachmentLeftover(IssueCreateResult& result, const StagedAttachment& file, const std::string& label,
                           const TrackerError& error, std::int64_t startedAtSec) {
    result.AttachmentFailures.emplace_back(label, error.Detail);
    AttachmentUploadLeftover leftover;
    leftover.Attachment = file;
    leftover.Error = error;
    leftover.StartedAtSec = startedAtSec;
    result.AttachmentLeftovers.push_back(std::move(leftover));
}

void ApplyPostIssueAttachmentStep(ITrackerIssueMutations& client, const std::string& issueKey, const IssueDraft& draft,
                                  IssueCreateResult& result, const std::function<bool()>& mayUpload) {
    if (draft.StagedAttachments.empty()) {
        return;
    }
    const bool supported = client.SupportsAttachments();
    const auto maxFiles = static_cast<std::size_t>(smatchet::limits::Get().AttachmentUploadMaxFiles);
    std::size_t considered = 0;
    for (const auto& a : draft.StagedAttachments) {
        if (a.AbsPath.empty() && a.StagedId.empty()) {
            continue;
        }
        // A staged file without a path (its copy could not be opened) is named by its file name, never its id.
        const std::string& label = !a.AbsPath.empty() ? a.AbsPath : (!a.FileName.empty() ? a.FileName : a.StagedId);
        if (!supported) {
            // No queue row: an upload to this backend could never succeed (Lua / bulk import reach this path).
            result.AttachmentFailures.emplace_back(label, "This tracker does not accept attachments from Smatchet.");
            continue;
        }
        if (++considered > maxFiles) {
            // No queue row: a queued upload would bypass the per-submit file cap.
            result.AttachmentFailures.emplace_back(label, "More than " + std::to_string(maxFiles) +
                                                              " files were attached; this one was not uploaded.");
            continue;
        }
        if (a.AbsPath.empty()) {
            // A staged copy that no longer resolves to a file: keep it as a leftover so the user sees it.
            TrackerError missing = TrackerErrorInvalidRequest("The staged file is not available.");
            missing.RequestNotSent = true;
            AddAttachmentLeftover(result, a, label, missing, 0);
            continue;
        }
        if (mayUpload && !mayUpload()) {
            TrackerError held = TrackerErrorTransport("The tracker site changed before this file was sent.");
            held.RequestNotSent = true;
            AddAttachmentLeftover(result, a, a.AbsPath, held, 0);
            continue;
        }
        const std::int64_t startedAtSec = static_cast<std::int64_t>(std::time(nullptr));
        Result<TrackerIssueAttachment, TrackerError> uploaded = client.UploadIssueAttachment(issueKey, a.AbsPath);
        if (uploaded) {
            if (!a.StagedId.empty()) {
                result.UploadedStagedIds.push_back(a.StagedId);
            }
            continue;
        }
        AddAttachmentLeftover(result, a, a.AbsPath, uploaded.error(), startedAtSec);
    }
    if (!result.AttachmentFailures.empty()) {
        LOG_WARN("IssueCreatePipeline: %zu attachment(s) failed for %s", result.AttachmentFailures.size(),
                 issueKey.c_str());
    }
}

PostIssueStepsOutcome ApplyPostIssueSteps(ITrackerIssueMutations& client, const std::string& issueKey,
                                          const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                          const nlohmann::json& sent, IssueCreateResult& result,
                                          const std::function<bool()>& mayUpload) {
    PostIssueStepsOutcome outcome;
    outcome.mergeStatusFromDraft = ApplyPostIssueStatusStep(client, issueKey, draft, catalog, sent);
    outcome.mergeSprintFieldsFromDraft = ApplyPostIssueSprintSteps(client, issueKey, draft, catalog);
    ApplyPostIssueAttachmentStep(client, issueKey, draft, result, mayUpload);
    return outcome;
}

void MergePostStepDraftIntoCachedTicket(CachedTicket& ticket, const IssueDraft& draft,
                                        const std::vector<TrackerField>& catalog,
                                        const PostIssueStepsOutcome& postOutcome) {
    if (postOutcome.mergeStatusFromDraft) {
        const auto it = draft.FieldValues.find("status");
        if (it != draft.FieldValues.end()) {
            ticket.fieldValues["status"] = it->second;
        }
    }
    if (postOutcome.mergeSprintFieldsFromDraft) {
        for (const auto& kv : draft.FieldValues) {
            if (!IsSprintCatalogFieldId(kv.first, catalog)) {
                continue;
            }
            ticket.fieldValues[kv.first] = kv.second;
        }
    }
}

} // namespace

std::string AttachmentFailureSummary(const IssueCreateResult& result) {
    if (result.AttachmentFailures.empty()) {
        return std::string();
    }
    constexpr size_t kMaxReasonChars = 200;
    const auto& first = result.AttachmentFailures.front();
    std::string name =
        smatchet::attachments::SanitizeFileName(ghc::filesystem::u8path(first.first).filename().u8string());
    std::string reason = first.second;
    if (reason.size() > kMaxReasonChars) {
        size_t cut = kMaxReasonChars;
        while (cut > 0 && (static_cast<unsigned char>(reason[cut]) & 0xC0) == 0x80) {
            --cut; // never split a UTF-8 sequence
        }
        reason = reason.substr(0, cut) + "...";
    }
    std::string text =
        std::to_string(result.AttachmentFailures.size()) + " attachment(s) not uploaded: " + name + ": " + reason;
    if (result.AttachmentsQueued > 0) {
        text += " Waiting in the offline queue to be sent: " + std::to_string(result.AttachmentsQueued) + ".";
    }
    return text;
}

namespace IssueCreatePipeline {

bool BuildFieldsPayload(const IssueDraft& /*draft*/, const std::vector<TrackerField>& /*catalog*/,
                        nlohmann::json& /*outFields*/, std::string& outError) {
    // This method is now just a wrapper for compatibility, but the pipeline should use the client directly.
    // However, ITrackerBackend doesn't have a way to call BuildCreatePayload without an instance.
    // So we'll keep the signature for now but it's deprecated for polymorphic use.
    outError = "BuildFieldsPayload(draft, catalog, ...) is deprecated; use client.BuildCreatePayload instead.";
    return false;
}

CachedTicket SeedCachedTicketFromDraft(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                       const std::string& issueKey) {
    CachedTicket t;
    t.id = issueKey;
    for (const auto& kv : draft.FieldValues) {
        const std::string& fieldId = kv.first;
        if (fieldId.size() >= 2 && fieldId[0] == '_' && fieldId[1] == '_') {
            continue;
        }
        if (fieldId.empty() || IssueDraftHelpers::IsCreateSuppressedFieldId(fieldId) ||
            IssueDraftHelpers::IsSpecialDraftFieldId(fieldId) || fieldId == "project" || fieldId == "issuetype" ||
            fieldId == "parent") {
            continue;
        }
        if (fieldId == "status" || IsSprintCatalogFieldId(fieldId, catalog)) {
            continue;
        }
        t.fieldValues[fieldId] = kv.second;
    }
    if (!draft.IssueTypeName.empty()) {
        t.fieldValues["issuetype"] = draft.IssueTypeName;
    } else if (!draft.IssueTypeId.empty()) {
        t.fieldValues["issuetype"] = draft.IssueTypeId;
    }
    if (!draft.ParentKey.empty()) {
        t.fieldValues["parent"] = draft.ParentKey;
    }
    return t;
}

IssueCreateResult RunUpdateExisting(ITrackerIssueMutations& client, ISyncCache* cache,
                                    const std::string& cacheBackendKey, const IssueDraft& draft,
                                    const std::vector<TrackerField>& catalog, const std::function<bool()>& mayUpload) {
    IssueCreateResult result;
    std::string issueKey = TrackerFieldPayload::ExtractIssueKey(draft.ExistingIssueKey);
    if (issueKey.empty()) {
        issueKey = TrimCopy(draft.ExistingIssueKey);
    }
    if (issueKey.empty()) {
        result.Error = "Issue key is empty.";
        LOG_WARN("IssueCreatePipeline: %s", result.Error.c_str());
        return result;
    }

    auto updatePayloadResult = client.BuildUpdatePayload(draft, catalog);
    if (!updatePayloadResult) {
        const std::string& buildErr = updatePayloadResult.error().Detail;
        result.Error = buildErr.empty() ? "Failed to build update payload." : buildErr;
        LOG_ERROR("IssueCreatePipeline: %s", result.Error.c_str());
        return result;
    }
    nlohmann::json fields = std::move(updatePayloadResult.value());

    if (!fields.empty()) {
        const TrackerError updateErr = client.UpdateIssueFields(issueKey, fields);
        if (!updateErr.IsOk()) {
            result.Error = updateErr.Detail.empty() ? "Update failed." : updateErr.Detail;
            result.ErrorTransient = updateErr.IsRetryable(); // N12 item 13b — kind, not text
            result.ErrorWaits = updateErr.WaitsForSetup;
            if (result.ErrorWaits) { // the queue asks again on every pass
                LOG_INFO("IssueCreatePipeline: the update of %s waits: %s", issueKey.c_str(), result.Error.c_str());
                return result;
            }
            LOG_ERROR("IssueCreatePipeline: UpdateIssue failed: %s", result.Error.c_str());
            return result;
        }
    }

    result.Ok = true;
    result.IssueKey = issueKey;
    const PostIssueStepsOutcome postOutcome =
        ApplyPostIssueSteps(client, issueKey, draft, catalog, fields, result, mayUpload);

    // SaveTicket replaces all `ticket_field_values` for the id — merge only fields from the successful PUT and,
    // separately, status/sprint after transition/sprint APIs succeed (they are not in the PUT payload).
    result.SeededTicket = SeedCachedTicketFromDraft(draft, catalog, issueKey);
    if (cache) {
        try {
            CachedTicket existing;
            if (cache->TryGetTicket(cacheBackendKey, issueKey, existing)) {
                result.SeededTicket =
                    IssueCreatePipelineHelpers::MergeDraftIntoCachedTicketForUpdate(existing, draft, issueKey, fields);
            }
            MergePostStepDraftIntoCachedTicket(result.SeededTicket, draft, catalog, postOutcome);
            cache->SaveTicket(cacheBackendKey, result.SeededTicket);
        } catch (const std::exception& ex) {
            LOG_WARN("IssueCreatePipeline: cache update after PUT failed issue=%s err=%s", issueKey.c_str(), ex.what());
        }
    } else {
        MergePostStepDraftIntoCachedTicket(result.SeededTicket, draft, catalog, postOutcome);
    }
    return result;
}

IssueCreateResult Run(ITrackerIssueMutations& client, ISyncCache* cache, const std::string& cacheBackendKey,
                      const IssueDraft& draft, const RequiredFieldSet& required,
                      const std::vector<TrackerField>& catalog, const std::function<bool()>& mayUpload) {
    IssueCreateResult result;

    IssueDraft work = draft;
    if (work.ExistingIssueKey.empty()) {
        const auto kit = work.FieldValues.find("key");
        if (kit != work.FieldValues.end() && !TrimCopy(kit->second).empty()) {
            std::string ev = TrackerFieldPayload::ExtractIssueKey(kit->second);
            work.ExistingIssueKey = ev.empty() ? TrimCopy(kit->second) : ev;
        }
    }
    if (!work.ExistingIssueKey.empty()) {
        return RunUpdateExisting(client, cache, cacheBackendKey, work, catalog, mayUpload);
    }

    // The tracker that receives the issue decides whether it needs a type; `required` can come from a caller that
    // does not know it (an offline replay, a script).
    RequiredFieldSet effective = required;
    effective.RequiresIssueType = required.RequiresIssueType && client.RequiresIssueType();
    result.MissingFieldIds = IssueDraftHelpers::MissingRequiredFields(work, effective);
    if (!result.MissingFieldIds.empty()) {
        std::vector<std::string> names = IssueDraftHelpers::MapFieldIdsToNames(result.MissingFieldIds, catalog);
        result.Error = "Missing required field(s): " + JoinStrings(names, ", ");
        LOG_WARN("IssueCreatePipeline: validation failed: %s", result.Error.c_str());
        return result;
    }

    LOG_DEBUG("IssueCreatePipeline: building create payload for project=%s issuetype=%s", work.ProjectKey.c_str(),
              work.IssueTypeId.c_str());

    auto createPayloadResult = client.BuildCreatePayload(work, catalog);
    if (!createPayloadResult) {
        const std::string& buildErr = createPayloadResult.error().Detail;
        result.Error = buildErr.empty() ? "Failed to build create payload." : buildErr;
        LOG_ERROR("IssueCreatePipeline: %s", result.Error.c_str());
        return result;
    }
    nlohmann::json fields = std::move(createPayloadResult.value());

    LOG_DEBUG("IssueCreatePipeline: calling CreateIssue with payload: %s", fields.dump().c_str());
    auto createResult = client.CreateIssue(fields);
    // Plane's "created, key unknown" path returns Ok(empty) (not Err); both an Err and an empty Ok key
    // mean "no usable key" and take the same failure branch as the prior bool/string contract did.
    std::string issueKey = createResult ? createResult.value() : std::string();
    if (issueKey.empty()) {
        const std::string createErr = createResult ? std::string() : createResult.error().Detail;
        result.Error = createErr.empty() ? "Create failed." : createErr;
        // "Created, key unknown" (Ok(empty)) stays non-transient: the issue exists server-side,
        // so an offline-queue retry would duplicate it (N12 item 13b).
        result.ErrorTransient = createResult ? false : createResult.error().IsRetryable();
        // Created-without-key, or a failure the tracker may have applied: never resent blind.
        result.ReplayMayDuplicate = createResult || !createResult.error().ProvablyNotApplied();
        LOG_ERROR("IssueCreatePipeline: CreateIssue failed: %s", result.Error.c_str());
        return result;
    }
    result.Ok = true;
    result.IssueKey = issueKey;

    const PostIssueStepsOutcome postOutcome =
        ApplyPostIssueSteps(client, issueKey, work, catalog, nlohmann::json::object(), result, mayUpload);

    result.SeededTicket = SeedCachedTicketFromDraft(work, catalog, issueKey);
    MergePostStepDraftIntoCachedTicket(result.SeededTicket, work, catalog, postOutcome);
    if (cache) {
        // Wrapped like RunUpdateExisting's post-PUT cache save (above): SaveTicket is
        // SQLiteCpp-backed and throws (DB locked / disk full / the TextMerge cell-budget
        // bail-out surfacing upstream). Left bare, a throw here unwinds out of
        // ReplayOneCreate past the point where OfflineQueueService resets its in-flight
        // latch — the latch then stays true forever (replay silently dead until restart)
        // and, since DeletePendingCreate never ran either, the next replay re-creates this
        // same issue server-side. CPP_CODE_AUDIT.md #6.
        //
        // LOG_WARN + swallow (not the exception-handling-policy.md Cache/DB tier's default
        // LOG_ERROR + rethrow) is deliberate here, matching RunUpdateExisting: result.Ok and
        // result.IssueKey are already set above — the tracker-side create already succeeded.
        // Rethrowing would unwind past that return, so ReplayOneCreate would never see
        // result.Ok=true, never call DeletePendingCreate, and retry the create on the next
        // tick — reintroducing this exact finding's "duplicate issue" failure mode via a
        // different path. The local cache is a best-effort mirror of server truth here, not
        // the source of truth, so a cache-only failure must not roll back a successful create.
        try {
            cache->SaveTicket(cacheBackendKey, result.SeededTicket);
        } catch (const std::exception& ex) {
            LOG_WARN("IssueCreatePipeline: cache save after Create failed issue=%s err=%s", issueKey.c_str(),
                     ex.what());
        }
    }
    return result;
}

} // namespace IssueCreatePipeline
