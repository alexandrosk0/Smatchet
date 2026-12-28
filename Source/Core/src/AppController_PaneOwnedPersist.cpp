// AppController_PaneOwnedPersist.cpp — each pane's owned id set across restarts (cache-hardening RP-4).
//
// The owned id set is what PaneOwnedTicketIdStore records: the ids a pane's own syncs admitted, which scope the pane's
// read of the shared cache namespace and keep its rows from ageing out of the cache. It is NOT the change monitor's
// tracked set, which stays session-only. Saved as `lookup_cache` rows of kind `pane_owned_ids` (backend key, pane id)
// -> {"v":1,"ids":[...]}, written by a serial persist drain off the UI thread and read back once per process by one
// blocking restore across every backend (the Persistence AGENTS.md exception to LoadSavedRowsOnce).

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=companion TU defining the AppController owned-id-set persistence methods (RP-4) needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "ConfigManager.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "Sync/PaneOwnedIdsPayloadPure.h"

#include <atomic>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace paneowned = smatchet::paneowned;

/// One saved row, decoded before any lock is taken (a payload can be up to 4 MiB).
struct DecodedPaneOwnedRow {
    std::string BackendKey;
    std::string PaneId;
    bool Readable = false;
    std::shared_ptr<const std::vector<std::string>> Saved; ///< what paneOwnedSaved_ keeps
    std::vector<std::string> Seed;                         ///< the store's own copy, moved in under the lock
};

std::vector<DecodedPaneOwnedRow> DecodePaneOwnedRows(std::vector<LocalCacheManager::BackendLookupRow>& rows) {
    std::vector<DecodedPaneOwnedRow> out;
    out.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        DecodedPaneOwnedRow row;
        row.BackendKey = std::move(rows[i].BackendKey);
        row.PaneId = std::move(rows[i].CacheKey);
        std::vector<std::string> ids;
        row.Readable = paneowned::DecodePaneOwnedIds(rows[i].PayloadJson, ids);
        std::string().swap(rows[i].PayloadJson);
        if (row.Readable) {
            row.Seed = ids;
            row.Saved = std::make_shared<const std::vector<std::string>>(std::move(ids));
        } else {
            // Unreadable: the drain rewrites the pane without it.
            LOG_WARN("AppController: skipped an unreadable saved owned id set (pane '%s', key '%s')",
                     row.PaneId.c_str(), row.BackendKey.c_str());
        }
        out.push_back(std::move(row));
    }
    return out;
}

bool IsSessionOnly(std::uint8_t state) {
    return state == static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::SessionOnly);
}

/// Clears a flag when the last copy of the closure holding it goes, whether the closure ran or was dropped unrun.
struct ClearFlagOnRelease {
    std::atomic<bool>* Flag;
    explicit ClearFlagOnRelease(std::atomic<bool>* flag) : Flag(flag) {}
    ~ClearFlagOnRelease() { Flag->store(false); }
    ClearFlagOnRelease(const ClearFlagOnRelease&) = delete;
    ClearFlagOnRelease& operator=(const ClearFlagOnRelease&) = delete;
};

} // namespace

bool AppController::PaneOwnedIdsKnown_() const {
    // A session-only cache is memory: nothing was saved there before this launch, so there is nothing to wait for.
    return paneOwnedRestoreSettled_.load() || IsSessionOnly(localCacheState_.load(std::memory_order_acquire));
}

void AppController::LaunchPaneOwnedRestore_() {
    // Any thread: no SQLite here; the restore reads on a worker.
    if (paneOwnedRestoreSettled_.load()) {
        LOG_TRACE("cache.paneowned: restore already settled; posting the persist drain");
        PostPaneOwnedPersistDrain_(); // a publish: marks a withdrawn cache or a failed write left behind go out now
        return;
    }
    if (IsSessionOnly(localCacheState_.load(std::memory_order_acquire))) {
        LOG_TRACE("cache.paneowned: restore not launched: the cache is session-only");
        return;
    }
    if (paneOwnedRestoreLaunched_.exchange(true)) {
        return; // one is on its way; a caller that needs the sets now waits for it in EnsurePaneOwnedIdsRestored_
    }
    LOG_TRACE("cache.paneowned: restore launched on a worker");
    try {
        const std::shared_ptr<ClearFlagOnRelease> inFlight =
            std::make_shared<ClearFlagOnRelease>(&paneOwnedRestoreLaunched_);
        if (paneOwnedRestoreLaunchCounterForTest_) {
            paneOwnedRestoreLaunchCounterForTest_->fetch_add(1, std::memory_order_relaxed);
        }
        LaunchBackgroundTask([this, inFlight]() {
            /* PILLAR2_WORKER_ONLY */ // est-latency: one indexed SELECT of a few rows per pane - off the UI thread
            (void)inFlight;           // held for its release: the next launch may start once this closure is gone
            EnsurePaneOwnedIdsRestored_();
        });
    } catch (const std::exception& ex) {
        // The next refresh worker restores instead (it calls the same one-shot); no old row is removed until then.
        paneOwnedRestoreLaunched_.store(false);
        LOG_WARN("AppController: the pane-owned id restore did not start: %s", ex.what());
    }
}

