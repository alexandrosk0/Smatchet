#pragma once

// PendingActionPolicyPure — the decisions behind the pending-action queue (Quality Pillar 6) that
// keep an offline action exactly-once: which state a failed send leaves it in, whether an
// interrupted comment already reached the tracker, and each kind's payload shape. Pure: no I/O,
// no Logger.h, no SQLite (the doctest rig links it bare).

#include "ITrackerCollaboration.h" // TrackerIssueComment
#include "PendingActionTypes.h"
#include "Tracker/TrackerAttachmentTypes.h"
#include "TrackerError.h"

#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace pendingaction {

/// How long before its queued time a matching tracker comment still counts as the queued one
/// (clock skew, and a send that landed just before the queue recorded it).
constexpr std::int64_t kCommentDedupeWindowSec = 300;

/// How long a `sending` claim is honoured for a send with this overall tracker timeout: the request, one retry and
/// slack for the outcome write, clamped to [120 s, kMaxSendingClaimLeaseSec].
std::int64_t SendingClaimLeaseSec(std::int64_t trackerOverallTimeoutMs);

/// The same for an attachment upload, which has its own, longer timeout: the upload (sent once) on top of the lease
/// above, which covers the requests around it. Clamped to kMaxSendingClaimLeaseSec: the largest upload timeout (900 s)
/// fits with a tracker timeout up to 150 s; beyond that the clamp leaves less slack around the upload. Too short a
/// lease would let a second Smatchet upload the file again while this one is still sending it.
std::int64_t AttachmentClaimLeaseSec(std::int64_t uploadTimeoutMs, std::int64_t trackerOverallTimeoutMs);

/// True when `record` is `sending`, was claimed by another process (not this connection's token) and its claim is still
/// inside `leaseSec`: that process is sending it right now, so this one must not touch it. A clock that moved
/// backwards counts the claim as live only inside the same window (the age is taken as an absolute value).
bool IsForeignLiveClaim(const PendingActionRecord& record, std::int64_t nowSec, std::int64_t leaseSec);

/// The state a failed send leaves the action in. "" when the failure is final (the tracker
/// rejected it, or its answer to the send could not be read). kPending when the tracker certainly did not act on it
/// (TrackerError::ProvablyNotApplied: never sent, or rate limited), and for a watch in any retryable
/// case (watching twice is harmless), and when the client does not know yet where to send it
/// (TrackerError::WaitsForSetup). kAmbiguous when it may have acted: a timeout, a 5xx or a temporary
/// redirect after the request went out.
const char* StateAfterFailedSend(PendingActionKind kind, const TrackerError& error);

/// The state an ambiguous comment is left in when the check for it on the tracker fails. A failed
/// check is never the tracker refusing the comment, so it stays kAmbiguous (checked again next pass,
/// until the attempt cap) for any failure — transport, 5xx, 429, an unreadable page. "" (final) only
/// when the check proves the comment can never be resolved: no access (Auth), the issue is gone
/// (NotFound), or the request itself is invalid (unless TrackerError::WaitsForSetup: that check was never made).
const char* StateAfterFailedDedupeCheck(const TrackerError& error);

/// Comment text reduced to what survives a Markdown → tracker format → Markdown round trip: ASCII
/// letters and digits, lower-cased, plus every non-ASCII byte. Formatting, punctuation and
/// whitespace drop out.
std::string NormalizeCommentForDedupe(const std::string& text);

/// True when `fetched` holds a comment created no earlier than kCommentDedupeWindowSec before
/// `queuedAtSec` whose text matches `body` (NormalizeCommentForDedupe, each mention token read as the person's name
/// or as their id, and a Linear profile address read as `@name`; a body with no letters or
/// digits compares its trimmed, CRLF-normalized text) — an ambiguous send that did land.
bool CommentAlreadyPosted(const std::vector<TrackerIssueComment>& fetched, const std::string& body,
                          std::int64_t queuedAtSec);

/// The CommentAdd payload: {"body": <Markdown text>, "created": <epoch seconds when queued>}, plus
/// "awaitStaged": [<staged id>...] when the comment must wait for queued attachment uploads.
std::string BuildCommentActionPayload(const std::string& body, std::int64_t createdAtSec,
                                      const std::vector<std::string>& awaitStagedIds = std::vector<std::string>());

/// Inverse of BuildCommentActionPayload (bounded parse). False when malformed or the body is empty.
bool ParseCommentActionPayload(const std::string& json, std::string& outBody, std::int64_t& outCreatedAtSec);

/// `payloadJson` (any kind's payload) with the account it was queued for (cache_keys::QueuedAccountMark) added, and
/// that mark read back: empty when there is none. An empty mark or a malformed payload is returned unchanged.
std::string WithQueuedAccount(const std::string& payloadJson, const std::string& mark);
std::string QueuedAccountOf(const std::string& payloadJson);

/// The WorklogAdd payload: the ITrackerCollaboration::AddWorklog arguments.
struct WorklogActionPayload {
    std::string TimeSpent; ///< e.g. "2h 30m"; required
    std::string TimeRemaining;
    std::string AdjustEstimate; ///< "auto", "new", …; "" leaves the estimate alone
    std::string Description;
    std::string Started; ///< Jira date-time, e.g. "2026-09-27T10:00:00.000+0200"
};

/// {"timeSpent", "timeRemaining", "adjustEstimate", "description", "started"}.
std::string BuildWorklogActionPayload(const WorklogActionPayload& worklog);

/// Inverse of BuildWorklogActionPayload (bounded parse). False when malformed or timeSpent is empty.
bool ParseWorklogActionPayload(const std::string& json, WorklogActionPayload& out);

/// The staged ids a CommentAdd payload waits for (empty when it waits for none). False when the payload is
/// malformed or an id is not a staged id.
bool ParseCommentAwaitStaged(const std::string& json, std::vector<std::string>& outIds);

/// True while one of `awaitIds` still has an attachment row of `backendKey` in `liveRows` that may yet be
/// uploaded (pending, sending or ambiguous). A file that needs review, failed or left the queue does not
/// hold the comment.
bool CommentWaitsForAttachments(const std::vector<std::string>& awaitIds,
                                const std::vector<PendingActionRecord>& liveRows, const std::string& backendKey);

/// The AttachmentAdd payload. It names the staged copy by id, never by path, and carries the size and
/// SHA-256 recorded when the file was queued, so replay does not have to trust staged.json.
struct AttachmentActionPayload {
    std::string StagedId;
    std::string FileName;
    std::uint64_t SizeBytes = 0;
    std::string Sha256; ///< 64 lowercase hex digits
    std::int64_t CreatedAtSec = 0;
};

/// {"stagedId", "fileName", "size", "sha256", "created"}.
std::string BuildAttachmentActionPayload(const AttachmentActionPayload& attachment);

/// Inverse of BuildAttachmentActionPayload (bounded parse). False when malformed, or when the staged id,
/// the file name, the size or the SHA-256 is missing or not well-formed.
bool ParseAttachmentActionPayload(const std::string& json, AttachmentActionPayload& out);

/// True when `listed` holds an attachment with the same file name and size, created no earlier than
/// kCommentDedupeWindowSec before the upload was queued: an ambiguous upload that did land.
bool AttachmentAlreadyUploaded(const std::vector<TrackerIssueAttachment>& listed,
                               const AttachmentActionPayload& attachment);

/// The WatchAdd payload: watching takes no arguments.
constexpr const char* kWatchActionPayload = "{}";

} // namespace pendingaction
} // namespace smatchet
