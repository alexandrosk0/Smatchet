#ifndef SMATCHET_ISSUE_CREATE_PIPELINE_H
#define SMATCHET_ISSUE_CREATE_PIPELINE_H

#include "IssueDraft.h"
#include "StagedCopyLeases.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"

// Fan-in Phase 2 (docs/plans/appcontroller-fan-in.md): json_fwd, not json.hpp — this header names
// nlohmann::json only as `nlohmann::json& outFields` in the BuildFieldsPayload decl (L43, by-ref).
// It is reached by AppController.h's includers (AppController.h includes IssueCreatePipeline.h), so
// the full-json door is closed here; the .cpp that defines BuildFieldsPayload includes json.hpp.
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class ITrackerIssueMutations;
class ISyncCache;

/// A staged file the pipeline did not upload although the issue exists: the caller queues it as an
/// attachment upload (plan input-ux-w3-attachments-drop-paste, contract 4).
struct AttachmentUploadLeftover {
    StagedAttachment Attachment;
    TrackerError Error;
    /// When the failed upload was started (0: it was not). The check for a file that landed although its reply was
    /// lost looks from here, so it must never be a later time.
    std::int64_t StartedAtSec = 0;
};

/// A field that is sent after the issue exists (its status, or one of its sprints) and that the tracker did not take.
struct FieldStepFailure {
    std::string FieldId;
    std::string FieldName;  // for the user; the id when the catalog has no name
    std::string Value;      // as the draft holds it
    std::string ShownValue; // for the user: an option's name in place of its id
    TrackerError Error;
    /// What the offline queue sends again (OfflineQueueService::QueueFieldEditOffline). Empty when the value could not
    /// be turned into a request, so there is nothing to retry.
    std::string FieldsPayloadJson;
    /// On an update of an issue the cache holds: the value it had, so a late resend asks before it overwrites a change
    /// made meanwhile. A new issue has none.
    bool HasOriginalValue = false;
    std::string OriginalValue;
    bool Kept = false; ///< it has a row in the offline queue, so nothing has to be kept for it again
};

/**
 * Outcome of a single IssueCreatePipeline::Run call.
 */
struct IssueCreateResult {
    bool Ok = false;
    std::string IssueKey; // populated on success
    std::string Error;    // single-line summary
    /// The backend's error kind was retryable (TrackerError::IsRetryable: transport, rate limit, 5xx),
    /// classified where the pipeline flattens it (N12 item 13b). Validation / payload-build failures
    /// and the "created, key unknown" shape keep false.
    bool ErrorTransient = false;
    /// The client held the update of an existing issue back (TrackerError::WaitsForSetup) and sent nothing: a queued
    /// row stays queued and spends no attempt.
    bool ErrorWaits = false;
    /// Sending the draft again could create the issue twice: the create request went out and the tracker
    /// may have applied it — a timeout or 5xx, a success status whose body could not be used, or "created,
    /// key unknown" (TrackerError::ProvablyNotApplied is false). False for a failure before the send, an
    /// explicit rejection, and an update (which replays as a set-replace).
    bool ReplayMayDuplicate = false;
    std::vector<std::string> MissingFieldIds;                            // populated when validation failed
    std::vector<std::pair<std::string, std::string>> AttachmentFailures; // path -> reason
    /// Files not uploaded although the issue exists. Two kinds are reported through AttachmentFailures only,
    /// never here: every file when the backend has no attachment support (a queued upload could never
    /// succeed), and each file past `attachment_upload_max_files` (a queued upload would bypass the cap).
    std::vector<AttachmentUploadLeftover> AttachmentLeftovers;
    /// Staged ids of the files that were uploaded; the caller removes their staged copies.
    std::vector<std::string> UploadedStagedIds;
    /// How many of the files in AttachmentFailures wait in the offline queue to be sent
    /// (OfflineQueueService::RunLiveCreate queues them); AttachmentFailureSummary says so.
    std::size_t AttachmentsQueued = 0;
    /// Fields the created or updated issue is still without. They do not flip `Ok`.
    std::vector<FieldStepFailure> FieldFailures;
    /// How many of FieldFailures wait in the offline queue to be sent (OfflineQueueService queues them).
    std::size_t FieldsQueued = 0;
    /// How many are in the queue's failed list: refused while an offline create was replayed.
    std::size_t FieldsInFailedList = 0;
    /** On create: new row. On update: merged ticket written to SQLite when cache is non-null. */
    CachedTicket SeededTicket;
    /// > 0 when the tracker could not be reached and the draft was saved to the offline queue instead
    /// (AppController::CreateOrQueueIssueAsync, Quality Pillar 6): the queue row that creates it on reconnect.
    std::int64_t QueuedOfflineId = 0;
    /// The create's task never ran (the app is quitting, or no worker could start): nothing was sent or queued.
    bool NotStarted = false;
    /// The draft was not sent and, once queued, waits for a change of the settings and not for the tracker: until they
    /// hold the API key it was made with (HeldForAccount), or name its tracker site (HeldForSite).
    bool HeldForAccount = false;
    bool HeldForSite = false;
    /// The account the draft was submitted with (IssueDraft::QueuedAccount), for a caller that queues it afterwards.
    std::string QueuedAccount;
    /// On a failed live create: keeps the draft's staged copies from being deleted by the replay of another row that
    /// shares them, until the caller has queued the draft or dropped the result (OfflineQueueService::RunLiveCreate).
    smatchet::staging::StagedCopyLeases::Lease StagedLease;
};

