#ifndef SMATCHET_TESTS_FAKE_SYNC_CACHE_H
#define SMATCHET_TESTS_FAKE_SYNC_CACHE_H

// FakeSyncCache — header-only in-memory ISyncCache for the doctest rig (ADR-0020, plan
// ilocalcache-seam). Replaces the real `:memory:` SQLite cache inside the deps fakes so
// the service tests are SQLite-free at the construction/direct-include level.
//
// FIDELITY CONTRACT: this fake is implemented TO tests/Core/SyncCacheContract.test.cpp (the
// executable spec, authored against the real LocalCacheManager first and run against BOTH
// impls). Behaviors replicated from the real cache, suite-pinned:
//   * tickets namespaced per backend key; GetAllTickets order UNSPECIFIED (set semantics);
//   * pending queues FIFO by enqueue id; restore appends a NEW (higher) id like AUTOINCREMENT;
//   * per-row backend key captured at enqueue (the #1081 latch), preserved through
//     archive -> dead-letter -> restore;
//   * dead-letter loads newest-first (archived_at DESC, dead_id DESC);
//   * ArchivePending*: last_error becomes terminalError when non-empty, else keeps the row's;
//   * RestoreDeadPendingCreate applies the SAME fresh-create scrub as production
//     (IssueDraftHelpers::ScrubFreshCreatePayload — shared helper, no semantic fork;
//     unparseable payloads restore verbatim); attempts reset to 0;
//   * ResolveFieldEditConflict clears the conflict flag/context AND both merge bases,
//     leaves HasOriginalValue untouched (mirrors the production UPDATE column list);
//   * meta flags are idempotent set-membership.
// Mutex on every method: LocalCacheManager is callable from streaming-sync worker threads
// (TicketSyncService tests join real std::threads), so the fake must be too.

#include "CachedTicketTypes.h"
#include "ISyncCache.h"
#include "IssueDraft.h" // IssueDraftHelpers::ScrubFreshCreatePayload (shared with production restore)
#include "OfflineQueueReplayPolicy.h"
#include "Sync/RemoteVersionPure.h" // IsIncomingRowStale: the same stale-row guard as LocalCacheManager
#include "TimeNowPure.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {

