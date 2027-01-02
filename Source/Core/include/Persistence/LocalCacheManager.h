#pragma once
#include <SQLiteCpp/SQLiteCpp.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CachedTicketTypes.h"
#include "ILookupCache.h"
#include "LeftViewRecord.h"
#include "ISyncCache.h"
#include "OfflineQueueReplayPolicy.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "Persistence/LocalCacheStatusPure.h"

#if defined(SMATCHET_WITH_AI)
#include "AiTypes.h"
#endif

/** Max replay attempts for offline `pending_creates` before archive or drop.
 *  Aliases `OfflineQueueReplayPolicy::kMaxReplayAttempts` so the SQLite-free
 *  policy header stays the single source of truth (tests target the policy
 *  header without pulling LocalCacheManager + SQLite). */
namespace OfflineCreateQueue {
constexpr int kMaxReplayAttempts = OfflineQueueReplayPolicy::kMaxReplayAttempts;
}

/** Max replay attempts for offline `pending_field_edits` before dead-letter archive.
 *  Aliases `OfflineQueueReplayPolicy::kMaxReplayAttempts` — same rationale. */
namespace OfflineFieldEditQueue {
constexpr int kMaxReplayAttempts = OfflineQueueReplayPolicy::kMaxReplayAttempts;
}

/// Set once a LocalCacheManager is fully destroyed, i.e. its SQLite connection is closed. Shared, so an owner that
/// drops its reference while another thread may hold the last one can wait for that thread's destructor to finish
/// before it touches the database files (the cache recreate does this before deleting them).
class LocalCacheCloseSignal {
  public:
    void Set() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        cv_.notify_all();
    }
    /// True once closed; false if `timeout` passes first.
    bool WaitFor(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [this]() { return closed_; });
    }

  private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool closed_ = false;
};

namespace lcm_detail {
struct OpenBusyState; // defined in LocalCacheManager.cpp
}

class LocalCacheManager : public ISyncCache, public ILookupCache {
  public:
    /// Options for an open that must stay interruptible (a startup open on a worker).
    struct OpenOptions {
        /// While the open waits for a lock another process holds, this is checked every 10 ms; once it is true the open
        /// gives up at once (the constructor throws) instead of waiting out the busy timeout. Must outlive the call.
        const std::atomic<bool>* Abort = nullptr;
        /// False for a file that is not ours to repair (an older location's cache opened for one session): a corrupt
        /// file then makes the constructor throw instead of being moved aside and replaced by an empty one.
        bool RebuildCorruptFile = true;
        /// True for a user-requested repair of a file that still opens (the corruption latch fired): the file and its
        /// sidecars are moved aside as `<db>.corrupt-<ts>` and a fresh cache replaces them, with the queues salvaged
        /// from the moved copy exactly as after a corrupt-file rebuild (`RecoveryReport()` says what was carried).
        bool QuarantineExistingFile = false;
        /// Out (optional): set to the quarantined main file's path the moment the file was moved aside, before the
        /// fresh open that can still fail. A caller that then sees the constructor throw knows the queues live only
        /// in that copy. Must outlive the call.
        std::string* QuarantinedTo = nullptr;
        /// The file reported corruption to an earlier object (CorruptionSuspected) and was not repaired since: the
        /// latch starts raised, unless this open replaces the file.
        bool CorruptionKnown = false;
        /// Held as long as the connection is open (a borrowed older file's FileLease).
        std::shared_ptr<void> KeepAlive;
        /// What the failed list of an older cache file says about a change this database took over (`{path}` is this
        /// database), in the user's language. Empty: English.
        std::string HandedOverNote;
        /// The older places of the cache (LocalCacheDbPathPure.h). Files in them that gave rows to this database are
        /// told so even on another network share.
        std::vector<std::string> OlderCaches;
        /// TEST SEAM: the constructor throws right after the file was moved aside (QuarantineExistingFile only).
        bool FailAfterQuarantineForTest = false;
        /// TEST SEAM: called once, after the constructor has opened the file and before it holds any lock on it.
        std::function<void()> BeforeFirstLockForTest;
        /// TEST SEAM: called once by a repair, after the damaged main file was moved and before its WAL is.
        std::function<void()> BetweenMovesForTest;
    };

    explicit LocalCacheManager(const std::string& dbPath);
    LocalCacheManager(const std::string& dbPath, const OpenOptions& options);

    /// Fires when this manager is fully destroyed (connection closed), on whichever thread drops the last reference.
    std::shared_ptr<LocalCacheCloseSignal> CloseSignal() const { return closeNotifier_.Signal; }

    /// Proof that the calling thread holds this manager's connection. Every public method takes one for its whole
    /// operation; the SQLite connection is reachable only through `conn(guard)`, so code that touches it without
    /// the lock does not compile. One guard per thread at a time: a same-thread nested guard (a public method
    /// calling another public method) throws `std::logic_error` in every build instead of deadlocking. Not
    /// copyable or movable, and constructible only by the manager.
    class ConnGuard {
      public:
        ConnGuard(const ConnGuard&) = delete;
        ConnGuard& operator=(const ConnGuard&) = delete;
        ~ConnGuard();

      private:
        friend class LocalCacheManager;
        friend struct LocalCacheManagerTestAccess;
        ConnGuard(const LocalCacheManager& owner, const char* op);

        const LocalCacheManager& owner_;
        std::unique_lock<std::mutex> lock_;
    };

