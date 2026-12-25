#pragma once

// PaneOwnedTicketIdStore — the per-pane owned-ticket-id book-keeping behind AppController's
// multi-pane cache scoping (pane-stale-delete-collision F4). The SQLite cache is ONE
// backend-keyed namespace shared by every pane (ADR-0018 decision 4), so a namespace-wide
// `GetAllTickets(backendKey)` has to be filtered back down to the ids the asking pane's own sync
// recorded, and the rows a pane holds must survive the clean-up of old rows. Extracted out of
// AppController so those two invariants — plus the three states an entry can be in (never
// recorded / recorded / forgotten) — are unit-testable without constructing the controller.
//
// Entry states, which the callers MUST keep distinct (issue #2063):
//   * absent   — this pane has never completed a sync. What the other panes hold is the best available seed; only
//                when no pane has a recorded set does the caller read the whole namespace, which also holds rows no
//                view returns any more (#3169).
//   * present  — the pane's last sync recorded exactly these ids; filter the read to them. An
//                EMPTY present entry is a tombstone (the pane was retired and revived) and means
//                "nothing of its own is recorded", NOT "fall back to the sibling union". What the pane held
//                before is still readable for its next showing (TryGetForDisplay).
// The store's own mutex is the INNERMOST lock in AppController's hierarchy — no other lock may be
// taken while it is held, which is why every method here is self-contained.

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {

class PaneOwnedTicketIdStore {
  public:
    /// Composite map key. '\n' cannot occur in a backend key (a tracker-type token) or a pane id
    /// (a ConfigManager_Panes identifier), so the join is unambiguous in both directions — it also
    /// keeps the map ordered by backend key first, which is what lets the retention sweep
    /// prefix-scan one namespace with lower_bound instead of walking every pane in the process.
    static std::string MakeKey(const std::string& backendKey, const std::string& paneId) {
        return backendKey + '\n' + paneId;
    }

    /// Record the ids a pane's completed sync kept, in roster order: a cache read lists the rows in it, so the order
    /// is kept as given (replaces any previous set). When `ids` is empty and the set it
    /// replaces was not, that set is moved into `*emptiedFrom` (when given): what the restart persistence keeps as
    /// the pane's last non-empty set (cache-hardening RP-4), handed over without a copy.
    void Set(const std::string& backendKey, const std::string& paneId, const std::vector<std::string>& ids,
             std::vector<std::string>* emptiedFrom = nullptr) {
        if (paneId.empty()) {
            return; // context not registered in gridContexts_ yet — nothing to key on
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string key = MakeKey(backendKey, paneId);
        lastShown_.erase(key); // the pane's own answer replaces what it showed before it was retired
        std::vector<std::string>& entry = entries_[key];
        if (ids.empty() && emptiedFrom != nullptr && !entry.empty()) {
            emptiedFrom->swap(entry);
            entry.clear();
            return;
        }
        entry = ids;
    }

    /// Read a pane's recorded set. Returns false when the pane has NEVER recorded one (absent) —
    /// distinct from a present-but-empty tombstone, which returns true with an empty `outIds`.
    bool TryGet(const std::string& backendKey, const std::string& paneId, std::vector<std::string>& outIds) const {
        outIds.clear();
        if (paneId.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::map<std::string, std::vector<std::string>>::const_iterator it = entries_.find(MakeKey(backendKey, paneId));
        if (it == entries_.end()) {
            return false;
        }
        outIds = it->second;
        return true;
    }

    /// Whether the pane has recorded a set, a retired pane's empty one included.
    bool HasSet(const std::string& backendKey, const std::string& paneId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.find(MakeKey(backendKey, paneId)) != entries_.end();
    }

    /// TryGet for reading the pane's rows from the cache: the ids it held when it was retired are included until its
    /// next sync answers, so a pane shown again has its rows at once, offline too (#2980). They pin nothing: a row
    /// another pane's cleanup deleted meanwhile is simply not found.
    bool TryGetForDisplay(const std::string& backendKey, const std::string& paneId,
                          std::vector<std::string>& outIds) const {
        outIds.clear();
        if (paneId.empty()) {
            return false;
        }
        const std::string key = MakeKey(backendKey, paneId);
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, std::vector<std::string>>::const_iterator it = entries_.find(key);
        if (it == entries_.end()) {
            return false;
        }
        // What the pane showed comes first, in its order: the ids recorded since are single rows saved meanwhile, and
        // one the pane already listed keeps its place (a cache read ignores the repeat).
        const std::map<std::string, std::vector<std::string>>::const_iterator last = lastShown_.find(key);
        if (last != lastShown_.end()) {
            outIds = last->second;
        }
        outIds.insert(outIds.end(), it->second.begin(), it->second.end());
        return true;
    }

    /// Append ONE id to a pane's recorded set, atomically (issue #2050): the entry is re-read
    /// under the lock, so a `Set` publishing a fresh sync roster into the window between a
    /// caller's read and this write is extended, never clobbered. An absent entry is left absent
    /// (a pane that has never synced has no set to admit into) — returns false in that case, and
    /// false too when the id was already recorded.
    bool Add(const std::string& backendKey, const std::string& paneId, const std::string& id) {
        if (paneId.empty() || id.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::map<std::string, std::vector<std::string>>::iterator it = entries_.find(MakeKey(backendKey, paneId));
        if (it == entries_.end()) {
            return false;
        }
        if (std::find(it->second.begin(), it->second.end(), id) != it->second.end()) {
            return false;
        }
        it->second.push_back(id);
        return true;
    }

    /// Subtract specific ids from one pane's recorded set without disturbing the rest — used when
    /// a 404 reconcile purges cache rows, so the set stops whitelisting (and pinning) dead ids. Unlike `Set` and
    /// `Forget`, a drop that empties the set hands nothing over: every id it held is one the pane must stop claiming,
    /// so none of them is a last non-empty set worth keeping across a restart (cache-hardening RP-4).
    /// Returns true when this drop emptied a set that was not empty before it.
    bool Drop(const std::string& backendKey, const std::string& paneId, const std::vector<std::string>& ids) {
        if (paneId.empty() || ids.empty()) {
            return false;
        }
        const std::set<std::string> drop(ids.begin(), ids.end());
        const auto subtract = [&drop](std::vector<std::string>& from) {
            from.erase(std::remove_if(from.begin(), from.end(),
                                      [&drop](const std::string& id) { return drop.find(id) != drop.end(); }),
                       from.end());
        };
        const std::string key = MakeKey(backendKey, paneId);
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, std::vector<std::string>>::iterator last = lastShown_.find(key);
        if (last != lastShown_.end()) {
            subtract(last->second);
        }
        std::map<std::string, std::vector<std::string>>::iterator it = entries_.find(key);
        if (it == entries_.end() || it->second.empty()) {
            return false;
        }
        subtract(it->second);
        return it->second.empty();
    }

    /// Retirement: the pane keeps nothing pinned, but is NOT forgotten. Keyed by pane id ACROSS
    /// every backend key (issue #2049): a pane that switched tracker kind filed its set under the
    /// key that was live when its sync published, and erasing only the key that happens to be live
    /// at retirement leaves an orphan that pins tickets_v2 rows against every sibling's stale
    /// sweep forever. Each match is emptied rather than erased so the entry stays a tombstone
    /// (issue #2063) — a revived pane shows only what it held itself (TryGetForDisplay), and does not inherit the
    /// namespace-wide cold-start fallback and re-leak every sibling pane's rows into its grid.
    /// Every non-empty set it empties is moved into `*emptiedFrom` (when given), keyed by backend key.
    void Forget(const std::string& paneId, std::map<std::string, std::vector<std::string>>* emptiedFrom = nullptr) {
        if (paneId.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::map<std::string, std::vector<std::string>>::iterator it = entries_.begin(); it != entries_.end();
             ++it) {
            if (KeyBelongsToPane(it->first, paneId)) {
                if (!it->second.empty()) {
                    // Added to, not replaced: a pane retired again before it synced still has its earlier rows.
                    std::vector<std::string>& last = lastShown_[it->first];
                    last.insert(last.end(), it->second.begin(), it->second.end());
                }
                if (emptiedFrom != nullptr && !it->second.empty()) {
                    (*emptiedFrom)[BackendKeyOf(it->first, paneId)].swap(it->second);
                }
                std::vector<std::string>().swap(it->second); // tombstone: present, pins nothing
            }
        }
    }

    /// Erase every trace of `paneId`, tombstone included. This is NOT the retirement path — that
    /// is `Forget`, which deliberately leaves a tombstone so a revived pane shows its own rows instead
    /// of inheriting the namespace-wide cold-start seed.
    /// This is the pane-CREATION path, and it exists because pane ids are RECYCLED:
    /// `GenerateUniquePaneId` walks `pane-2, pane-3, …` and hands back the lowest unused id, so
    /// closing `pane-2` and clicking "+" mints `pane-2` again. Without this, the dead pane's
    /// tombstone would shadow the brand-new pane — `TryGet` would answer "recorded, empty", the
    /// new pane would be denied its cold-start seed, and offline (or against a down tracker, or
    /// across a backend swap that discards the kick) nothing would ever clear it, because a
    /// non-empty completed full sync is the only writer that does. A new pane must start with no
    /// history at all, which is exactly what erasing gives it.
    void Erase(const std::string& paneId) {
        if (paneId.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::map<std::string, std::vector<std::string>>::iterator it = entries_.begin(); it != entries_.end();) {
            if (KeyBelongsToPane(it->first, paneId)) {
                lastShown_.erase(it->first);
                entries_.erase(it++);
            } else {
                ++it;
            }
        }
    }

    /// Restart restore (cache-hardening RP-4): record `ids` for (backendKey, paneId) only when the pane has NO entry
    /// under that key yet. A set a sync published this session (or a tombstone a retirement left) is newer than the
    /// saved one and wins. Returns true when the saved set was taken.
    /// `ids` is taken by value, so a caller that holds a lock around the seed moves a copy it made before the lock.
    bool SeedIfAbsent(const std::string& backendKey, const std::string& paneId, std::vector<std::string> ids) {
        if (paneId.empty()) {
            return false;
        }
        std::string key = MakeKey(backendKey, paneId);
        std::lock_guard<std::mutex> lock(mutex_);
        if (entries_.find(key) != entries_.end()) {
            return false;
        }
        entries_.insert(std::make_pair(std::move(key), std::move(ids)));
        return true;
    }

    /// Every entry `paneId` holds, keyed by backend key (tombstones included, as empty sets). The persist drain reads
    /// a pane's whole state through this in one lock hold, so it never writes half of a concurrent change.
    std::map<std::string, std::vector<std::string>> SnapshotPane(const std::string& paneId) const {
        std::map<std::string, std::vector<std::string>> out;
        if (paneId.empty()) {
            return out;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::map<std::string, std::vector<std::string>>::const_iterator it = entries_.begin();
             it != entries_.end(); ++it) {
            if (KeyBelongsToPane(it->first, paneId)) {
                out[BackendKeyOf(it->first, paneId)] = it->second;
            }
        }
        return out;
    }

    /// Union of the ids recorded by every OTHER pane in `selfBackendKey`'s namespace. An
    /// issue one pane learned is deleted keeps its row while another pane holds it: the recorded sets outlive the
    /// hidden-pane LRU swapping a pane's in-memory roster away, so live rosters alone are not enough.
    std::vector<std::string> CollectRetainedByOtherPanes(const std::string& selfBackendKey,
                                                         const std::string& selfPaneId) const {
        const std::string prefix = MakeKey(selfBackendKey, std::string());
        std::vector<std::string> ids;
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::map<std::string, std::vector<std::string>>::const_iterator it = entries_.lower_bound(prefix);
             it != entries_.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
            if (it->first.compare(prefix.size(), std::string::npos, selfPaneId) == 0) {
                continue; // this pane's own set — never self-retaining
            }
            ids.insert(ids.end(), it->second.begin(), it->second.end());
        }
        return ids;
    }

    /// Every id a pane of `backendKey`'s namespace recorded, or held when it was retired, into `outIds` (repeats
    /// possible). Returns false when no pane has recorded a set there: what the panes hold is then unknown, which is
    /// not the same as nothing. `existing`, when not empty, names the panes that count: a closed tab's set does not.
    bool CollectHeldByAnyPane(const std::string& backendKey, std::vector<std::string>& outIds,
                              const std::set<std::string>& existing = std::set<std::string>()) const {
        outIds.clear();
        const std::string prefix = MakeKey(backendKey, std::string());
        std::lock_guard<std::mutex> lock(mutex_);
        const auto append = [&](const std::map<std::string, std::vector<std::string>>& from) {
            bool any = false;
            for (auto it = from.lower_bound(prefix);
                 it != from.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
                if (!existing.empty() && existing.count(it->first.substr(prefix.size())) == 0u) {
                    continue;
                }
                outIds.insert(outIds.end(), it->second.begin(), it->second.end());
                any = true;
            }
            return any;
        };
        const bool recorded = append(entries_);
        append(lastShown_);
        return recorded;
    }

  private:
    /// True when `key` is `<any backend key>\n<paneId>`. Exact-suffix (not a plain `ends_with`):
    /// the '\n' separator must be present, or pane "b" would match pane "ab"'s entry.
    static bool KeyBelongsToPane(const std::string& key, const std::string& paneId) {
        if (key.size() < paneId.size() + 1) {
            return false;
        }
        const std::size_t start = key.size() - paneId.size();
        return key[start - 1] == '\n' && key.compare(start, std::string::npos, paneId) == 0;
    }

    /// The backend-key half of a `KeyBelongsToPane(key, paneId)` key.
    static std::string BackendKeyOf(const std::string& key, const std::string& paneId) {
        return key.substr(0, key.size() - paneId.size() - 1);
    }

    /// Guards `entries_` only. Written on the UI thread (sync finalize / retirement), read from
    /// the UI thread AND from the worker-invoked refresh path. INNERMOST — never take another
    /// lock while holding it.
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<std::string>> entries_;
    /// What a retired pane held, for its next showing only (TryGetForDisplay). Never retained, never saved.
    std::map<std::string, std::vector<std::string>> lastShown_;
};

} // namespace smatchet