class FakeSyncCache : public ISyncCache {
  public:
    // --- Tickets -----------------------------------------------------------------------
    void SaveTicket(const std::string& backendKey, const CachedTicket& ticket) override {
        std::lock_guard<std::mutex> lk(m_);
        tickets_[backendKey][ticket.id] = ticket;
        meta_[backendKey].erase(ticket.id); // a plain save no longer vouches for the stored version
    }
    void SaveTickets(const std::string& backendKey, const std::vector<CachedTicket>& batch) override {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0; i < batch.size(); ++i) {
            tickets_[backendKey][batch[i].id] = batch[i];
            meta_[backendKey].erase(batch[i].id);
        }
    }
    bool TryGetTicket(const std::string& backendKey, const std::string& ticketId, CachedTicket& out) override {
        std::lock_guard<std::mutex> lk(m_);
        const auto ns = tickets_.find(backendKey);
        if (ns == tickets_.end()) {
            return false;
        }
        const auto it = ns->second.find(ticketId);
        if (it == ns->second.end()) {
            return false;
        }
        out = it->second;
        return true;
    }
    void DeleteTicket(const std::string& backendKey, const std::string& ticketId) override {
        std::lock_guard<std::mutex> lk(m_);
        const auto ns = tickets_.find(backendKey);
        if (ns != tickets_.end()) {
            ns->second.erase(ticketId);
        }
        const auto metaNs = meta_.find(backendKey);
        if (metaNs != meta_.end()) {
            metaNs->second.erase(ticketId); // the meta row goes with its ticket, as in the real cache
        }
    }
    /// Whole-namespace row reads seen (tests assert a hot path reads ids or a chunk, not every row).
    int GetAllTicketsCallCount() const {
        std::lock_guard<std::mutex> lk(m_);
        return getAllTicketsCalls_;
    }
    /// The ids reported as seen by the tracker in this namespace so far, sorted.
    std::vector<std::string> SeenIds(const std::string& backendKey) const {
        std::lock_guard<std::mutex> lk(m_);
        const auto it = seen_.find(backendKey);
        return it == seen_.end() ? std::vector<std::string>()
                                 : std::vector<std::string>(it->second.begin(), it->second.end());
    }
    void MarkTicketsSeen(const std::string& backendKey, const std::vector<std::string>& ids, std::int64_t) override {
        std::lock_guard<std::mutex> lk(m_);
        seen_[backendKey].insert(ids.begin(), ids.end());
    }
    /// Batch deletes seen (tests assert that a sync deletes nothing).
    int DeleteTicketsCallCount() const {
        std::lock_guard<std::mutex> lk(m_);
        return deleteTicketsCalls_;
    }
    /// Test switch: the Nth SaveTicketsWithSyncMeta call from now throws std::runtime_error (0 = never).
    void FailSaveWithMetaOnCall(int nthFromNow) {
        std::lock_guard<std::mutex> lk(m_);
        failSaveCountdown_ = nthFromNow;
    }
    /// Test switch: run `fn` once on the saving thread, right before the next SaveTicketsWithSyncMeta writes.
    void RunBeforeNextSaveWithMeta(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_);
        beforeNextSaveWithMeta_ = std::move(fn);
    }
    /// Test switch: GetTicketSyncMeta throws std::runtime_error("scripted meta read failure").
    void FailGetSyncMeta(bool on) {
        std::lock_guard<std::mutex> lk(m_);
        failGetSyncMeta_ = on;
    }
    void DeleteTickets(const std::string& backendKey, const std::vector<std::string>& ids) override {
        {
            std::lock_guard<std::mutex> lk(m_);
            ++deleteTicketsCalls_;
        }
        for (const std::string& id : ids) {
            DeleteTicket(backendKey, id);
        }
    }

    // --- Delta-sync metadata (mirrors LocalCacheManager's ticket_sync_meta table) ---------
    std::unordered_map<std::string, TicketSyncMeta> GetTicketSyncMeta(const std::string& backendKey) override {
        std::lock_guard<std::mutex> lk(m_);
        if (failGetSyncMeta_) {
            throw std::runtime_error("scripted meta read failure");
        }
        std::unordered_map<std::string, TicketSyncMeta> out;
        const auto ns = meta_.find(backendKey);
        if (ns != meta_.end()) {
            for (auto it = ns->second.begin(); it != ns->second.end(); ++it) {
                out[it->first] = it->second;
            }
        }
        return out;
    }
    void SaveTicketsWithSyncMeta(const std::string& backendKey, const std::vector<CachedTicket>& batch,
                                 const std::vector<TicketSyncMeta>& metas, bool overwriteOlder = false) override {
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> lk(m_);
            hook.swap(beforeNextSaveWithMeta_);
        }
        if (hook) {
            hook(); // unlocked: it may use this cache
        }
        std::lock_guard<std::mutex> lk(m_);
        if (failSaveCountdown_ > 0 && --failSaveCountdown_ == 0) {
            throw std::runtime_error("scripted save failure");
        }
        for (size_t i = 0; i < batch.size(); ++i) {
            const CachedTicket& ticket = batch[i];
            TicketSyncMeta meta = i < metas.size() ? metas[i] : TicketSyncMeta();
            if (meta.RemoteUpdated.empty()) {
                tickets_[backendKey][ticket.id] = ticket; // unknown version: no meta, drop a stale one
                meta_[backendKey].erase(ticket.id);
                continue;
            }
            const auto existingMeta = meta_[backendKey].find(ticket.id);
            const auto existingRow = tickets_[backendKey].find(ticket.id);
            if (existingMeta != meta_[backendKey].end() && !overwriteOlder &&
                smatchet::sync::IsIncomingRowStale(meta.RemoteUpdated, existingMeta->second.RemoteUpdated,
                                                   TimeNowPure::NowUnixMs())) {
                continue; // provably older than the stored row: never roll it back (as LocalCacheManager)
            }
            if (existingMeta != meta_[backendKey].end() && existingRow != tickets_[backendKey].end() &&
                smatchet::sync::IsSameVersion(existingMeta->second, meta)) {
                tickets_[backendKey][ticket.id] = smatchet::sync::MergeSameVersionRow(existingRow->second, ticket);
                meta.Fields = smatchet::sync::UnionFields(existingMeta->second.Fields, meta.Fields);
            } else {
                tickets_[backendKey][ticket.id] = ticket;
            }
            meta_[backendKey][ticket.id] = meta;
        }
    }
    std::vector<CachedTicket> GetAllTickets(const std::string& backendKey) override {
        std::lock_guard<std::mutex> lk(m_);
        ++getAllTicketsCalls_;
        std::vector<CachedTicket> out;
        const auto ns = tickets_.find(backendKey);
        if (ns != tickets_.end()) {
            out.reserve(ns->second.size());
            for (auto it = ns->second.begin(); it != ns->second.end(); ++it) {
                out.push_back(it->second);
            }
        }
        return out;
    }
    std::vector<std::string> GetAllTicketIds(const std::string& backendKey) override {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<std::string> out;
        const auto ns = tickets_.find(backendKey);
        if (ns != tickets_.end()) {
            out.reserve(ns->second.size());
            for (auto it = ns->second.begin(); it != ns->second.end(); ++it) {
                out.push_back(it->first);
            }
        }
        return out;
    }

    // --- Pending creates ----------------------------------------------------------------
    std::int64_t EnqueuePendingCreate(const std::string& backendKey, const std::string& payload) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate row;
        row.Id = nextCreateId_++;
        row.Payload = payload;
        row.BackendKey = backendKey;
        row.Attempts = 0;
        row.CreatedAtEpochSec = NowEpochSec();
        creates_.push_back(row);
        return row.Id;
    }
    /// What a repair of the cache file does: the queued creates of `other` with their ids.
    void CopyPendingCreatesFrom(FakeSyncCache& other) {
        std::vector<PendingCreate> rows = other.LoadPendingCreates();
        std::lock_guard<std::mutex> lk(m_);
        for (const PendingCreate& row : rows) {
            nextCreateId_ = std::max(nextCreateId_, row.Id + 1);
        }
        creates_ = std::move(rows);
    }
    std::vector<PendingCreate> LoadPendingCreates() override {
        std::lock_guard<std::mutex> lk(m_);
        return creates_; // append-only + restore-appends-new-id => already FIFO by id ASC
    }
    void UpdatePendingCreate(std::int64_t id, int attempts, const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (row) {
            row->Attempts = attempts;
            row->LastError = lastError;
        }
    }
    bool ClaimPendingCreate(std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (!row || row->ClaimedAtEpochSec != 0) {
            return false;
        }
        row->ClaimedAtEpochSec = NowEpochSec();
        row->ClaimIsOwn = true;
        return true;
    }
    void ReleasePendingCreate(std::int64_t id, int attempts, const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (row) {
            row->Attempts = attempts;
            row->LastError = lastError;
            row->ClaimedAtEpochSec = 0;
            row->ClaimIsOwn = false;
        }
        DeadPendingCreate* discarded = FindDiscarded(deadCreates_, id);
        if (discarded) {
            discarded->Attempts = attempts;
            discarded->LastError = lastError;
            parkedClaims_.erase(discarded->DeadId);
        }
    }
    /// Test hook: a claim another process (or an earlier run) made `ageSec` seconds ago.
    void SetForeignCreateClaim(std::int64_t id, std::int64_t ageSec) {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (row) {
            row->ClaimedAtEpochSec = NowEpochSec() - ageSec;
            row->ClaimIsOwn = false;
        }
    }
    bool DeletePendingCreate(std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        const bool removed = EraseById(creates_, id);
        EraseDiscarded(deadCreates_, id);
        return removed;
    }
    bool DiscardPendingCreate(std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        const PendingCreate* row = FindCreate(id);
        if (!row) {
            return false;
        }
        IssueDraft draft;
        std::string parseErr;
        const std::size_t files =
            IssueDraftHelpers::FromJson(row->Payload, draft, parseErr) ? draft.StagedAttachments.size() : 0u;
        if (OfflineQueueReplayPolicy::CreateClaimMayStillRun(NowEpochSec(), row->ClaimedAtEpochSec, files)) {
            return false;
        }
        return EraseById(creates_, id);
    }
    void ArchivePendingCreate(std::int64_t id, const std::string& terminalReason,
                              const std::string& terminalError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (!row) {
            // Production throws when there is no discarded copy either; no test depends on that.
            ArchiveDiscardedCopy(deadCreates_, id, terminalReason, [&](DeadPendingCreate& dead) {
                dead.LastError = terminalError.empty() ? dead.LastError : terminalError;
            });
            return;
        }
        DeadPendingCreate dead;
        dead.DeadId = nextDeadCreateId_++;
        dead.OriginalId = row->Id;
        dead.Payload = row->Payload;
        dead.BackendKey = row->BackendKey;
        dead.Attempts = row->Attempts;
        dead.LastError = terminalError.empty() ? row->LastError : terminalError;
        dead.CreatedAtEpochSec = row->CreatedAtEpochSec;
        dead.ArchivedAtEpochSec = NowEpochSec();
        dead.TerminalReason = terminalReason;
        deadCreates_.push_back(dead);
        EraseById(creates_, id);
    }
    void UpdatePendingCreatePayload(std::int64_t id, const std::string& payload) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingCreate* row = FindCreate(id);
        if (row) {
            row->Payload = payload;
        }
    }
    std::vector<DeadPendingCreate> LoadDeadPendingCreates() override {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<DeadPendingCreate> out = deadCreates_;
        std::sort(out.begin(), out.end(), [](const DeadPendingCreate& a, const DeadPendingCreate& b) {
            if (a.ArchivedAtEpochSec != b.ArchivedAtEpochSec) {
                return a.ArchivedAtEpochSec > b.ArchivedAtEpochSec;
            }
            return a.DeadId > b.DeadId; // newest-first; dead_id DESC tiebreak
        });
        return out;
    }
    std::size_t GetDeadPendingCreateCount() override {
        std::lock_guard<std::mutex> lk(m_);
        return deadCreates_.size();
    }
    bool RestoreDeadPendingCreate(std::int64_t originalPendingId) override {
        std::lock_guard<std::mutex> lk(m_);
        // Latest dead row for this original id (dead_id DESC LIMIT 1).
        int idx = -1;
        for (int i = static_cast<int>(deadCreates_.size()) - 1; i >= 0; --i) {
            if (deadCreates_[static_cast<size_t>(i)].OriginalId == originalPendingId) {
                if (idx < 0 ||
                    deadCreates_[static_cast<size_t>(i)].DeadId > deadCreates_[static_cast<size_t>(idx)].DeadId) {
                    idx = i;
                }
            }
        }
        if (idx < 0) {
            return false;
        }
        const DeadPendingCreate dead = deadCreates_[static_cast<size_t>(idx)];
        std::string parseErr;
        const std::string payload = IssueDraftHelpers::ScrubFreshCreatePayload(dead.Payload, parseErr);
        PendingCreate row;
        row.Id = nextCreateId_++;
        row.Payload = payload; // scrub helper returns the input verbatim on parse error
        row.BackendKey = dead.BackendKey;
        row.Attempts = 0;
        row.CreatedAtEpochSec = NowEpochSec();
        if (dead.TerminalReason == kDiscardedByUserReason) { // its send may still land
            row.ClaimedAtEpochSec = parkedClaims_[dead.DeadId].first;
            row.ClaimIsOwn = parkedClaims_[dead.DeadId].second;
        }
        creates_.push_back(row);
        deadCreates_.erase(deadCreates_.begin() + idx);
        return true;
    }
    std::vector<std::int64_t> DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) override {
        std::vector<std::int64_t> removed;
        std::copy_if(deadIds.begin(), deadIds.end(), std::back_inserter(removed),
                     [this](std::int64_t deadId) { return DeleteDeadPendingCreate(deadId); });
        return removed;
    }
    bool DeleteDeadPendingCreate(std::int64_t deadId) {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0; i < deadCreates_.size(); ++i) {
            if (deadCreates_[i].DeadId == deadId) {
                deadCreates_.erase(deadCreates_.begin() + i);
                return true;
            }
        }
        return false;
    }

    // --- Pending field edits --------------------------------------------------------------
    std::int64_t AddPendingFieldEdit(const PendingFieldEditRecord& edit) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingFieldEditRecord row = edit;
        row.Id = nextEditId_++;
        row.HasMergeConflict = false;
        row.ConflictContextJson.clear();
        row.Attempts = 0;
        row.LastError.clear();
        row.CreatedAtEpochSec = NowEpochSec();
        edits_.push_back(row);
        return row.Id;
    }
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override {
        std::lock_guard<std::mutex> lk(m_);
        return edits_; // FIFO by id ASC, conflicted rows included (no WHERE filter)
    }
    void UpdatePendingFieldEdit(std::int64_t id, int attempts, const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingFieldEditRecord* row = FindEdit(id);
        if (row) {
            row->Attempts = attempts;
            row->LastError = lastError;
        }
    }
    bool DeletePendingFieldEdit(std::int64_t id) override {
        if (DeletePendingFieldEditThrows) {
            throw std::runtime_error("injected delete failure");
        }
        std::lock_guard<std::mutex> lk(m_);
        const bool removed = EraseById(edits_, id);
        EraseDiscarded(deadEdits_, id);
        return removed;
    }
    void MarkFieldEditConflict(std::int64_t id, const std::string& contextJson) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingFieldEditRecord* row = FindEdit(id);
        if (row) {
            row->HasMergeConflict = true;
            row->ConflictContextJson = contextJson;
        }
    }
    void ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedPayloadJson) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingFieldEditRecord* row = FindEdit(id);
        if (row) {
            // Mirrors the production UPDATE column list: flag + context + BOTH bases cleared, and
            // has_original_value = 0, so the replay after a resolution captures no stale base.
            row->HasMergeConflict = false;
            row->ConflictContextJson.clear();
            row->OriginalRichValue.clear();
            row->OriginalValue.clear();
            row->HasOriginalValue = false;
            row->HasSentDisplayValue = false;
            row->SentDisplayValue.clear();
            row->FieldsPayloadJson = resolvedPayloadJson;
        }
    }
    void ArchivePendingFieldEdit(std::int64_t id, const std::string& terminalReason,
                                 const std::string& terminalError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingFieldEditRecord* row = FindEdit(id);
        if (!row) {
            ArchiveDiscardedCopy(deadEdits_, id, terminalReason, [&](DeadPendingFieldEdit& dead) {
                dead.LastError = terminalError.empty() ? dead.LastError : terminalError;
            });
            return;
        }
        DeadPendingFieldEdit dead;
        dead.DeadId = nextDeadEditId_++;
        dead.OriginalId = row->Id;
        dead.IssueKey = row->IssueKey;
        dead.FieldId = row->FieldId;
        dead.FieldsPayloadJson = row->FieldsPayloadJson;
        dead.BackendKey = row->BackendKey;
        dead.Attempts = row->Attempts;
        dead.LastError = terminalError.empty() ? row->LastError : terminalError;
        dead.CreatedAtEpochSec = row->CreatedAtEpochSec;
        dead.ArchivedAtEpochSec = NowEpochSec();
        dead.TerminalReason = terminalReason;
        deadEdits_.push_back(dead);
        // Restore needs both merge bases + the presence flag; the dead POD doesn't carry
        // them, so park them keyed by dead id (production keeps the columns in the twin table).
        ParkedBases bases;
        bases.Rich = row->OriginalRichValue;
        bases.Scalar = row->OriginalValue;
        bases.HasScalar = row->HasOriginalValue;
        bases.Sent = row->SentDisplayValue;
        bases.HasSent = row->HasSentDisplayValue;
        bases.Account = row->QueuedAccount;
        parkedBases_[dead.DeadId] = bases;
        EraseById(edits_, id);
    }
    std::vector<DeadPendingFieldEdit> LoadDeadPendingFieldEdits() override {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<DeadPendingFieldEdit> out = deadEdits_;
        std::sort(out.begin(), out.end(), [](const DeadPendingFieldEdit& a, const DeadPendingFieldEdit& b) {
            if (a.ArchivedAtEpochSec != b.ArchivedAtEpochSec) {
                return a.ArchivedAtEpochSec > b.ArchivedAtEpochSec;
            }
            return a.DeadId > b.DeadId;
        });
        return out;
    }
    bool RestoreDeadPendingFieldEdit(std::int64_t originalPendingId) override {
        std::lock_guard<std::mutex> lk(m_);
        int idx = -1;
        for (int i = static_cast<int>(deadEdits_.size()) - 1; i >= 0; --i) {
            if (deadEdits_[static_cast<size_t>(i)].OriginalId == originalPendingId) {
                if (idx < 0 ||
                    deadEdits_[static_cast<size_t>(i)].DeadId > deadEdits_[static_cast<size_t>(idx)].DeadId) {
                    idx = i;
                }
            }
        }
        if (idx < 0) {
            return false;
        }
        const DeadPendingFieldEdit dead = deadEdits_[static_cast<size_t>(idx)];
        PendingFieldEditRecord row;
        row.Id = nextEditId_++;
        row.IssueKey = dead.IssueKey;
        row.FieldId = dead.FieldId;
        row.FieldsPayloadJson = dead.FieldsPayloadJson;
        row.BackendKey = dead.BackendKey; // original key, never a focused context's
        const auto parked = parkedBases_.find(dead.DeadId);
        if (parked != parkedBases_.end()) {
            row.OriginalRichValue = parked->second.Rich;
            row.OriginalValue = parked->second.Scalar;
            row.HasOriginalValue = parked->second.HasScalar;
            row.SentDisplayValue = parked->second.Sent;
            row.HasSentDisplayValue = parked->second.HasSent;
            row.QueuedAccount = parked->second.Account;
            parkedBases_.erase(parked);
        }
        row.Attempts = 0;
        row.CreatedAtEpochSec = NowEpochSec();
        edits_.push_back(row);
        deadEdits_.erase(deadEdits_.begin() + idx);
        return true;
    }
    std::vector<std::int64_t> DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) override {
        std::vector<std::int64_t> removed;
        std::copy_if(deadIds.begin(), deadIds.end(), std::back_inserter(removed),
                     [this](std::int64_t deadId) { return DeleteDeadPendingFieldEdit(deadId); });
        return removed;
    }
    bool DeleteDeadPendingFieldEdit(std::int64_t deadId) {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0; i < deadEdits_.size(); ++i) {
            if (deadEdits_[i].DeadId == deadId) {
                parkedBases_.erase(deadId);
                deadEdits_.erase(deadEdits_.begin() + i);
                return true;
            }
        }
        return false;
    }

    // --- Pending actions (comments / worklogs / watch) ----------------------------------
    // Same contract as LocalCacheManager_PendingActions.cpp: FIFO by id; archive keeps the row's
    // state and replaces last_error only with a non-empty terminal error; dead rows load newest
    // first; restore re-queues the newest dead row of an original id with its key and state and
    // attempts 0, under a new (higher) id.
    std::int64_t EnqueuePendingAction(const std::string& backendKey, const std::string& kind,
                                      const std::string& issueKey, const std::string& payloadJson,
                                      const std::string& state) override {
        std::lock_guard<std::mutex> lk(m_);
        if (EnqueuePendingActionThrows) {
            throw std::runtime_error("scripted pending_actions insert failure");
        }
        PendingActionRecord row;
        row.Id = nextActionId_++;
        row.BackendKey = backendKey;
        row.Kind = kind;
        row.IssueKey = issueKey;
        row.PayloadJson = payloadJson;
        row.State = state;
        row.CreatedAtEpochSec = NowEpochSec();
        actions_.push_back(row);
        return row.Id;
    }
    std::vector<PendingActionRecord> LoadPendingActions() override {
        std::vector<PendingActionRecord> rows;
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> lk(m_);
            rows = actions_;
            hook.swap(afterNextLoadPendingActions_);
        }
        if (hook) {
            hook(); // outside the lock: the hook may call back into the cache
        }
        return rows;
    }
    void UpdatePendingAction(std::int64_t id, const std::string& state, int attempts,
                             const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        if (!UpdatePendingActionThrowsForState.empty() && state == UpdatePendingActionThrowsForState) {
            throw std::runtime_error("scripted pending_actions update failure");
        }
        PendingActionRecord* row = FindAction(id);
        if (row) {
            row->State = state;
            row->Attempts = attempts;
            row->LastError = lastError;
            SetClaim(*row, state);
        }
        stateHistory_.push_back(std::make_pair(id, state));
    }
    bool TransitionPendingAction(std::int64_t id, const std::string& fromState, const std::string& toState,
                                 int attempts, const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingActionRecord* row = FindAction(id);
        if (!row || row->State != fromState) {
            return false;
        }
        row->State = toState;
        row->Attempts = attempts;
        row->LastError = lastError;
        SetClaim(*row, toState);
        stateHistory_.push_back(std::make_pair(id, toState));
        return true;
    }
    bool TakeOverPendingActionClaim(std::int64_t id, std::int64_t staleClaimedAtEpochSec, int attempts,
                                    const std::string& lastError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingActionRecord* row = FindAction(id);
        if (!row || row->State != PendingActionState::kSending || row->ClaimedAtEpochSec != staleClaimedAtEpochSec) {
            return false;
        }
        row->Attempts = attempts;
        row->LastError = lastError;
        SetClaim(*row, PendingActionState::kSending);
        stateHistory_.push_back(std::make_pair(id, std::string(PendingActionState::kSending)));
        return true;
    }
    void DeletePendingAction(std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        EraseById(actions_, id);
        EraseDiscarded(deadActions_, id);
    }
    void ArchivePendingAction(std::int64_t id, const std::string& terminalReason,
                              const std::string& terminalError) override {
        std::lock_guard<std::mutex> lk(m_);
        PendingActionRecord* row = FindAction(id);
        if (!row) {
            if (FindDiscarded(deadActions_, id)) {
                ArchiveDiscardedCopy(deadActions_, id, terminalReason, [&](DeadPendingAction& dead) {
                    dead.Row.LastError = terminalError.empty() ? dead.Row.LastError : terminalError;
                });
                return;
            }
            throw std::runtime_error("pending_actions row not found");
        }
        DeadPendingAction dead;
        dead.DeadId = nextDeadActionId_++;
        dead.ArchivedAtEpochSec = NowEpochSec();
        dead.TerminalReason = terminalReason;
        dead.Row = *row;
        if (!terminalError.empty()) {
            dead.Row.LastError = terminalError;
        }
        deadActions_.push_back(dead);
        EraseById(actions_, id);
    }
    std::vector<DeadPendingAction> LoadDeadPendingActions() override {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<DeadPendingAction> out = deadActions_;
        std::sort(out.begin(), out.end(), [](const DeadPendingAction& a, const DeadPendingAction& b) {
            if (a.ArchivedAtEpochSec != b.ArchivedAtEpochSec) {
                return a.ArchivedAtEpochSec > b.ArchivedAtEpochSec;
            }
            return a.DeadId > b.DeadId;
        });
        return out;
    }
    bool RestoreDeadPendingAction(std::int64_t originalId) override {
        std::lock_guard<std::mutex> lk(m_);
        int idx = -1;
        for (size_t i = 0; i < deadActions_.size(); ++i) {
            if (deadActions_[i].Row.Id == originalId &&
                (idx < 0 || deadActions_[i].DeadId > deadActions_[static_cast<size_t>(idx)].DeadId)) {
                idx = static_cast<int>(i);
            }
        }
        if (idx < 0) {
            return false;
        }
        const DeadPendingAction& dead = deadActions_[static_cast<size_t>(idx)];
        PendingActionRecord row = dead.Row; // key, kind, payload, state
        row.ClaimedAtEpochSec = row.State == PendingActionState::kSending ? dead.ArchivedAtEpochSec : 0;
        row.ClaimIsOwn = false;
        row.Id = nextActionId_++;
        row.Attempts = 0;
        row.LastError.clear();
        row.CreatedAtEpochSec = NowEpochSec();
        actions_.push_back(row);
        deadActions_.erase(deadActions_.begin() + idx);
        return true;
    }
    void DeleteDeadPendingAction(std::int64_t deadId) override {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0; i < deadActions_.size(); ++i) {
            if (deadActions_[i].DeadId == deadId) {
                deadActions_.erase(deadActions_.begin() + i);
                return;
            }
        }
    }

    // --- Discard with Undo --------------------------------------------------------------
    bool DiscardPendingRow(SyncQueue queue, std::int64_t id) override {
        if (DiscardPendingRowThrows) {
            throw std::runtime_error("injected discard failure");
        }
        if (DiscardPendingRowRefuses) {
            return false;
        }
        if (!HasPendingRow(queue, id)) {
            return false;
        }
        switch (queue) {
        case SyncQueue::Creates: {
            PendingCreate live;
            {
                std::lock_guard<std::mutex> lk(m_);
                live = *FindCreate(id);
            }
            ArchivePendingCreate(id, kDiscardedByUserReason, std::string());
            std::lock_guard<std::mutex> lk(m_);
            parkedClaims_[FindDiscarded(deadCreates_, id)->DeadId] = {live.ClaimedAtEpochSec, live.ClaimIsOwn};
            return true;
        }
        case SyncQueue::FieldEdits: {
            {
                std::lock_guard<std::mutex> lk(m_);
                if (FindEdit(id)->HasMergeConflict) {
                    return false;
                }
            }
            ArchivePendingFieldEdit(id, kDiscardedByUserReason, std::string());
            return true;
        }
        case SyncQueue::Actions:
            ArchivePendingAction(id, kDiscardedByUserReason, std::string());
            return true;
        }
        return false;
    }
    bool UndoDiscardedRow(SyncQueue queue, std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        switch (queue) {
        case SyncQueue::Creates: {
            DeadPendingCreate* dead = FindDiscarded(deadCreates_, id);
            if (!dead) {
                return false;
            }
            PendingCreate row;
            row.Id = id;
            row.Payload = dead->Payload;
            row.BackendKey = dead->BackendKey;
            row.Attempts = dead->Attempts;
            row.LastError = dead->LastError;
            row.CreatedAtEpochSec = dead->CreatedAtEpochSec;
            row.ClaimedAtEpochSec = parkedClaims_[dead->DeadId].first;
            row.ClaimIsOwn = parkedClaims_[dead->DeadId].second;
            InsertById(creates_, row);
            return EraseDiscarded(deadCreates_, id);
        }
        case SyncQueue::FieldEdits: {
            DeadPendingFieldEdit* dead = FindDiscarded(deadEdits_, id);
            if (!dead) {
                return false;
            }
            PendingFieldEditRecord row;
            row.Id = id;
            row.IssueKey = dead->IssueKey;
            row.FieldId = dead->FieldId;
            row.FieldsPayloadJson = dead->FieldsPayloadJson;
            row.BackendKey = dead->BackendKey;
            row.OriginalRichValue = parkedBases_[dead->DeadId].Rich;
            row.OriginalValue = parkedBases_[dead->DeadId].Scalar;
            row.HasOriginalValue = parkedBases_[dead->DeadId].HasScalar;
            row.SentDisplayValue = parkedBases_[dead->DeadId].Sent;
            row.HasSentDisplayValue = parkedBases_[dead->DeadId].HasSent;
            row.QueuedAccount = parkedBases_[dead->DeadId].Account;
            row.Attempts = dead->Attempts;
            row.LastError = dead->LastError;
            row.CreatedAtEpochSec = dead->CreatedAtEpochSec;
            InsertById(edits_, row);
            return EraseDiscarded(deadEdits_, id);
        }
        case SyncQueue::Actions: {
            DeadPendingAction* dead = FindDiscarded(deadActions_, id);
            if (!dead) {
                return false;
            }
            PendingActionRecord row = dead->Row;
            row.ClaimedAtEpochSec = row.State == PendingActionState::kSending ? dead->ArchivedAtEpochSec : 0;
            row.ClaimIsOwn = false;
            InsertById(actions_, row);
            return EraseDiscarded(deadActions_, id);
        }
        }
        return false;
    }
    bool DeleteDiscardedRow(SyncQueue queue, std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        switch (queue) {
        case SyncQueue::Creates:
            return EraseDiscarded(deadCreates_, id);
        case SyncQueue::FieldEdits:
            return EraseDiscarded(deadEdits_, id);
        case SyncQueue::Actions:
            return EraseDiscarded(deadActions_, id);
        }
        return false;
    }
    bool HasPendingRow(SyncQueue queue, std::int64_t id) override {
        std::lock_guard<std::mutex> lk(m_);
        switch (queue) {
        case SyncQueue::Creates:
            return FindCreate(id) != nullptr;
        case SyncQueue::FieldEdits:
            return FindEdit(id) != nullptr;
        case SyncQueue::Actions:
            return FindAction(id) != nullptr;
        }
        return false;
    }
    bool ReassignPendingRow(SyncQueue queue, std::int64_t id, const PendingRowAccount& from,
                            const PendingRowAccount& to) override {
        std::lock_guard<std::mutex> lk(m_);
        const auto reassign = [&](auto* row, std::string& payload) {
            if (row->BackendKey != from.BackendKey || payload != from.Payload) {
                return false;
            }
            row->BackendKey = to.BackendKey;
            payload = to.Payload;
            row->Attempts = 0;
            row->LastError.clear();
            return true;
        };
        switch (queue) {
        case SyncQueue::Creates: {
            PendingCreate* const row = FindCreate(id);
            return row != nullptr && row->ClaimedAtEpochSec == 0 && reassign(row, row->Payload);
        }
        case SyncQueue::FieldEdits: {
            PendingFieldEditRecord* const row = FindEdit(id);
            if (row == nullptr || row->QueuedAccount != from.Account || !reassign(row, row->FieldsPayloadJson)) {
                return false;
            }
            row->QueuedAccount = to.Account;
            row->HasSentDisplayValue = false;
            row->SentDisplayValue.clear();
            return true;
        }
        case SyncQueue::Actions: {
            PendingActionRecord* const row = FindAction(id);
            return row != nullptr && row->State != PendingActionState::kSending && reassign(row, row->PayloadJson);
        }
        }
        return false;
    }
    /// Test knob: every DiscardPendingRow throws (a failing local database).
    bool DiscardPendingRowThrows = false;
    /// Test knob: every DiscardPendingRow leaves its row queued (another running copy queued it again meanwhile).
    bool DiscardPendingRowRefuses = false;
    /// Test knob: every DeletePendingFieldEdit throws.
    bool DeletePendingFieldEditThrows = false;

    /// Test knob: every EnqueuePendingAction throws (a failing local database).
    bool EnqueuePendingActionThrows = false;
    /// Test knob: an UpdatePendingAction that writes this state throws (empty = never).
    std::string UpdatePendingActionThrowsForState;
    /// Test knob: run `fn` once, right after the next LoadPendingActions has copied the rows — e.g.
    /// a discard landing between a replay pass's load and its sends.
    void RunAfterNextLoadPendingActions(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_);
        afterNextLoadPendingActions_ = std::move(fn);
    }
    /// Test knob: marks the action `sending`, claimed by ANOTHER process `ageSec` seconds ago (as a second Smatchet
    /// sending it right now would leave it).
    void InjectForeignClaim(std::int64_t id, std::int64_t ageSec) {
        std::lock_guard<std::mutex> lk(m_);
        PendingActionRecord* row = FindAction(id);
        if (row) {
            row->State = PendingActionState::kSending;
            row->ClaimedAtEpochSec = NowEpochSec() - ageSec;
            row->ClaimIsOwn = false;
        }
    }
    /// Every (id, state) UpdatePendingAction / TransitionPendingAction wrote, in order — tests assert the `sending`
    /// marker was persisted before a send.
    std::vector<std::pair<std::int64_t, std::string>> PendingActionStateHistory() const {
        std::lock_guard<std::mutex> lk(m_);
        return stateHistory_;
    }

    // --- Meta flags -------------------------------------------------------------------
    bool HasCacheMetaFlag(const std::string& key) override {
        std::lock_guard<std::mutex> lk(m_);
        return metaFlags_.count(key) != 0;
    }
    void SetCacheMetaFlag(const std::string& key) override {
        std::lock_guard<std::mutex> lk(m_);
        metaFlags_.insert(key);
    }

  private:
    struct ParkedBases {
        std::string Rich;
        std::string Scalar;
        bool HasScalar = false;
        std::string Account;
        std::string Sent;
        bool HasSent = false;
    };

    static std::int64_t NowEpochSec() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
    static std::int64_t OriginalIdOf(const DeadPendingAction& row) { return row.Row.Id; }
    template <typename Dead> static std::int64_t OriginalIdOf(const Dead& row) { return row.OriginalId; }
    template <typename Dead> static Dead* FindDiscarded(std::vector<Dead>& rows, std::int64_t id) {
        const auto it = std::find_if(rows.begin(), rows.end(), [id](const Dead& row) {
            return OriginalIdOf(row) == id && row.TerminalReason == kDiscardedByUserReason;
        });
        return it == rows.end() ? nullptr : &*it;
    }
    template <typename Dead> static bool EraseDiscarded(std::vector<Dead>& rows, std::int64_t id) {
        Dead* const found = FindDiscarded(rows, id);
        if (!found) {
            return false;
        }
        rows.erase(rows.begin() + (found - rows.data()));
        return true;
    }
    // ArchivePending* of a row the user discarded while it was being sent: its copy becomes an ordinary dead letter.
    template <typename Dead, typename SetError>
    static void ArchiveDiscardedCopy(std::vector<Dead>& rows, std::int64_t id, const std::string& reason,
                                     SetError setError) {
        Dead* const found = FindDiscarded(rows, id);
        if (found) {
            found->TerminalReason = reason;
            setError(*found);
        }
    }
    template <typename Row> static void InsertById(std::vector<Row>& rows, const Row& row) {
        const auto at = std::find_if(rows.begin(), rows.end(), [&row](const Row& other) { return other.Id > row.Id; });
        rows.insert(at, row);
    }
    PendingCreate* FindCreate(std::int64_t id) {
        for (size_t i = 0; i < creates_.size(); ++i) {
            if (creates_[i].Id == id) {
                return &creates_[i];
            }
        }
        return nullptr;
    }
    // Mirrors LocalCacheManager: moving to `sending` is this connection's claim, any other state releases it.
    static void SetClaim(PendingActionRecord& row, const std::string& state) {
        const bool claim = state == PendingActionState::kSending;
        row.ClaimedAtEpochSec = claim ? NowEpochSec() : 0;
        row.ClaimIsOwn = claim;
    }
    PendingActionRecord* FindAction(std::int64_t id) {
        for (size_t i = 0; i < actions_.size(); ++i) {
            if (actions_[i].Id == id) {
                return &actions_[i];
            }
        }
        return nullptr;
    }
    PendingFieldEditRecord* FindEdit(std::int64_t id) {
        for (size_t i = 0; i < edits_.size(); ++i) {
            if (edits_[i].Id == id) {
                return &edits_[i];
            }
        }
        return nullptr;
    }
    template <typename Row> static bool EraseById(std::vector<Row>& rows, std::int64_t id) {
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].Id == id) {
                rows.erase(rows.begin() + i);
                return true;
            }
        }
        return false;
    }

    mutable std::mutex m_;
    std::map<std::string, std::map<std::string, CachedTicket>> tickets_;
    std::map<std::string, std::map<std::string, TicketSyncMeta>> meta_;
    int deleteTicketsCalls_ = 0;
    int getAllTicketsCalls_ = 0;
    std::map<std::string, std::set<std::string>> seen_;
    int failSaveCountdown_ = 0;
    bool failGetSyncMeta_ = false;
    std::vector<PendingCreate> creates_;
    std::vector<PendingFieldEditRecord> edits_;
    std::vector<DeadPendingCreate> deadCreates_;
    std::vector<DeadPendingFieldEdit> deadEdits_;
    std::map<std::int64_t, ParkedBases> parkedBases_;
    std::map<std::int64_t, std::pair<std::int64_t, bool>> parkedClaims_; ///< a discarded create's claim, by dead id
    std::set<std::string> metaFlags_;
    std::int64_t nextCreateId_ = 1;
    std::int64_t nextEditId_ = 1;
    std::int64_t nextDeadCreateId_ = 1;
    std::int64_t nextDeadEditId_ = 1;
    std::vector<PendingActionRecord> actions_;
    std::vector<DeadPendingAction> deadActions_;
    std::vector<std::pair<std::int64_t, std::string>> stateHistory_;
    std::function<void()> afterNextLoadPendingActions_;
    std::function<void()> beforeNextSaveWithMeta_;
    std::int64_t nextActionId_ = 1;
    std::int64_t nextDeadActionId_ = 1;
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_FAKE_SYNC_CACHE_H