    // Ticket storage is namespaced by `backendKey` (the NormalizeViewsBackendKey output for the
    // owning backend — multi-grid Slice 1b, ADR-0018 decision 4). All ticket methods read/write
    // the `tickets_v2` table family whose PK is (backend_key, id); the legacy v1 tables are
    // retained on disk unused (Persistence additive-only invariant — no DROP/RENAME).
    void SaveTicket(const std::string& backendKey, const CachedTicket& ticket) override;
    /** Persist a batch of tickets in a SINGLE transaction (vs one per ticket). Used by the
     *  streaming-sync apply loop to coalesce up to 20 per-frame commits into one. See
     *  docs/plans/shipped/memory-budget-and-lifetime-hardening.md § Phase 3(a). */
    void SaveTickets(const std::string& backendKey, const std::vector<CachedTicket>& tickets) override;
    /** @return false if `ticketId` is not present under `backendKey` in `tickets_v2`. */
    bool TryGetTicket(const std::string& backendKey, const std::string& ticketId, CachedTicket& out) override;
    void DeleteTicket(const std::string& backendKey, const std::string& ticketId) override;
    std::vector<CachedTicket> GetAllTickets(const std::string& backendKey) override;
    std::vector<std::string> GetAllTicketIds(const std::string& backendKey) override;
    // Delta-sync metadata (ISyncCache): the `ticket_sync_meta` table, one row per (backend_key, ticket).
    std::unordered_map<std::string, TicketSyncMeta> GetTicketSyncMeta(const std::string& backendKey) override;
    void SaveTicketsWithSyncMeta(const std::string& backendKey, const std::vector<CachedTicket>& tickets,
                                 const std::vector<TicketSyncMeta>& metas, bool overwriteOlder = false) override;
    /** Saves one pane's copy of a row: a local field edit or enrichment of the same remote copy. Over a stored row of
     *  the same tracker version the sync meta stays and the stored row's other columns are kept, so the next delta
     *  sync need not refetch the ticket. Over another version (a sync stored a newer copy meanwhile) the row is
     *  replaced and its meta dropped, so it is refetched. `keepOtherVersion`: that other copy stays instead and
     *  nothing is written, for a row that holds no user edit. Off-interface (not on ISyncCache). */
    void SaveTicketKeepingSyncMeta(const std::string& backendKey, const CachedTicket& ticket,
                                   bool keepOtherVersion = false);
    /** Drops the tracker version recorded for a row and keeps the row: the next delta sync downloads the ticket even
     *  when the tracker has not changed it. For a row that holds a value the tracker never got. Off-interface. */
    void ForgetTicketVersion(const std::string& backendKey, const std::string& ticketId);
    std::vector<CachedTicket> GetTicketsByIds(const std::string& backendKey,
                                              const std::vector<std::string>& ids) override;
    void DeleteTickets(const std::string& backendKey, const std::vector<std::string>& ids) override;

    /** One-time copy migration of the legacy un-namespaced ticket tables (`tickets`,
     * `ticket_field_values`, `ticket_field_rich_values`) into the `*_v2` family, stamping
     * every copied row with `backendKey` (legacy rows were necessarily cached against the
     * then-only configured backend). Gated on a `cache_meta` flag so it runs at most once per
     * database file; legacy tables are retained on disk unused (additive-only invariant).
     * No-op (flag untouched) when `backendKey` is empty. @return number of ticket rows copied.
     */
    size_t RunOneTimeTicketsV2CopyMigration(const std::string& backendKey);

    // Pending-queue rows are namespaced by `backendKey` like the ticket tables (multi-grid
    // Slice 1c, ADR-0018 decision 4): enqueues stamp the queuing context's key; replay is
    // strict equality against the replaying context's key (rows whose backend has no live
    // context stay queued). The column is an additive `ALTER TABLE ... ADD COLUMN backend_key
    // TEXT NOT NULL DEFAULT ''`; legacy rows are backfilled once by
    // `RunOneTimePendingQueueBackendKeyStamp`.
    /** @return generated row id. */
    std::int64_t EnqueuePendingCreate(const std::string& backendKey, const std::string& payload) override;
    std::vector<PendingCreate> LoadPendingCreates() override;
    void UpdatePendingCreate(std::int64_t id, int attempts, const std::string& lastError) override;
    bool ClaimPendingCreate(std::int64_t id) override;
    void ReleasePendingCreate(std::int64_t id, int attempts, const std::string& lastError) override;
    bool DeletePendingCreate(std::int64_t id) override;
    bool DiscardPendingCreate(std::int64_t id) override;
    void ArchivePendingCreate(std::int64_t id, const std::string& terminalReason,
                              const std::string& terminalError) override;
    /** Legacy-project sweep: replace the stored `payload` JSON for an active pending row. */
    void UpdatePendingCreatePayload(std::int64_t id, const std::string& payload) override;

    /** One-time stamp migration for the pending-queue `backend_key` columns (multi-grid
     * Slice 1c): `UPDATE ... SET backend_key = backendKey WHERE backend_key = ''` across
     * `pending_creates`, `pending_field_edits` and both dead-letter twins — legacy rows were
     * necessarily queued against the then-only configured backend. Gated on a `cache_meta`
     * flag so it runs at most once per database file; no-op (flag untouched) when
     * `backendKey` is empty. @return total number of rows stamped. */
    size_t RunOneTimePendingQueueBackendKeyStamp(const std::string& backendKey);

