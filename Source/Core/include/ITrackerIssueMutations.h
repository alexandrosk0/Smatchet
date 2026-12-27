#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "SmatchetResult.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"
#include "Tracker/TrackerAttachmentTypes.h"
#include "Tracker/TrackerBulkEditTypes.h"

struct IssueDraft;

class ITrackerIssueMutations {
  public:
    virtual ~ITrackerIssueMutations() = default;

    /**
     * Install a shutdown/abort cancel token observed by the blocking mutation HTTP calls
     * (UpdateIssueFields and friends). When the token's atomic<bool> is set to true, an
     * in-flight TrackerPut/Patch/PostLogged retry/backoff loop aborts promptly (same per-attempt
     * cancel check the search path already uses via TrackerGetLogged, #1529). This lets a
     * synchronous tracker mutation running inside an automation worker unwind on shutdown so the
     * bounded join completes fast (no .detach). Default no-op: backends without a cancellable
     * mutation path (Linear/GitHub/fixtures) need no change.
     */
    virtual void SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> /*token*/) {}

    virtual TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) = 0;

    /**
     * Set-replace single-field edit: `values` is the field's full intended set, not a delta.
     * Default: build the one-field payload with BuildFieldPayload, then send it through
     * UpdateIssueFields (a payload error is returned without a request). Override only to
     * guard the call (GitHub rejects read-only commit keys, then calls this) or to bypass it.
     */
    virtual TrackerError UpdateField(const std::string& issueId, const TrackerField& field,
                                     const std::vector<std::string>& values) {
        Result<nlohmann::json, TrackerError> payload = BuildFieldPayload(field, values);
        if (!payload) {
            return payload.error();
        }
        return UpdateIssueFields(issueId, payload.value());
    }

    virtual Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                                   const std::vector<std::string>& values) = 0;

    /// True when this tracker refuses a new issue that has no issue type. A draft for any other backend is not
    /// asked for one.
    virtual bool RequiresIssueType() const { return false; }

    /// True when an issue takes several assignees, so writing `assignee` replaces the whole list. The field-edit
    /// pipeline then re-reads the issue before the write and refuses one that would remove someone the user did not
    /// see. Return true only if FetchIssuesForKeys answers for a single key and every read maps all assignees, as names
    /// sorted and joined with ", ". Not derived from the field's family: a saved catalog can hold an outdated one.
    virtual bool ReplacesAllAssignees() const { return false; }

    virtual Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& /*draft*/,
                                                                    const std::vector<TrackerField>& /*catalog*/) {
        return Result<nlohmann::json, TrackerError>::Err(
            TrackerErrorInvalidRequest("BuildCreatePayload is not supported by this backend."));
    }

    virtual Result<nlohmann::json, TrackerError> BuildUpdatePayload(const IssueDraft& /*draft*/,
                                                                    const std::vector<TrackerField>& /*catalog*/) {
        return Result<nlohmann::json, TrackerError>::Err(
            TrackerErrorInvalidRequest("BuildUpdatePayload is not supported by this backend."));
    }

    virtual Result<std::string, TrackerError> CreateIssue(const nlohmann::json& /*fields*/) {
        return Result<std::string, TrackerError>::Err(
            TrackerErrorInvalidRequest("CreateIssue is not supported by this backend."));
    }

    // Ok payload = the per-file failures list (possibly empty on full success — partial success is
    // NOT an error, plan landmine L3); Err = a hard failure that aborted the whole attach.
    virtual Result<std::vector<std::pair<std::string, std::string>>, TrackerError>
    AttachFilesToIssue(const std::string& /*issueKey*/, const std::vector<std::string>& /*absolutePaths*/) {
        return Result<std::vector<std::pair<std::string, std::string>>, TrackerError>::Err(
            TrackerErrorInvalidRequest("AttachFilesToIssue is not supported by this backend."));
    }

    /// True when this backend can upload a file to an issue (UploadIssueAttachment) and list an issue's
    /// attachments (ListIssueAttachments). The UI offers attachments only where this is true.
    virtual bool SupportsAttachments() const { return false; }

    /// Upload one file to `issueKey`. A single attempt (an attachment POST is not idempotent). A 2xx reply is
    /// Ok even when its body cannot be read (then `Id` is empty and the name and size are the local ones).
    /// An upload aborted after the request started is a Transport error without RequestNotSent, never
    /// Cancelled: Cancelled means "never sent" (TrackerError::ProvablyNotApplied).
    virtual Result<TrackerIssueAttachment, TrackerError> UploadIssueAttachment(const std::string& /*issueKey*/,
                                                                               const std::string& /*absolutePath*/) {
        return Result<TrackerIssueAttachment, TrackerError>::Err(
            TrackerErrorInvalidRequest("UploadIssueAttachment is not supported by this backend."));
    }

    /// The attachments `issueKey` carries now; used to tell whether an upload whose reply was lost landed.
    virtual Result<std::vector<TrackerIssueAttachment>, TrackerError>
    ListIssueAttachments(const std::string& /*issueKey*/) {
        return Result<std::vector<TrackerIssueAttachment>, TrackerError>::Err(
            TrackerErrorInvalidRequest("ListIssueAttachments is not supported by this backend."));
    }

    virtual TrackerError AddIssueToSprint(const std::string& /*issueKey*/, const std::string& /*sprintId*/) {
        return TrackerErrorInvalidRequest("AddIssueToSprint is not supported by this backend.");
    }

    /// How many issues one BulkUpdateField call takes for this field and value. Memory only, so it is safe on the UI
    /// thread. The default says that there is no bulk request.
    virtual TrackerBulkLimits BulkFieldEditLimits(const TrackerField& /*field*/,
                                                  const std::vector<std::string>& /*values*/) const {
        return TrackerBulkLimits();
    }

    /// Set-replace one field to the same value on many issues with one request. `payload` is what BuildFieldPayload
    /// made. Exactly one result per id, in order. The write is sent at most once; when its answer is missing, the
    /// client reads the issues back itself, from the account it wrote to. `shouldStop` ends every wait and is checked
    /// before the write. Worker threads only.
    virtual std::vector<TrackerBulkRowResult> BulkUpdateField(const TrackerField& /*field*/,
                                                              const std::vector<std::string>& /*values*/,
                                                              const nlohmann::json& /*payload*/,
                                                              const std::vector<std::string>& issueIds,
                                                              const std::function<bool()>& /*shouldStop*/) {
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied,
                                   TrackerErrorInvalidRequest("Bulk edits are not supported by this backend."));
    }
};