/// True when a failed create / update may go to the offline queue: the failure is retryable and sending
/// the draft again cannot duplicate the issue. A rejection the user must fix is reported instead.
inline bool IsOfflineQueueableFailure(const IssueCreateResult& result) {
    return !result.Ok && result.ErrorTransient && !result.ReplayMayDuplicate;
}

/// True when a failed create may nonetheless have created the issue (ReplayMayDuplicate), transient or not.
/// It is neither queued nor resent automatically: the user checks the tracker first.
inline bool IsAmbiguousCreateFailure(const IssueCreateResult& result) {
    return !result.Ok && result.ReplayMayDuplicate;
}

/// One line for a created issue whose attachments did not all upload: "N attachment(s) not uploaded: <file
/// name>: <reason>". Only the first failure is named, by its sanitized file name (never the full local path; a
/// file with no path is named by its staged id),
/// and the reason is capped, so the line fits a status cell and is safe to keep in the audit trail. Empty when
/// nothing failed.
std::string AttachmentFailureSummary(const IssueCreateResult& result);

/// True when the issue exists but a field or a file did not reach it.
inline bool HasPartialFailure(const IssueCreateResult& result) {
    return !result.FieldFailures.empty() || !result.AttachmentFailures.empty();
}

/// One line for such an issue: "N field(s) not set: Status (Done): <reason>", then AttachmentFailureSummary. Only the
/// first field is named, its value and reason capped. Empty when nothing failed.
std::string PartialFailureSummary(const IssueCreateResult& result);

/// Shown with an ambiguous create failure (IsAmbiguousCreateFailure).
constexpr const char* kAmbiguousCreateHint =
    "The issue may have been created; check the tracker before sending it again.";

/// The failed-creates reason of a replayed create that may have landed. The Offline Queue panel's
/// ordinary retry skips such rows; only an explicit "not on the tracker" action sends them again.
constexpr const char* kAmbiguousCreateReason = "ambiguous_create";

/**
 * Reusable create/update flow: validate draft -> build Jira payload -> POST (create) or PUT
 * (when `IssueDraft::ExistingIssueKey` or legacy `FieldValues["key"]` is set) -> attach -> seed cache.
 *
 * Intentionally decoupled from AppController so the same logic can back the
 * single-draft "Create" button, bulk CSV/JSON/TSV import, clipboard paste,
 * and offline-queue replay.
 */
namespace IssueCreatePipeline {

/**
 * Convert a validated draft into a Jira `fields` payload (same shape
 * POST /rest/api/3/issue expects under the "fields" key). Does NOT include
 * sprint assignments - those must be applied after create via AddIssueToSprint.
 */
bool BuildFieldsPayload(const IssueDraft& draft, const std::vector<TrackerField>& catalog, nlohmann::json& outFields,
                        std::string& outError);

/**
 * Seed a CachedTicket from a draft so the grid can display the new row
 * immediately without waiting for the next Jira sync. `issueKey` may be empty
 * for pending-offline rows (we mark them with a synthetic `__pending__` id).
 */
CachedTicket SeedCachedTicketFromDraft(const IssueDraft& draft, const std::vector<TrackerField>& catalog,
                                       const std::string& issueKey);

/**
 * Execute the full flow. `cache` may be null (no seeding). `cacheBackendKey` is the
 * backend-key namespace every cache read/write is scoped to (multi-grid Slice 1b —
 * `ConfigManager::NormalizeViewsBackendKey` output; ignored when `cache` is null).
 * Attachment failures do NOT flip `Ok` to false when the issue was created - they are
 * reported in `AttachmentFailures` so callers can choose to retry or warn.
 *
 * `mayUpload`, when set, is asked before each attachment upload; once it says no, the remaining files are
 * reported as leftovers that were never sent.
 */
IssueCreateResult Run(ITrackerIssueMutations& client, ISyncCache* cache, const std::string& cacheBackendKey,
                      const IssueDraft& draft, const RequiredFieldSet& required,
                      const std::vector<TrackerField>& catalog,
                      const std::function<bool()>& mayUpload = std::function<bool()>());

} // namespace IssueCreatePipeline

#endif