    /** One-time move to the site-and-account cache keys (#2268): for each (legacy key, site key) pair, every
     * row of the ticket tables, `lookup_cache` and the six pending-queue tables moves from the legacy key to
     * the site key. A cache-table primary-key collision keeps the row already under the site key; queued
     * writes are never dropped. One transaction, gated on a `cache_meta` flag so it runs once per database
     * file; an empty list only sets the flag. Later calls move only the queue rows an older version has added
     * since, except under a legacy key that still had rows after the call before: which site those belong to is
     * not known (an empty list notes them too). Taking over an older file's queue and a repair clear the flag, and
     * the next call then moves all rows. Throws on a database error (flag left unset, so the next start retries).
     * @return rows moved. */
    size_t RunOneTimeCacheIdentityRekey(const std::vector<std::pair<std::string, std::string>>& fromTo);

    /// Moves every queued write under `from`, archived ones and the left-view history included, to `to`. For a key
    /// that only the account behind `to` can have written under. Can run at any time and again; nothing is dropped.
    /// @return rows moved.
    std::size_t MoveQueuedRows(const std::string& from, const std::string& to);

    /// Moves the queued field edits under `from`, archived ones included, whose issue is proven to belong to `to`: the
    /// issue's cached ticket under `from` has a `url` that starts with `urlPrefix` (the whole address of the
    /// workspace, closing slash included), and the edit recorded the value it was changing, so that the send still
    /// checks for a conflict. Every other row stays. An empty prefix, or one without its closing slash, proves
    /// nothing. The address proves where the issue is, not who wrote the edit, so its account mark must be one of
    /// `accountMarks`: the edits of anybody else are not shown among the rows of `to`. Can run at any time and again.
    /// @return rows moved.
    std::size_t AdoptProvenFieldEdits(const std::string& from, const std::string& to, const std::string& urlPrefix,
                                      const std::vector<std::string>& accountMarks);

    /// True when a table of `other` that the cache also has is not made as this app makes it, so that a write there
    /// could fail, be lost or get no id. Works on `other` alone; the caller owns that connection.
    static bool HasOtherTableShapes(SQLite::Database& other);

    /// What the corrupt-file rebuild of THIS open did (`Rebuilt` is false when the file opened normally).
    const smatchet::persistence::LocalCacheRecoveryReport& RecoveryReport() const noexcept { return recovery_; }
    /// Older cache files whose queues this database still has to take over because they could not be read by this open
    /// (another process holds them, no access). Every later open tries again. Fixed once the constructor returned.
    const std::vector<std::string>& OwedLegacyCaches() const noexcept { return owedLegacyCaches_; }
    /// Older cache files whose queued changes are in this database now and that still list them, because the file
    /// cannot be changed: an older version of the app started on one would send them again. Every open tries again.
    /// Changes after the constructor only in TakeOverOlderQueues, on the thread that calls it.
    const std::vector<std::string>& OlderCachesNotTold() const noexcept { return olderCachesNotTold_; }
    /// Which of `olderCaches` hold queued changes nobody took over, or cannot be read (`CountUntakenRows`). Worker
    /// thread: file I/O, without holding this connection.
    std::vector<smatchet::persistence::OlderQueue> FindOlderQueues(const std::vector<std::string>& olderCaches,
                                                                   const std::atomic<bool>* abort = nullptr);
    struct TakeOverResult {
        std::int64_t Rows = 0;               ///< changes that wait in this database now
        std::int64_t Parked = 0;             ///< rows in the failed list, because they may have been sent already
        std::vector<std::string> InUse;      ///< left as they are: another process works on them
        std::vector<std::string> Unreadable; ///< left as they are, or not every row could be read
        std::vector<std::string> NotTold;    ///< see OlderCachesNotTold
        std::string Failed;                  ///< why this database could not store them; empty when it could
    };
    /// Takes over the queues of `olderCaches` and moves the rows to those files' failed lists. Each file is copied
    /// before this connection is held, and nobody else can open it until both databases are done. The caller runs the
    /// one-time row migrations afterwards: the rows carry an older version's keys. Throws when nothing can be taken
    /// over now. Worker thread; `abort` ends it before the next file.
    TakeOverResult TakeOverOlderQueues(const std::vector<std::string>& olderCaches, const std::string& handedOverNote,
                                       const std::atomic<bool>* abort = nullptr);
    /// True once a write transaction or a queue read or write on this connection failed with a corruption code
    /// (`SQLITE_CORRUPT` / `SQLITE_NOTADB`). A latch: it never clears on this object, because the file may be damaged
    /// even when the next statement works; a repair opens a new manager. Any thread, no SQLite.
    bool CorruptionSuspected() const noexcept { return corruptionSuspected_.load(std::memory_order_acquire); }
    /// The last rebuild recorded in the file, from this or an earlier launch. False when none was recorded.
    bool ReadLastRecoveryReport(smatchet::persistence::LocalCacheRecoveryReport& out);
    /// The format version stamped in the file (`PRAGMA user_version`; see `CacheFormatVersionPure.h`). After a normal
    /// open this is `kCacheFormatVersion`, or higher when a newer build wrote the file. Worker threads only. Throws
    /// on a database error.
    int ReadFormatVersion();

    // ---- Retention of unused cache namespaces (LocalCacheManager_Retention.cpp), worker threads only ----
    // A namespace is one backend key's rows in the cache tables (tickets, field values, sync meta, saved lookups). The
    // queue tables (pending_*, *_dead) and left_view_history are never read for deletion or touched by any of this.

