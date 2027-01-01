#pragma once
#include "PendingActionTypes.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// POD types shared between the SQLite-backed cache (`LocalCacheManager`) and callers
// that only consume the cached payload — IssueDraft, IssueCreatePipeline, the offline
// queue services, tracker UI editors, etc. Lifted into their own SQLite-free header so
// downstream test targets that touch the PODs without exercising the cache class can
// skip the SQLiteCpp link. `LocalCacheManager.h` re-includes this file so existing
// users see no API change.

/// `CachedTicket::fieldRichValues` key of the structured comment thread: a JSON array written by
/// smatchet::tracker::SerializeCommentThread (Tracker/CommentBlobFormatPure.h). The comments modal
/// shows it while the tracker is unreachable (Quality Pillar 6).
constexpr const char* kCommentThreadRichKey = "comment_thread";

struct CachedTicket {
    std::string id;
    std::unordered_map<std::string, std::string> fieldValues;
    /// Original rich-content payload for fields that round-trip through ADF/HTML — keyed by the
    /// same field id as `fieldValues`. Populated by `JiraIssueSearch` (ADF JSON-stringified) and
    /// `PlaneClient` (description_html). Used by the long-text modal editor to seed Markdown
    /// fidelity and avoid silent format loss when an unedited field is later re-saved. See
    /// docs/plans/rich-text-editing-v2-remaining.md.
    std::unordered_map<std::string, std::string> fieldRichValues;

    /// The pane (and tracker) a Ticket handed to Lua came from — set only on the copies Lua receives
    /// (smatchet.get_ticket / get_active_tickets / an automation pass), so a script that keeps a Ticket
    /// edits it on its own tracker even after focus moves. Runtime-only: empty everywhere else and never
    /// persisted in the cache.
    PendingActionTarget EditTarget;

    /// The tracker names a parent that could not be read this time, so `parent` is left out: a saved one still counts
    /// (sync::CarryForwardParent). Left out without this flag, `parent` says what it says on that tracker; on Jira that
    /// there is none. Runtime-only: never persisted in the cache.
    bool ParentNotRead = false;

    std::string GetFieldValue(const std::string& key) const {
        const auto it = fieldValues.find(key);
        return (it != fieldValues.end()) ? it->second : std::string();
    }

    /// Zero-copy view of a field value (a stable reference to the stored string, or a static
    /// empty string when absent). Use on hot read paths — e.g. the grid sort comparator, which
    /// runs O(n log n) per sort — to avoid the per-call std::string copy GetFieldValue() makes.
    /// The reference is valid until the ticket (or its fieldValues entry) is mutated/destroyed.
    /// (memory-budget-and-lifetime-hardening § Phase 5 pull-forward.)
    const std::string& GetFieldValueRef(const std::string& key) const {
        static const std::string kEmpty;
        const auto it = fieldValues.find(key);
        return (it != fieldValues.end()) ? it->second : kEmpty;
    }

    std::string GetFieldRichValue(const std::string& key) const {
        const auto it = fieldRichValues.find(key);
        return (it != fieldRichValues.end()) ? it->second : std::string();
    }
};

/// True when a row of `rows` has a parent that could not be read.
inline bool AnyParentNotRead(const std::vector<CachedTicket>& rows) {
    return std::any_of(rows.begin(), rows.end(), [](const CachedTicket& row) { return row.ParentNotRead; });
}

/**
 * Offline-queued issue create. `Payload` is the JSON-serialized IssueDraft
 * (see IssueDraftHelpers::ToJson). `Attempts` is bumped on each replay to
 * enforce a retry cap, and `LastError` shows the most recent failure reason
 * (surfaced in the UI so the user can decide to retry / drop).
 */
struct PendingCreate {
    std::int64_t Id = 0;
    std::string Payload;
    /// Backend namespace this create was queued against (NormalizeViewsBackendKey output —
    /// multi-grid Slice 1c, ADR-0018 decision 4). Stamped at enqueue from the queuing context;
    /// replay is strict equality against the replaying context's key. Empty only on a
    /// corrupt/hand-edited DB (the one-time stamp migration backfills legacy rows).
    std::string BackendKey;
    int Attempts = 0;
    std::string LastError;
    std::int64_t CreatedAtEpochSec = 0;
    /// When the row was claimed for a send (ISyncCache::ClaimPendingCreate); 0 while it is not. A claimed row was
    /// sent, or is being sent, and nobody stored the outcome: it is never sent again on its own (#2892).
    std::int64_t ClaimedAtEpochSec = 0;
    /// True when this cache connection made the claim. Another connection is another process, or an earlier run.
    bool ClaimIsOwn = false;
};

/**
 * Offline-queued issue field update. `FieldsPayloadJson` is the JSON object Jira expects under
 * `fields` in PUT /rest/api/2/issue/{key} (i.e. only the inner field map, not wrapped).
 */
