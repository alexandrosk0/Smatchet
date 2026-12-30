#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CachedTicketTypes.h"
#include "PendingActionTypes.h"
#include "TicketSyncMeta.h"

/// The three offline queues, for the operations that work the same way on each.
enum class SyncQueue { Creates, FieldEdits, Actions };

/// What ISyncCache::ReassignPendingRow compares and writes: where a queued row belongs and what it sends.
struct PendingRowAccount {
    std::string BackendKey;
    /// The account mark of a field edit. A create or an action carries its mark inside Payload; leave it empty there.
    std::string Account;
    std::string Payload;
};

/// The terminal reason of a row the user discarded whose Undo may still be on offer. It marks the row in the
/// dead-letter table, so it is never confused with a failed send of the same row.
constexpr const char* kDiscardedByUserReason = "discarded";

/** ISyncCache — the sync/replay-facing surface of the local cache (ADR-0020).
 *
 * The slice of `LocalCacheManager` that `TicketSyncService`, `OfflineQueueService`, and the
 * offline-replay path of `IssueCreatePipeline` consume: cached tickets, the pending-create /
 * pending-field-edit queues, their dead-letter twins, and the `cache_meta` flags. It is NOT
 * the whole local cache — AI chat history and the one-time schema migrations stay concrete-only
 * on `LocalCacheManager` and are deliberately off this interface (see
 * `Source/Core/src/Persistence/CONTEXT.md`).
 *
 * `LocalCacheManager` implements this in production; `tests/support/FakeSyncCache.h` is an
 * in-memory implementation so the service tests run without SQLite. SQLite-free by construction
 * (includes only the rank-0 row headers `CachedTicketTypes.h` / `PendingActionTypes.h`); compiles in both
 * the GL/standalone and DX12 targets.
 */
class ISyncCache {
  public:
    virtual ~ISyncCache() = default;

    // --- Tickets (namespaced by backendKey — multi-grid Slice 1b, ADR-0018) ---
    virtual void SaveTicket(const std::string& backendKey, const CachedTicket& ticket) = 0;
    virtual void SaveTickets(const std::string& backendKey, const std::vector<CachedTicket>& tickets) = 0;
    virtual bool TryGetTicket(const std::string& backendKey, const std::string& ticketId, CachedTicket& out) = 0;
    virtual void DeleteTicket(const std::string& backendKey, const std::string& ticketId) = 0;
    virtual std::vector<CachedTicket> GetAllTickets(const std::string& backendKey) = 0;
    virtual std::vector<std::string> GetAllTicketIds(const std::string& backendKey) = 0;

    // --- Delta-sync metadata (docs/plans/active/delta-sync.md § Phases (phase 2)) ----------
    // The tracker version each cached row was fetched at. Non-pure with conservative defaults, so an
    // implementation that does not store it (a fake, a future backend) simply reports "unknown" and the
    // sync falls back to a full fetch.

    /// Meta of every row under `backendKey` that has one, by ticket id. Default: none (all unknown).
    virtual std::unordered_map<std::string, TicketSyncMeta> GetTicketSyncMeta(const std::string& backendKey) {
        (void)backendKey;
        return {};
    }
    /// SaveTickets plus the meta of each row in one transaction. `metas` is parallel to `tickets`
    /// (a missing or empty-`RemoteUpdated` entry stores no meta and clears any old one). When a row is
    /// saved over a cached row at the SAME `RemoteUpdated`, the two are merged (MergeSameVersionRow) and
    /// the stored field list becomes the union. A row provably OLDER than the stored one is skipped (a late or
    /// reordered save never rolls it back) unless `overwriteOlder` is set - a Full sync is authoritative and
    /// repairs a stored stamp that is ahead of the tracker. A stored stamp more than a day in the future is
    /// unknown and never blocks. Default: saves the rows and drops the meta.
    virtual void SaveTicketsWithSyncMeta(const std::string& backendKey, const std::vector<CachedTicket>& tickets,
                                         const std::vector<TicketSyncMeta>& metas, bool overwriteOlder = false) {
        (void)metas;
        (void)overwriteOlder;
        SaveTickets(backendKey, tickets);
    }
    /// The rows for `ids` that exist under `backendKey`: missing ids are skipped, a repeated id is returned once, and
    /// the rows follow the order of each id's first occurrence in `ids`.
    virtual std::vector<CachedTicket> GetTicketsByIds(const std::string& backendKey,
                                                      const std::vector<std::string>& ids) {
        std::vector<CachedTicket> rows;
        rows.reserve(ids.size());
        std::unordered_set<std::string> seen;
        seen.reserve(ids.size());
        for (const std::string& id : ids) {
            if (!seen.insert(id).second) {
                continue;
            }
            CachedTicket row;
            if (TryGetTicket(backendKey, id, row)) {
                rows.push_back(std::move(row));
            }
        }
        return rows;
    }
    /// DeleteTicket for each of `ids` (rows, field values and meta), in bounded transactions where the
    /// implementation can (LocalCacheManager: 500 tickets each, so a large set never holds its connection long).
    virtual void DeleteTickets(const std::string& backendKey, const std::vector<std::string>& ids) {
        for (const std::string& id : ids) {
            DeleteTicket(backendKey, id);
        }
    }