    /// Every namespace found in the cache tables or stamped in `cache_namespace_seen`, with when the sweep last saw
    /// it and whether a live queue table holds a row for it. One bounded pass (an index skip-scan per table).
    std::vector<smatchet::persistence::CacheNamespaceStat> LoadCacheNamespaceStats();
    /// Records that `keys` were in use at `nowSec` (one transaction). Empty keys are skipped.
    void StampCacheNamespacesSeen(const std::vector<std::string>& keys, std::int64_t nowSec);

    enum class CachePurgeStop : std::uint8_t { None, Requested, KeyLive, QueuedRows };
    struct CachePurgeResult {
        std::size_t TicketsDeleted = 0;
        std::size_t OtherRowsDeleted = 0;
        /// Why the purge ended early; `None` means the namespace is gone (its stamp too).
        CachePurgeStop Stopped = CachePurgeStop::None;
    };
    /// Deletes the cache rows of namespace `key` in transactions of at most `chunkRows` tickets (or other rows). Before
    /// each chunk `shouldStop` and then `isKeyLive(key)` are asked, outside the connection guard (they may take other
    /// locks); the chunk itself re-checks, in its own transaction, that no live queue table holds a row for the key
    /// and stops if one does. Every chunk removes whole tickets (rows, field values, rich values, meta), so a stop
    /// at any point leaves no orphans; the stamp goes last, so an interrupted purge resumes at the next sweep.
    CachePurgeResult PurgeCacheNamespace(const std::string& key, std::size_t chunkRows,
                                         const std::function<bool()>& shouldStop,
                                         const std::function<bool(const std::string&)>& isKeyLive);
    // Retention of single rows (#3169): a row stays cached for 30 days after it was last saved or the tracker last
    // listed it (`ticket_last_seen`), whether or not a view still returns it.
    void MarkTicketsSeen(const std::string& backendKey, const std::vector<std::string>& ids,
                         std::int64_t nowSec) override;
    /// Removes rows the tracker says are deleted, in bounded transactions. A row that a live queue table still holds an
    /// offline write for stays, without its tracker version and marked as last seen long ago, so the clean-up takes it
    /// once the write has left the queue. Returns how many rows stayed for that reason.
    std::size_t DeleteTicketsGoneFromTracker(const std::string& backendKey, const std::vector<std::string>& ids);
    struct RowExpiryResult {
        std::size_t TicketsDeleted = 0;
        std::size_t ClocksStarted = 0; ///< rows that had no usable stamp and got `nowSec`
        bool Interrupted = false;      ///< `shouldStop` ended the run
    };
    /// One bounded clean-up of namespace `backendKey`: gives every row without a usable stamp the stamp `nowSec`, then
    /// deletes at most `maxTickets` rows last seen more than kCachedRowMaxAgeSec before `nowSec`, 500 per transaction.
    /// The transaction that deletes a row also checks its stamp, its last sync, and that no live queue table holds an
    /// offline write for it. `shouldStop` is asked before each transaction, outside the connection guard.
    RowExpiryResult ExpireUnseenTickets(const std::string& backendKey, std::int64_t nowSec, std::size_t maxTickets,
                                        const std::function<bool()>& shouldStop);
    /// Hands free pages back to the file in steps of 256 pages, each in its own hold of the connection guard, until
    /// none is left or `shouldStop` says so (asked between steps, outside the guard). A no-op on a file that was not
    /// created with incremental auto-vacuum (every file older than this feature) and on a memory database. Never a full
    /// VACUUM. Returns the pages freed.
    std::size_t IncrementalVacuumStep(const std::function<bool()>& shouldStop);
    /// A mutable `cache_meta` VALUE (not a set-once flag): false when the key is absent.
    bool TryGetCacheMetaValue(const std::string& key, std::string& out);
    void SetCacheMetaValue(const std::string& key, const std::string& value);

    /** Generic `cache_meta` flag helpers used by one-shot migration sweeps. */
    bool HasCacheMetaFlag(const std::string& key) override;
    void SetCacheMetaFlag(const std::string& key) override;

    // Pending actions (comments / worklogs / watch) — LocalCacheManager_PendingActions.cpp.
    std::int64_t EnqueuePendingAction(const std::string& backendKey, const std::string& kind,
                                      const std::string& issueKey, const std::string& payloadJson,
                                      const std::string& state) override;
    std::vector<PendingActionRecord> LoadPendingActions() override;
    void UpdatePendingAction(std::int64_t id, const std::string& state, int attempts,
                             const std::string& lastError) override;
    bool TakeOverPendingActionClaim(std::int64_t id, std::int64_t staleClaimedAtEpochSec, int attempts,
                                    const std::string& lastError) override;
    bool TransitionPendingAction(std::int64_t id, const std::string& fromState, const std::string& toState,
                                 int attempts, const std::string& lastError) override;
    void DeletePendingAction(std::int64_t id) override;
    void ArchivePendingAction(std::int64_t id, const std::string& terminalReason,
                              const std::string& terminalError) override;
    std::vector<DeadPendingAction> LoadDeadPendingActions() override;
    bool RestoreDeadPendingAction(std::int64_t originalId) override;
    void DeleteDeadPendingAction(std::int64_t deadId) override;
    // Discard with Undo — LocalCacheManager_QueueDiscards.cpp.
    bool DiscardPendingRow(SyncQueue queue, std::int64_t id) override;
    bool UndoDiscardedRow(SyncQueue queue, std::int64_t id) override;
    bool DeleteDiscardedRow(SyncQueue queue, std::int64_t id) override;
    bool HasPendingRow(SyncQueue queue, std::int64_t id) override;
    bool ReassignPendingRow(SyncQueue queue, std::int64_t id, const PendingRowAccount& from,
                            const PendingRowAccount& to) override;
    std::vector<DeadPendingCreate> LoadDeadPendingCreates() override;
    size_t GetDeadPendingCreateCount() override;