std::set<std::string> AppController::existingPaneIds_(const PersistentPanesFile& panes) const {
    std::set<std::string> ids;
    if (panes.FromUnreadableFile || panes.Panes.empty()) {
        return ids; // unknown
    }
    for (const GridPaneDescriptor& pane : panes.Panes) {
        ids.insert(pane.Id);
    }
    std::lock_guard<std::mutex> lock(gridContextsMutex_);
    for (const auto& entry : gridContexts_) {
        // A new pane can be live before the file names it. The default context is there without a tab of its own, so
        // only the file says whether that tab exists.
        if (entry.first != kDefaultPaneId) {
            ids.insert(entry.first);
        }
    }
    return ids;
}

void AppController::EnsurePaneOwnedIdsRestored_() {
    if (paneOwnedRestoreSettled_.load()) {
        return;
    }
    if (IsSessionOnly(localCacheState_.load(std::memory_order_acquire)) || !std::atomic_load(&Cache)) {
        LOG_TRACE("cache.paneowned: restore unsettled: no cache file is open"); // checked again below, under the gate
        return;
    }
    // Read before the gate: gridContextsMutex_ is the outermost lock.
    const std::set<std::string> existing = existingPaneIds_(ConfigManager::LoadPanesFromDisk());
    std::size_t restored = 0;
    std::size_t skipped = 0;
    {
        // The blocking gate: a second caller waits here until the first one has seeded the store.
        std::lock_guard<std::mutex> gate(paneOwnedRestoreMutex_);
        if (paneOwnedRestoreSettled_.load()) {
            return;
        }
        if (IsSessionOnly(localCacheState_.load(std::memory_order_acquire))) {
            LOG_TRACE("cache.paneowned: restore unsettled: the cache is session-only");
            return; // memory only: the file's sets are restored when StartReopenLocalCache publishes it
        }
        const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
        if (!cache) {
            LOG_TRACE("cache.paneowned: restore unsettled: no cache is open yet");
            return; // not open yet: the open's publish launches the restore again
        }
        // Re-read the state after the cache: FinishStartupCacheOpen_ publishes Cache a few lines before it sets the
        // status, so a cache seen while the state still reads Opening may be a session-only :memory: one (or the old
        // cache during a reopen). Settling on it would let old rows go without the file's sets; Finish
        // launches the restore again once the status is set.
        const std::uint8_t stateAfterLoad = localCacheState_.load(std::memory_order_acquire);
        if (IsSessionOnly(stateAfterLoad) ||
            stateAfterLoad == static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::Opening)) {
            LOG_TRACE("cache.paneowned: restore unsettled: the cache state is %s",
                      IsSessionOnly(stateAfterLoad) ? "SessionOnly" : "Opening");
            return;
        }
        std::vector<LocalCacheManager::BackendLookupRow> rows;
        try {
            rows = cache->LoadLookupsAllBackends(paneowned::kPaneOwnedIdsKind);
        } catch (const std::exception& ex) {
            // Not settled: a read that never happened is not a result (Pillar 6). Settling here would let
            // old rows go without the saved sets, and let the drain replace rows it never read. The next
            // refresh worker, cache publish or finished sync tries again; until then both keep waiting.
            LOG_WARN("AppController: the saved pane-owned id sets could not be read (retried later): %s", ex.what());
            return;
        }
        LOG_TRACE("cache.paneowned: restore read %zu saved row(s)", rows.size());
        std::vector<DecodedPaneOwnedRow> decoded = DecodePaneOwnedRows(rows); // no lock held: Pillar 2
        {
            std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
            for (std::size_t i = 0; i < decoded.size(); ++i) {
                DecodedPaneOwnedRow& row = decoded[i];
                if (!row.Readable) {
                    paneOwnedDirty_[row.PaneId];
                    ++skipped;
                    continue;
                }
                if (!existing.empty() && existing.count(row.PaneId) == 0u) {
                    // A tab the user closed: its rows are nobody's, and its mark makes the drain delete the saved set.
                    LOG_TRACE("cache.paneowned: restore skipped pane '%s' key '%s': the pane was closed",
                              row.PaneId.c_str(), row.BackendKey.c_str());
                    paneOwnedDirty_[row.PaneId];
                    ++skipped;
                    continue;
                }
                const std::map<std::string, PaneOwnedDirty>::const_iterator pending = paneOwnedDirty_.find(row.PaneId);
                if (pending != paneOwnedDirty_.end() && pending->second.ClearSaved) {
                    // The pane id was recycled for a new pane before this ran: the old pane's set is not its own. The
                    // erase's drain deletes the row.
                    LOG_TRACE("cache.paneowned: restore skipped pane '%s' key '%s': the pane id was recycled",
                              row.PaneId.c_str(), row.BackendKey.c_str());
                    ++skipped;
                    continue;
                }
                const std::map<std::string, std::string>::const_iterator live = paneOwnedLiveKey_.find(row.PaneId);
                if (live != paneOwnedLiveKey_.end() && live->second != row.BackendKey) {
                    // The pane already synced under another key this session: a row under an older key is an orphan
                    // that would pin another site's rows on every launch. The drain deletes it.
                    LOG_TRACE("cache.paneowned: restore skipped pane '%s' key '%s': the pane syncs under '%s' now",
                              row.PaneId.c_str(), row.BackendKey.c_str(), live->second.c_str());
                    paneOwnedDirty_[row.PaneId];
                    ++skipped;
                    continue;
                }
                // A set this session already saved for that key is newer and stays, also an empty one: a
                // Drop emptied the pane's set there this session, so the file's older row is not brought back.
                paneOwnedSaved_[row.PaneId].insert(std::make_pair(row.BackendKey, row.Saved));
                const std::size_t savedIds = row.Seed.size();
                const bool seeded = paneOwnedTicketIds_.SeedIfAbsent(row.BackendKey, row.PaneId, std::move(row.Seed));
                LOG_TRACE("cache.paneowned: restore pane '%s' key '%s': %zu id(s), %s", row.PaneId.c_str(),
                          row.BackendKey.c_str(), savedIds, seeded ? "seeded" : "kept the live set");
                if (seeded) {
                    ++restored;
                }
            }
        }
        paneOwnedRestoreSettled_.store(true);
    }
    LOG_INFO("AppController: restored %zu saved pane-owned id set(s) (%zu skipped).", restored, skipped);
    PostPaneOwnedPersistDrain_(); // the marks that waited for the restore, and the deletes of the skipped rows
}