struct PendingFieldEditRecord {
    std::int64_t Id = 0;
    std::string IssueKey;
    std::string FieldId;
    std::string FieldsPayloadJson;
    /// Backend namespace this edit was queued against (multi-grid Slice 1c, ADR-0018 decision
    /// 4). Same contract as PendingCreate::BackendKey: stamped at enqueue, strict-equality
    /// replay match, legacy rows backfilled by the one-time stamp migration.
    std::string BackendKey;
    /// The account the edit was made with (cache_keys::QueuedAccountMark). Empty except on Linear, where it is also
    /// empty for an edit queued before accounts were recorded.
    std::string QueuedAccount;
    /// Original rich-content payload (ADF JSON or HTML) at edit-open time. Used by
    /// `TickOfflineFieldEdits` to perform a 3-way merge with the current server content
    /// before replaying (base=this, mine=FieldsPayloadJson, theirs=server). Empty for
    /// non-ADF fields and edits queued before this field was introduced.
    std::string OriginalRichValue;
    /// Original scalar DISPLAY value (CachedTicket::GetFieldValue) the edit was made from — the
    /// scalar twin of OriginalRichValue. Used by `TickOfflineFieldEdits` to detect a concurrent
    /// server change for non-rich fields (base=this vs theirs=re-fetched display) via
    /// OfflineFieldConflictPolicy::ServerMovedFromBase. Empty for rich fields and for edits
    /// queued before this column existed (legacy rows keep last-write-wins). See ADR-0016.
    std::string OriginalValue;
    /// True when a scalar base was CAPTURED at queue time — independent of whether that base was
    /// blank. Conflict detection keys on this PRESENCE flag (not OriginalValue.empty()) so a
    /// genuinely blank-but-captured base is still conflict-checked. False for rich fields and for
    /// legacy rows queued before this column existed (those keep last-write-wins). See ADR-0016.
    bool HasOriginalValue = false;
    /// True when this edit was already on its way to the tracker when the app saved it (Android suspend), so the
    /// tracker may hold it. `SentDisplayValue` is what the tracker then shows; blank means the edit cleared the
    /// field. Replay drops the row when the tracker shows it (ADR-0016, amendment of 2026-12-31).
    bool HasSentDisplayValue = false;
    std::string SentDisplayValue;
    /// True when the offline-replay conflict gate (rich 3-way merge OR scalar 2-way compare OR
    /// an unverifiable re-fetch) suspended this row. The record stays in the queue and is not
    /// retried until the user resolves via the conflict UI.
    bool HasMergeConflict = false;
    /// JSON blob populated when HasMergeConflict is true. Top-level `kind` ∈ {text, scalar,
    /// unverified} selects the conflict category (absent = legacy rich "text"); the rich `text`
    /// shape additionally carries `richKind` ∈ {adf, html, markdown} for reconversion. See ADR-0016 /
    /// docs/plans/rich-text-editing-v2-remaining.md.
    std::string ConflictContextJson;
    int Attempts = 0;
    std::string LastError;
    std::int64_t CreatedAtEpochSec = 0;
};

struct DeadPendingFieldEdit {
    std::int64_t DeadId = 0;
    std::int64_t OriginalId = 0;
    std::string IssueKey;
    std::string FieldId;
    std::string FieldsPayloadJson;
    /// Backend namespace carried over from the archived pending row (multi-grid Slice 1c) so
    /// the dead-letter UI can attribute the row and a restore re-queues under the same backend.
    std::string BackendKey;
    int Attempts = 0;
    std::string LastError;
    std::int64_t CreatedAtEpochSec = 0;
    std::int64_t ArchivedAtEpochSec = 0;
    std::string TerminalReason;
};

struct DeadPendingCreate {
    /** Primary key in `pending_creates_dead` (unique per archived row). */
    std::int64_t DeadId = 0;
    std::int64_t OriginalId = 0;
    std::string Payload;
    /// Backend namespace carried over from the archived pending row (multi-grid Slice 1c) so
    /// the dead-letter UI can attribute the row and a restore re-queues under the same backend.
    std::string BackendKey;
    int Attempts = 0;
    std::string LastError;
    std::int64_t CreatedAtEpochSec = 0;
    std::int64_t ArchivedAtEpochSec = 0;
    std::string TerminalReason;
};

/// The offline create and field-edit queues as last read by a worker (OfflineQueueService::Snapshot). The UI
/// thread reads this instead of SQLite (Quality Pillar 2).
struct OfflineQueueSnapshot {
    std::vector<PendingCreate> PendingCreates;
    std::vector<DeadPendingCreate> DeadCreates;
    std::vector<PendingFieldEditRecord> PendingEdits;
    std::vector<DeadPendingFieldEdit> DeadEdits;
};