    /**
     * One-time: delete legacy `pending_creates` rows already at retry cap (pre dead-letter).
     * Persists a meta flag per database file.
     */
    size_t RunOneTimeLegacyDropPendingAtMaxAttempts();

    /** Restore latest dead-letter row for this original pending id back to active queue
     * (attempts=0), preserving the row's original `backend_key` — never a focused context's
     * key. The fresh-create scrub (`IssueDraftHelpers::ScrubFreshCreatePayload`: a new
     * issue loses stray issuekey/key field values, an update keeps its key) is applied to
     * the archived payload INSIDE the single restore transaction; an unparseable payload restores verbatim (the replay
     * tick terminally dead-letters real garbage). */
    bool RestoreDeadPendingCreate(std::int64_t originalPendingId) override;

    /** Restore latest dead-letter field-edit row for this original pending id back to the
     * active queue (attempts=0), preserving `backend_key` and both merge bases. Mirrors
     * `RestoreDeadPendingCreate`. */
    bool RestoreDeadPendingFieldEdit(std::int64_t originalPendingId) override;

    /** Permanently remove a dead-letter row (user discard). */
    std::vector<std::int64_t> DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) override;

    std::int64_t AddPendingFieldEdit(const PendingFieldEditRecord& edit) override;
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override;
    void UpdatePendingFieldEdit(std::int64_t id, int attempts, const std::string& lastError) override;
    bool DeletePendingFieldEdit(std::int64_t id) override;
    /// Mark a pending field edit as having a 3-way merge conflict; stores the context JSON for the UI.
    void MarkFieldEditConflict(std::int64_t id, const std::string& contextJson) override;
    /// Clear the conflict flag and replace the payload with the user-resolved version.
    void ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedPayloadJson) override;
    void ArchivePendingFieldEdit(std::int64_t id, const std::string& terminalReason,
                                 const std::string& terminalError) override;
    std::vector<DeadPendingFieldEdit> LoadDeadPendingFieldEdits() override;
    std::vector<std::int64_t> DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) override;

    // ILookupCache (LocalCacheManager_Lookup.cpp): offline read-side lookups, worker threads only.
    bool UpsertLookup(const std::string& backendKey, const std::string& kind, const std::string& cacheKey,
                      const std::string& payloadJson) override;
    bool TryGetLookup(const std::string& backendKey, const std::string& kind, const std::string& cacheKey,
                      LookupCacheRow& out) override;
    std::vector<LookupCacheRow> LoadLookups(const std::string& backendKey, const std::string& kind) override;
    bool DeleteLookup(const std::string& backendKey, const std::string& kind, const std::string& cacheKey) override;
    /// One `lookup_cache` row of `kind` read across every backend namespace (LoadLookupsAllBackends).
    struct BackendLookupRow {
        std::string BackendKey;
        std::string CacheKey;
        std::string PayloadJson;
        std::int64_t UpdatedAtEpochSec = 0;
    };
    /// Concrete only (not on ILookupCache): in ONE transaction, deletes every row of (`kind`, `cacheKey`) in every
    /// backend namespace and inserts one row per entry of `payloadByBackendKey` (backend key -> payload). An empty map
    /// just deletes. Worker threads only. False when nothing was committed (logged).
    bool ReplaceLookupRowsForCacheKey(const std::string& kind, const std::string& cacheKey,
                                      const std::map<std::string, std::string>& payloadByBackendKey);
    /// Concrete only: every row of `kind` in every backend namespace, ordered by (backend key, cache key). Worker
    /// threads only. Throws on a read failure, never a partial list (the ILookupCache::LoadLookups contract).
    std::vector<BackendLookupRow> LoadLookupsAllBackends(const std::string& kind);

    // History of issues that left a view (LocalCacheManager_LeftViewHistory.cpp), worker threads only.
    /// In one transaction: inserts `rows` (setting each row's id), saves the view's listing, and trims the history
    /// to the newest `maxRows`. `listingSavedAtUnixSec` is when the tracker last answered the whole listing: a partial
    /// update keeps the earlier time. False when nothing was committed.
    bool CommitLeftViewDepartures(std::vector<smatchet::LeftViewRecord>& rows, int maxRows,
                                  const std::string& backendKey, const std::string& viewId,
                                  const std::string& listingJson, std::int64_t listingSavedAtUnixSec);
    /// Newest first.
    std::vector<smatchet::LeftViewRecord> LoadLeftViewRows(int maxRows);
    /// Writes the reason columns plus kind, browse URL and summary of the row with `row.id`.
    bool UpdateLeftViewReason(const smatchet::LeftViewRecord& row);
    bool DeleteLeftViewRow(std::int64_t id);
    /// Deletes the rows `isCleared` accepts, given their backend key and web address.
    bool ClearLeftViewRows(const std::function<bool(const std::string&, const std::string&)>& isCleared);