void AppController::NotePaneOwnedDirtyLocked_(const std::string& paneId, PaneOwnedDirtyReason reason) {
    LOG_TRACE("cache.paneowned: mark pane '%s' (%s)", paneId.c_str(),
              reason == PaneOwnedDirtyReason::Erased ? "erased" : "changed");
    PaneOwnedDirty& dirty = paneOwnedDirty_[paneId];
    if (reason == PaneOwnedDirtyReason::Erased) {
        dirty.ClearSaved = true;
        paneOwnedSaved_.erase(paneId); // the old pane's sets go, whatever the new one records from here on
        paneOwnedLiveKey_.erase(paneId);
    }
}

void AppController::NotePaneOwnedLiveKeyLocked_(const std::string& paneId, const std::string& backendKey) {
    paneOwnedLiveKey_[paneId] = backendKey;
    const std::map<std::string, std::map<std::string, PaneOwnedIdsPtr>>::iterator pane = paneOwnedSaved_.find(paneId);
    if (pane == paneOwnedSaved_.end()) {
        return;
    }
    // A pane that moved to another site keeps no saved set for the old one: nothing would ever clear it, since the
    // pane's syncs now publish under the new key, and a sibling still on the old site would keep its rows pinned.
    for (std::map<std::string, PaneOwnedIdsPtr>::iterator it = pane->second.begin(); it != pane->second.end();) {
        if (it->first != backendKey) {
            pane->second.erase(it++);
        } else {
            ++it;
        }
    }
}