    /// The tracker listed these cached issues at `nowSec`: each stays cached for 30 days from then, whichever view asks
    /// (#3169). Ids that are not cached are ignored. Worker threads. Default: nothing, for a cache that keeps its rows.
    virtual void MarkTicketsSeen(const std::string& backendKey, const std::vector<std::string>& ids,
                                 std::int64_t nowSec) {
        (void)backendKey;
        (void)ids;
        (void)nowSec;
    }

    // --- Pending creates ---
    virtual std::int64_t EnqueuePendingCreate(const std::string& backendKey, const std::string& payload) = 0;
    virtual std::vector<PendingCreate> LoadPendingCreates() = 0;
    /// Leaves the claim as it is; ReleasePendingCreate is the write that ends one.
    virtual void UpdatePendingCreate(std::int64_t id, int attempts, const std::string& lastError) = 0;
    /// Marks the row as being sent, in one statement, before the create request goes out. False when the row is gone
    /// or already claimed: the caller must then not send it. The claim ends with ReleasePendingCreate, or with the row.
    virtual bool ClaimPendingCreate(std::int64_t id) = 0;
    /// Ends the claim of a row whose create provably did not land, so that a later pass sends it again.
    virtual void ReleasePendingCreate(std::int64_t id, int attempts, const std::string& lastError) = 0;
    /// The queue deletes below return whether a row was removed.
    virtual bool DeletePendingCreate(std::int64_t id) = 0;
    /// The user's delete: like DeletePendingCreate, but it leaves a row whose create is being sent (claimed less than
    /// kMaxSendingClaimLeaseSec ago) alone and returns false, in one statement.
    virtual bool DiscardPendingCreate(std::int64_t id) = 0;
    virtual void ArchivePendingCreate(std::int64_t id, const std::string& terminalReason,
                                      const std::string& terminalError) = 0;
    virtual void UpdatePendingCreatePayload(std::int64_t id, const std::string& payload) = 0;
    virtual std::vector<DeadPendingCreate> LoadDeadPendingCreates() = 0;
    virtual std::size_t GetDeadPendingCreateCount() = 0;
    virtual bool RestoreDeadPendingCreate(std::int64_t originalPendingId) = 0;
    /// Delete these failed creates in one transaction: all of them, or (on a throw) none. Returns the ids that had a
    /// row.
    virtual std::vector<std::int64_t> DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) = 0;

    // --- Pending field edits ---
    /// Queues `edit` and returns its row id. Id, Attempts, LastError, CreatedAtEpochSec and the conflict fields are
    /// set by the queue.
    virtual std::int64_t AddPendingFieldEdit(const PendingFieldEditRecord& edit) = 0;
    /// AddPendingFieldEdit from its parts.
    std::int64_t EnqueuePendingFieldEdit(const std::string& backendKey, const std::string& issueKey,
                                         const std::string& fieldId, const std::string& fieldsPayloadJson,
                                         const std::string& originalRichValue = std::string(),
                                         const std::string& originalValue = std::string(),
                                         bool hasOriginalValue = false,
                                         const std::string& queuedAccount = std::string()) {
        PendingFieldEditRecord edit;
        edit.BackendKey = backendKey;
        edit.IssueKey = issueKey;
        edit.FieldId = fieldId;
        edit.FieldsPayloadJson = fieldsPayloadJson;
        edit.OriginalRichValue = originalRichValue;
        edit.OriginalValue = originalValue;
        edit.HasOriginalValue = hasOriginalValue;
        edit.QueuedAccount = queuedAccount;
        return AddPendingFieldEdit(edit);
    }
    virtual std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() = 0;
    virtual void UpdatePendingFieldEdit(std::int64_t id, int attempts, const std::string& lastError) = 0;
    virtual bool DeletePendingFieldEdit(std::int64_t id) = 0;
    virtual void MarkFieldEditConflict(std::int64_t id, const std::string& contextJson) = 0;
    virtual void ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedPayloadJson) = 0;
    virtual void ArchivePendingFieldEdit(std::int64_t id, const std::string& terminalReason,
                                         const std::string& terminalError) = 0;
    virtual std::vector<DeadPendingFieldEdit> LoadDeadPendingFieldEdits() = 0;
    virtual bool RestoreDeadPendingFieldEdit(std::int64_t originalPendingId) = 0;
    /// Like DeleteDeadPendingCreates.
    virtual std::vector<std::int64_t> DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) = 0;

    // --- cache_meta flags (idempotent, set-once) ---
    virtual bool HasCacheMetaFlag(const std::string& key) = 0;
    virtual void SetCacheMetaFlag(const std::string& key) = 0;

    // --- Pending actions (comments / worklogs / watch; Quality Pillar 6) ------------------
    // One queue keyed by `kind` (PendingActionTypes.h), FIFO by id, rows namespaced by backend
    // key like the other queues. Failures throw (callers wrap), matching the field-edit methods.
    virtual std::int64_t EnqueuePendingAction(const std::string& backendKey, const std::string& kind,
                                              const std::string& issueKey, const std::string& payloadJson,
                                              const std::string& state) = 0;
    virtual std::vector<PendingActionRecord> LoadPendingActions() = 0;
    virtual void UpdatePendingAction(std::int64_t id, const std::string& state, int attempts,
                                     const std::string& lastError) = 0;
    /// Compare-and-set: updates the row only while its state is still `fromState`. False when the row
    /// is gone (discarded) or has moved to another state, so a caller acting on an older copy of the
    /// row never overrides what happened to it since.
    virtual bool TransitionPendingAction(std::int64_t id, const std::string& fromState, const std::string& toState,
                                         int attempts, const std::string& lastError) = 0;
    /// Takes over a `sending` row whose claim has run out: moves it to a fresh `sending` claim by this connection, but
    /// only while the row is still `sending` with the claim this caller read (`staleClaimedAtEpochSec`). A plain
    /// compare-and-set on the state cannot do this (`sending` to `sending` always matches), so two processes that both
    /// read the same expired claim would both win and both send. Exactly one caller gets true. False when the row is
    /// gone, moved on, or was re-claimed since.
    virtual bool TakeOverPendingActionClaim(std::int64_t id, std::int64_t staleClaimedAtEpochSec, int attempts,
                                            const std::string& lastError) = 0;
    virtual void DeletePendingAction(std::int64_t id) = 0;
    /// Move the row to the dead-letter table, keeping its state; `terminalError` (when non-empty)
    /// replaces its last error.
    virtual void ArchivePendingAction(std::int64_t id, const std::string& terminalReason,
                                      const std::string& terminalError) = 0;
    /// Newest first (archived_at DESC, dead_id DESC).
    virtual std::vector<DeadPendingAction> LoadDeadPendingActions() = 0;
    /// Re-queue the newest dead row of `originalId` under its original backend key and state
    /// (attempts reset to 0). A `sending` row comes back as claimed when it was archived, like UndoDiscardedRow's.
    /// False when there is none.
    virtual bool RestoreDeadPendingAction(std::int64_t originalId) = 0;
    virtual void DeleteDeadPendingAction(std::int64_t deadId) = 0;

    // --- Discard with Undo, on any of the queues (Sync/QueuedRowDiscards.h) ----------------
    // A send that was under way when the row was discarded still settles it: a DeletePending* of the row (it was
    // sent) also deletes the discarded copy, and an ArchivePending* (it failed for good, or may have landed) turns
    // the copy into an ordinary dead letter. Either way UndoDiscardedRow then finds nothing, so a discarded row can
    // never be sent twice.
    /// Move the live row to the dead-letter table as kDiscardedByUserReason. False when it is not there, or when it
    /// is a field edit suspended on a conflict (the dead-letter table has no room for the conflict).
    virtual bool DiscardPendingRow(SyncQueue queue, std::int64_t id) = 0;
    /// Put a discarded row back exactly as it was, under its own id, so it keeps its place in the queue. An action
    /// caught while it was being sent comes back as claimed at the discard, by nobody here: replay waits that lease
    /// out and then checks the tracker before it sends.
    /// False when there is no discarded copy.
    virtual bool UndoDiscardedRow(SyncQueue queue, std::int64_t id) = 0;
    /// Delete the discarded copy for good. False when there is none.
    virtual bool DeleteDiscardedRow(SyncQueue queue, std::int64_t id) = 0;
    /// True while the live queue holds the row.
    virtual bool HasPendingRow(SyncQueue queue, std::int64_t id) = 0;

    /// Gives the live row another key, account and payload, so that the next replay sends it with that account. Only
    /// while the row still holds exactly `from`: false, and nothing changed, when anything differs, when the row is
    /// gone, or when it is an action being sent or a claimed create. A field edit has no such state, so one that is
    /// being sent cannot be recognised here. Attempts and last error start anew; the state and an open conflict stay.
    virtual bool ReassignPendingRow(SyncQueue queue, std::int64_t id, const PendingRowAccount& from,
                                    const PendingRowAccount& to) = 0;
};