#if defined(SMATCHET_WITH_AI)
    // ---------------- AI chat persistence (Phase 3 of ai-chat-claude-desktop-parity) ----------------
    // All writes routed through `smatchet::ai::chat_persist` worker so the UI thread
    // never blocks on SQLite. Schema is additive (`CREATE TABLE IF NOT EXISTS`); old
    // DBs auto-upgrade without a schema-version probe. Failures degrade to in-memory-
    // only — every call wraps in try/catch and logs `LOG_WARN` on failure. Pinned rows
    // are exempt from `TrimChatMessages` so user-bookmarked context survives growth.
    /// @return newly-inserted row id, or -1 on failure.
    std::int64_t AppendChatMessage(const AiMessage& msg);
    /// Flips the `pinned` column for `id`. No-op + WARN if `id` is absent.
    void UpdateChatMessagePin(std::int64_t id, bool pinned);
    /// Loads every pinned row plus the `cap` most-recent others, as TrimChatMessages keeps them (sorted ascending by id
    /// so the UI displays in chronological order). `outMessages[i]` and `outIds[i]` are parallel — the row id at the
    /// same index identifies the SQLite row for that message.
    /// @return false when the read failed; both vectors are empty then, but rows may be stored.
    bool LoadChatMessages(std::size_t cap, std::vector<AiMessage>& outMessages, std::vector<std::int64_t>& outIds);
    /// Removes every row from the chat table (user-driven Clear Chat).
    void ClearChatMessages();
    /// Keeps the most-recent `maxRows` non-pinned rows + every pinned row. Idempotent.
    void TrimChatMessages(std::size_t maxRows);