void AppController::NotePaneOwnedDroppedLocked_(const std::string& paneId, const std::string& backendKey,
                                                const std::vector<std::string>& dropped, bool emptiedStore) {
    NotePaneOwnedDirtyLocked_(paneId, PaneOwnedDirtyReason::Changed);
    // The dropped ids are the ones the pane must stop claiming (left its view, purged by a 404), so they leave the
    // saved set too: a restart must not bring them back. A drop that empties the set saves an empty one under that key,
    // so a restart restores a pane that shows nothing; with no row at all it would read as "never synced" and show
    // every pane's rows of the site (#3153). The saved entry is not filtered for that: it may still be older than the
    // set the drop emptied (a Set the drain has not merged yet, or no entry at all before the restore), so filtering it
    // would keep ids the pane's latest Set had replaced.
    if (emptiedStore) {
        paneOwnedSaved_[paneId][backendKey] = std::make_shared<const std::vector<std::string>>();
        return;
    }
    const std::map<std::string, std::map<std::string, PaneOwnedIdsPtr>>::iterator pane = paneOwnedSaved_.find(paneId);
    if (pane == paneOwnedSaved_.end()) {
        return;
    }
    const std::map<std::string, PaneOwnedIdsPtr>::iterator saved = pane->second.find(backendKey);
    if (saved == pane->second.end() || !saved->second) {
        return;
    }
    const std::set<std::string> removed(dropped.begin(), dropped.end()); // only when there is a saved set to filter
    const std::vector<std::string>& ids = *saved->second;
    std::vector<std::string> kept;
    kept.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (removed.find(ids[i]) == removed.end()) {
            kept.push_back(ids[i]);
        }
    }
    if (kept.size() == ids.size()) {
        return; // none of the dropped ids was saved
    }
    saved->second = std::make_shared<const std::vector<std::string>>(std::move(kept)); // possibly empty, as above
}

void AppController::NotePaneOwnedChangedLocked_(const std::string& paneId, const std::string& backendKey,
                                                std::vector<std::string>&& emptiedFrom) {
    NotePaneOwnedDirtyLocked_(paneId, PaneOwnedDirtyReason::Changed);
    if (!emptiedFrom.empty()) {
        // The set this change emptied is gone from the store before the drain could read it: keep it here, as the
        // pane's last non-empty set under that key. Moved, never copied (Pillar 1: this runs on the UI thread too).
        paneOwnedSaved_[paneId][backendKey] = std::make_shared<const std::vector<std::string>>(std::move(emptiedFrom));
    }
}

void AppController::MergeNonEmptyPaneOwnedLocked_(const std::string& paneId,
                                                  std::map<std::string, std::vector<std::string>>&& current) {
    const std::map<std::string, std::string>::const_iterator live = paneOwnedLiveKey_.find(paneId);
    for (std::map<std::string, std::vector<std::string>>::iterator it = current.begin(); it != current.end(); ++it) {
        if (live != paneOwnedLiveKey_.end() && live->second != it->first) {
            continue; // a set under a key the pane no longer syncs: session-only, never saved again
        }
        if (!it->second.empty()) {
            // An emptied set (tombstone, Set/Drop to nothing) keeps the last non-empty one.
            paneOwnedSaved_[paneId][it->first] =
                std::make_shared<const std::vector<std::string>>(std::move(it->second));
        }
    }
}

void AppController::MarkAllPaneOwnedDirty_() {
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        for (std::map<std::string, std::map<std::string, PaneOwnedIdsPtr>>::const_iterator it = paneOwnedSaved_.begin();
             it != paneOwnedSaved_.end(); ++it) {
            paneOwnedDirty_[it->first]; // a pane already marked keeps its reason
        }
    }
    PostPaneOwnedPersistDrain_();
}

void AppController::PostPaneOwnedPersistDrain_() {
    if (!paneOwnedRestoreSettled_.load()) {
        LOG_TRACE("cache.paneowned: drain deferred: the restore has not settled");
        return; // the restore posts once it has settled: a write before it would replace rows it has not read
    }
    if (paneOwnedDrainQueued_.exchange(true)) {
        return; // the queued drain has not started yet and will pick this mark up
    }
    const std::string launchError = paneOwnedPersist_.Post([this]() { DrainPaneOwnedPersist_(); });
    if (!launchError.empty()) {
        // The task stays queued (it runs on the next post or the shutdown flush); let the next mark post again.
        paneOwnedDrainQueued_.store(false);
        LOG_WARN("AppController: saving the pane-owned id sets did not start: %s", launchError.c_str());
    }
}

void AppController::DrainPaneOwnedPersist_() {
    /* PILLAR2_WORKER_ONLY */           // est-latency: one small transaction per changed pane - off the UI thread
    paneOwnedDrainQueued_.store(false); // before the swap: a mark landing after it posts a new drain
    std::map<std::string, PaneOwnedDirty> work;
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        work.swap(paneOwnedDirty_);
    }
    if (work.empty()) {
        return;
    }
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    LOG_TRACE("cache.paneowned: drain: %zu marked pane(s), cache=%s", work.size(), cache ? "open" : "withdrawn");
    std::map<std::string, PaneOwnedDirty> failed;
    bool overtaken = false;
    for (std::map<std::string, PaneOwnedDirty>::const_iterator it = work.begin(); it != work.end(); ++it) {
        const std::string& paneId = it->first;
        if (!cache) {
            failed.insert(*it); // withdrawn by a recreate: kept for the publish that follows it
            continue;
        }
        // The store's lock alone (the copy runs on this worker), then the dirty lock.
        std::map<std::string, std::vector<std::string>> current = paneOwnedTicketIds_.SnapshotPane(paneId);
        if (paneOwnedDrainAfterSnapshotForTest_) {
            paneOwnedDrainAfterSnapshotForTest_(paneId);
        }
        std::map<std::string, PaneOwnedIdsPtr> toWrite;
        {
            std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
            if (paneOwnedDirty_.find(paneId) != paneOwnedDirty_.end()) {
                // Changed since the swap (every Set/Add/Drop/Forget/Erase marks under this lock): the snapshot may be
                // older than what that change kept in paneOwnedSaved_ (a set it emptied, ids it dropped, an erase), and
                // merging it would write the older state over the newer one. The newer mark's drain writes the pane.
                LOG_TRACE("cache.paneowned: drain skipped pane '%s': marked again since the swap", paneId.c_str());
                overtaken = true;
                continue;
            }
            MergeNonEmptyPaneOwnedLocked_(paneId, std::move(current)); // nothing changed since the copy
            const std::map<std::string, std::map<std::string, PaneOwnedIdsPtr>>::const_iterator saved =
                paneOwnedSaved_.find(paneId);
            if (saved != paneOwnedSaved_.end()) {
                toWrite = saved->second; // shared pointers: no ids are copied under the lock
            }
        }
        std::map<std::string, std::string> payloads;
        for (std::map<std::string, PaneOwnedIdsPtr>::const_iterator w = toWrite.begin(); w != toWrite.end(); ++w) {
            std::string payload;
            if (paneowned::EncodePaneOwnedIds(*w->second, payload)) {
                payloads[w->first] = std::move(payload);
            } else {
                LOG_WARN("AppController: the owned id set of pane '%s' (key '%s', %zu ids) is too large to save",
                         paneId.c_str(), w->first.c_str(), w->second->size());
            }
        }
        // An empty map deletes the pane's rows: an erase, or a pane that never had a non-empty set to keep.
        const bool written = cache->ReplaceLookupRowsForCacheKey(paneowned::kPaneOwnedIdsKind, paneId, payloads);
        LOG_TRACE("cache.paneowned: write pane '%s': %zu key row(s)%s -> %s", paneId.c_str(), payloads.size(),
                  payloads.empty() ? " (delete)" : "", written ? "ok" : "failed, kept marked");
        if (!written) {
            failed.insert(*it); // logged by the cache; an erase that never reached the file must not be forgotten
        }
    }
    if (overtaken) {
        PostPaneOwnedPersistDrain_(); // for a retirement, which marks without posting (a Set/Drop posted its own)
    }
    if (failed.empty()) {
        return;
    }
    // Marked again, not reposted here (a failing disk would spin): the next mark, cache publish or flush retries.
    std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
    for (std::map<std::string, PaneOwnedDirty>::const_iterator it = failed.begin(); it != failed.end(); ++it) {
        PaneOwnedDirty& dirty = paneOwnedDirty_[it->first];
        dirty.ClearSaved = dirty.ClearSaved || it->second.ClearSaved;
    }
}