#endif

  private:
    friend struct LocalCacheManagerTestAccess;

    /// The connection, for the holder of `guard` (a guard of ANOTHER manager throws `std::logic_error`).
    SQLite::Database& conn(const ConnGuard& guard);

    /// Run `body(guard, db)` in one transaction, retrying the whole attempt on a transient BUSY/LOCKED, and return
    /// its value. Defined in LocalCacheManagerInternal.h (private to the LocalCacheManager*.cpp files). The body
    /// can run more than once: it returns its outputs, never writes through a captured reference, and does no
    /// non-SQLite side effect.
    template <typename Body>
    auto RunTxn_(const char* op,
                 Body&& body) -> decltype(body(std::declval<const ConnGuard&>(), std::declval<SQLite::Database&>()));

    /// RunTxn_ for the offline queue: the commit is on the disk when it returns (`synchronous=FULL`), so a power loss
    /// neither drops a change the user was told is queued nor sends a claimed row again. Every write of a `pending_*`
    /// table after the open. Costs a disk flush: worker threads only.
    template <typename Body>
    auto RunDurableTxn_(const char* op, Body&& body) -> decltype(body(std::declval<const ConnGuard&>(),
                                                                      std::declval<SQLite::Database&>()));

    /// Both of the above.
    template <typename Body>
    auto RunTxnWith_(bool durable, const char* op, Body&& body) -> decltype(body(std::declval<const ConnGuard&>(),
                                                                                 std::declval<SQLite::Database&>()));

    /// DeletePending*: the live row, and its discarded copy when the user discarded it while it was being sent.
    bool DeleteQueueRow_(const char* op, SyncQueue queue, std::int64_t id);
    /// Runs `sql` (one dead_id parameter) for every id in one transaction; returns the ids that had a row.
    std::vector<std::int64_t> DeleteDeadRows_(const char* op, const char* sql,
                                              const std::vector<std::int64_t>& deadIds);
    /// ArchivePending* of a row that is not live: true when it had been discarded, its copy now being an ordinary dead
    /// letter with this reason and (when not empty) this error.
    static bool ArchiveDiscardedCopy_(const ConnGuard& guard, SQLite::Database& db, SyncQueue queue, std::int64_t id,
                                      const std::string& terminalReason, const std::string& terminalError);

    // The helpers below take the guard first: they run inside a public method's guard, never take their own, and so
    // can be called from one without re-entering the lock.
    /// Write one ticket's rows via the cached prepared statements. The caller owns the enclosing
    /// SQLite::Transaction (SaveTicket / SaveTickets). See the .cpp.
    void writeTicketRows_(const ConnGuard& guard, const std::string& backendKey, const CachedTicket& ticket);
    /// The project-board values stored for one ticket (LazyEnrichmentCarryForwardPure.h).
    std::vector<std::pair<std::string, std::string>>
    readBoardFields_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId);
    /// Read one ticket's rows (false when absent); no transaction needed.
    bool readTicketRows_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId,
                         CachedTicket& out);
    /// Read the rows of `ids[0..count)` (1..150 DISTINCT ids) with three IN-list statements, appending the ones that
    /// exist to `out` in `ids` order. The caller holds the guard and, for a consistent view, a read snapshot.
    void readTicketRowsChunk_(const ConnGuard& guard, const std::string& backendKey, const std::string* ids,
                              std::size_t count, std::vector<CachedTicket>& out);
    /// `ticket_sync_meta` helpers (they use cached statements).
    void deleteSyncMeta_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId);
    bool readSyncMeta_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId,
                       TicketSyncMeta& out);
    void writeSyncMeta_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId,
                        const TicketSyncMeta& meta);
    /// Stamps one cached ticket as seen at `nowSec`, unless its stamp is less than kRowSeenRefreshSec older. A no-op
    /// for an id that is not cached. The caller owns the transaction.
    void markTicketSeen_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId,
                         std::int64_t nowSec);
    /// Delete one ticket's rows + meta inside the caller's transaction.
    void deleteTicketRows_(const ConnGuard& guard, const std::string& backendKey, const std::string& ticketId);
    enum class CarryOver : std::uint8_t { Settled, StillOwed };
    /// Takes over the queue rows of every file `<db>.queue-owed` names (LocalCacheManager_QueueCarryOver.cpp). What
    /// cannot be taken over now stays in the list for the next open. Never throws.
    void SettleOwedQueues_(const ConnGuard& guard) noexcept;
    /// The same for one file, in one durable transaction that also stores the receipt, so a repeat copies nothing
    /// twice.
    CarryOver SettleOneOwedQueue_(const ConnGuard& guard, const smatchet::persistence::OwedQueueSource& source);
    /// Copies the queue tables of a working copy (LocalCacheManager_Salvage.cpp).
    struct CarryRun {
        bool HadWal = false;
        bool Damaged = false;                ///< the user hears about it even when every row came across
        bool Recorded = false;               ///< RecordRecovery_ ran, in the transaction that stored the receipt
        std::vector<std::string> Incomplete; ///< tables that did not come across whole
        std::int64_t QueuedRows = 0;
        std::int64_t ParkedRows = 0; ///< in the failed list: an earlier copy may have been sent from elsewhere
        bool OnRequest = false;      ///< the caller tells the user; this is no repair to report at later starts
    };
    struct WorkingQueues; // a working copy ready to be read (LocalCacheManagerInternal.h)
    /// Opens the working copy and asks the other databases its records and markers name, which can take seconds and
    /// needs no lock. Null when the rows have to stay where they are for now.
    std::unique_ptr<WorkingQueues> OpenWorkingQueues_(const std::string& workingPath,
                                                      const smatchet::persistence::OwedQueueSource& source,
                                                      const std::vector<smatchet::persistence::QueueCopyRecord>& noted,
                                                      CarryRun& run, const std::atomic<bool>* abort) const;
    CarryOver CopyQueuesFromWorkingFile_(const ConnGuard& guard, WorkingQueues& queues,
                                         const smatchet::persistence::OwedQueueSource& source, CarryRun& run);
    /// Makes the working copy. StillOwed when it cannot be made now; `skip` when there is nothing to copy from it.
    CarryOver MakeWorkingCopy_(const smatchet::persistence::OwedQueueSource& source, const std::string& working,
                               CarryRun& run, bool& skip);
    /// The names of every table a salvage reads.
    static std::vector<std::string> AllSalvageTables();
    /// Settles what the state files and markers beside this database say about rows that moved to or from another one.
    void SettleQueues_(const ConnGuard& guard, const OpenOptions& options);
    /// Adds one damaged file's outcome to `recovery_` and stores the report.
    void RecordRecovery_(const ConnGuard& guard, const smatchet::persistence::OwedQueueSource& source,
                         const std::vector<std::string>& incomplete, std::int64_t queuedRows);
    void TakeOverOlderQueue_(const std::string& olderCache, const std::string& handedOverNote,
                             const std::atomic<bool>* abort, TakeOverResult& result);
    /// TellQueueSources for an open: throws when an older file is in use while rows of it wait here.
    void TellOlderCaches_(const ConnGuard& guard, const OpenOptions& options);
    std::vector<std::string> owedLegacyCaches_;
    std::vector<std::string> olderCachesNotTold_;
    smatchet::persistence::LocalCacheRecoveryReport recovery_;
    /// True while the constructor runs and its caller asked it to stop (OpenOptions::Abort).
    bool OpenAbortRequested_() const;
    /// `cache_meta` flag probe / set for code that already holds the guard (the public forms take their own).
    bool hasCacheMetaFlag_(const ConnGuard& guard, const std::string& key);
    void setCacheMetaFlag_(const ConnGuard& guard, const std::string& key);

    /// Apply WAL + synchronous pragmas + busy-timeout (best-effort; logs on failure).
    /// Re-runnable: called for the initial open and again after a corrupt-file rebuild.
    void ApplyWalPragmas(const ConnGuard& guard);
    /// Create/upgrade every cache table (additive-only schema). Re-runnable on a fresh
    /// file — the ctor calls it after quarantining + reopening an unreadable cache.
    void InitSchema(const ConnGuard& guard);
    /// Throws when a file this app did not import is not one of its caches.
    void RefuseForeignFile_(const ConnGuard& guard, const OpenOptions& options);
    /// Stamp an unstamped file with `kCacheFormatVersion`; the last step of InitSchema. Never throws and never fails
    /// the open: the stamp is a record, so a file that cannot be stamped now is stamped by a later open.
    void StampFormatVersion_(const ConnGuard& guard) noexcept;
    /// Create the lookup_cache table (Pillar 6 offline reads); called from InitSchema.
    void InitLookupCacheSchema_(const ConnGuard& guard);
    /// Create the left_view_history table; called from InitSchema.
    void InitLeftViewHistorySchema_(const ConnGuard& guard);
    /// Create the pending_actions tables (Pillar 6 offline writes) and turn rows left in `sending`
    /// by an interrupted run into `ambiguous`; called from InitSchema.
    void InitPendingActionsSchema_(const ConnGuard& guard);
    /// Recover from a genuinely-corrupt cache file (ctor caught SQLITE_NOTADB / SQLITE_CORRUPT
    /// from InitSchema): note in `<db>.queue-owed` that its queues are owed, release the handle, quarantine the bad
    /// file
    /// + its WAL sidecars to `<db>.corrupt-<ts>`, reopen a fresh DB on the same path, and re-init. The constructor then
    /// settles the debt. A throw here is an environment fault and propagates; whatever had moved by then is still owed.
    /// (Re)opens the file at `dbPath_` as this object's connection.
    void OpenAt_(const ConnGuard& guard);
    /// Opens the path once more, now that nobody else is rebuilding it. False when the file there is still damaged.
    bool AdoptIfRebuilt_(const ConnGuard& guard);
    enum class RebuildCause : std::uint8_t {
        Unreadable,  ///< the file does not open; another process may have rebuilt it meanwhile
        QueueDamage, ///< it opens, but its queue tables are damaged
        Repair       ///< the user asked for it
    };
    void RebuildFreshAfterCorruption(const ConnGuard& guard, const std::string& reason, const OpenOptions& options,
                                     RebuildCause cause);
    /// Raises the corruption latch for a failed `op` (logged once per object, however many writes then fail).
    void NoteCorruption_(const char* op, const char* what) noexcept;
    /// Raises the latch when `ex` is SQLite's and carries a corruption code. For a path that catches its own exceptions
    /// (the queues, the retention vacuum) and so cannot rely on `RunTxn_` to do it.
    void NoteIfCorruption_(const char* op, const std::exception& ex) noexcept;
    /// The queues' error contract: a failure raises the latch when it is corruption, is logged with its row id, and
    /// goes on to the caller, which counts it.
    template <typename Fn> auto LoggedQueueOp_(const char* op, std::int64_t id, Fn&& fn) -> decltype(fn());
    std::atomic<bool> corruptionSuspected_{false};

    /// Sets CloseSignal() when destroyed. Declared first so it is destroyed last: by then `db_` and every prepared
    /// statement are gone, so the signal means the connection is really closed.
    struct CloseNotifier {
        std::shared_ptr<LocalCacheCloseSignal> Signal = std::make_shared<LocalCacheCloseSignal>();
        CloseNotifier() = default;
        CloseNotifier(const CloseNotifier&) = delete;
        CloseNotifier& operator=(const CloseNotifier&) = delete;
        ~CloseNotifier() { Signal->Set(); }
    };
    CloseNotifier closeNotifier_;

    /// OpenOptions::KeepAlive: declared before `db_`, so it goes after the connection is closed.
    const std::shared_ptr<void> keepAlive_;

    /// On-disk cache path, retained so the ctor's corrupt-file rebuild can reopen the
    /// same location after quarantining the bad file. Declared before `db_` so it is
    /// initialised first (the `db_` member's path argument reads it).
    const std::string dbPath_;
    /// Names this cache connection as the claimer of the `sending` rows it writes, so another process's claims are not
    /// mistaken for ours (and ours are not flipped by a second Smatchet starting up). Fresh per connection.
    static std::string MakeClaimToken_();
    const std::string claimToken_ = MakeClaimToken_();
    /// Busy-wait state of the interruptible open (see OpenOptions); only non-null while the constructor runs.
    lcm_detail::OpenBusyState* openBusy_ = nullptr;
    /// The one connection. Reachable only through `conn(guard)`; opened FULLMUTEX, but SQLite's own mutex only
    /// serializes single calls, so a whole operation (a transaction, a prepared statement's bind-step-reset cycle)
    /// is serialized by `connMutex_` below.
    SQLite::Database db_;

    /// Serializes every operation on `db_` and the cached statements below: ONE non-recursive mutex, held by a
    /// `ConnGuard` for the whole of each public method. A transaction on the shared connection otherwise absorbs
    /// another thread's concurrent writes, and a rollback undoes them; SQLite forbids a nested BEGIN on one
    /// connection. The thread currently holding it is recorded in `connOwner_` so a same-thread re-entry throws.
    mutable std::mutex connMutex_;
    mutable std::atomic<std::thread::id> connOwner_{std::thread::id()};
    static_assert(std::is_trivially_copyable<std::thread::id>::value,
                  "connOwner_ is a std::atomic<std::thread::id>: the id must be trivially copyable");

    // Cached prepared statements for the hot paths: ticket save and read. Each slot is prepared on first use and
    // reset with its bindings cleared before every bind cycle. A sqlite3_stmt is not safe to share across threads
    // even on a FULLMUTEX connection, because the bound parameters and the result cursor belong to the statement,
    // so the slots are only touched under the connection guard.
    SQLite::Statement& stmt(const ConnGuard& guard, std::unique_ptr<SQLite::Statement>& slot, const char* sql);

    std::unique_ptr<SQLite::Statement> stmt_save_upsert_ticket_;
    std::unique_ptr<SQLite::Statement> stmt_save_delete_fields_;
    std::unique_ptr<SQLite::Statement> stmt_save_insert_field_;
    std::unique_ptr<SQLite::Statement> stmt_save_delete_rich_;
    std::unique_ptr<SQLite::Statement> stmt_save_insert_rich_;
    std::unique_ptr<SQLite::Statement> stmt_get_exists_;
    std::unique_ptr<SQLite::Statement> stmt_get_fields_;
    std::unique_ptr<SQLite::Statement> stmt_get_board_fields_;
    std::unique_ptr<SQLite::Statement> stmt_get_rich_;
    std::unique_ptr<SQLite::Statement> stmt_get_exists_in_; // IN-list forms for readTicketRowsChunk_
    std::unique_ptr<SQLite::Statement> stmt_get_fields_in_;
    std::unique_ptr<SQLite::Statement> stmt_get_rich_in_;
    std::unique_ptr<SQLite::Statement> stmt_meta_read_;
    std::unique_ptr<SQLite::Statement> stmt_meta_write_;
    std::unique_ptr<SQLite::Statement> stmt_meta_delete_;
    std::unique_ptr<SQLite::Statement> stmt_delete_ticket_;
    std::unique_ptr<SQLite::Statement> stmt_seen_mark_;
    std::unique_ptr<SQLite::Statement> stmt_seen_delete_;
};
