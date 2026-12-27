#pragma once

// StoreLoadLatch — "load the saved rows once per backend" bookkeeping shared by the offline lookup
// services (Quality Pillar 6). A key is claimed once. A failed load releases the claim with a backoff,
// so a later call retries without launching a worker every frame while the store keeps failing.
// Thread-safe; the mutex is never held while a load runs. LoadSavedRowsOnce is the one way the
// services drive it. The claim is released exactly once however the launch ends (see LaunchClaim.h):
// the load ran and failed, the launch threw, or the launcher dropped the task unrun (shutdown).

#include "ILookupCache.h"
#include "LaunchClaim.h"
#include "Logger.h"
#include "OfflineFirstPure.h"
#include "ScopeExit.h"

#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smatchet {
namespace offline {

class StoreLoadLatch {
  public:
    explicit StoreLoadLatch(int retryAfterSeconds = kLookupRetryAfterSeconds) : retryAfterSeconds_(retryAfterSeconds) {}
    StoreLoadLatch(const StoreLoadLatch&) = delete;
    StoreLoadLatch& operator=(const StoreLoadLatch&) = delete;

    /// True when the caller now owns the load for `key`; it must then call MarkLoaded or MarkFailed.
    /// False while the key is claimed (loaded or loading) or inside the backoff after a failed load.
    bool TryClaim(const std::string& key, Clock::time_point now) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (claimed_.find(key) != claimed_.end()) {
            return false;
        }
        const auto retryIt = retryAfter_.find(key);
        if (retryIt != retryAfter_.end() && now < retryIt->second) {
            return false;
        }
        claimed_.insert(key);
        return true;
    }

    void MarkLoaded(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        retryAfter_.erase(key);
    }

    /// Release the claim; the next TryClaim for `key` succeeds once the backoff has passed.
    void MarkFailed(const std::string& key, Clock::time_point now) {
        std::lock_guard<std::mutex> lock(mutex_);
        claimed_.erase(key);
        retryAfter_[key] = now + std::chrono::seconds(retryAfterSeconds_);
    }

    /// Forget every backoff (e.g. connectivity came back) so released keys can be claimed at once.
    void ClearBackoff() {
        std::lock_guard<std::mutex> lock(mutex_);
        retryAfter_.clear();
    }

  private:
    mutable std::mutex mutex_;
    std::unordered_set<std::string> claimed_;
    std::unordered_map<std::string, Clock::time_point> retryAfter_;
    int retryAfterSeconds_;
};

/// Load the saved rows of `kind` for `backendKey` once, on a worker. `deps` supplies LookupCacheShared()
/// and LaunchBackgroundTask(std::function<void()>). On the worker, `apply(backendKey, rows)` gets the rows
/// read. No store yet claims nothing, so a later call tries again. A failed read (a throw from the store
/// or from `apply`) releases the claim with a backoff. So does a launch that throws, and a task the
/// launcher destroys without running it; the claim is released once in each case, never twice. A launch
/// that throws is logged under `what` (e.g. "saved components") and returns false, the only false return.
template <typename Deps, typename ApplyFn>
bool LoadSavedRowsOnce(Deps& deps, StoreLoadLatch& latch, const std::string& backendKey, const char* kind,
                       const char* what, ApplyFn apply) {
    const auto store = deps.LookupCacheShared();
    if (!store || !latch.TryClaim(backendKey, Clock::now())) {
        return true; // no store yet, or loaded, loading, or backing off after a failed load
    }
    std::shared_ptr<LaunchClaim> claim;
    try {
        claim = std::make_shared<LaunchClaim>([&latch, backendKey]() { latch.MarkFailed(backendKey, Clock::now()); });
        deps.LaunchBackgroundTask([&latch, store, backendKey, kind, apply, claim]() {
            if (!claim->TakeForRun()) {
                return; // already released: the launch failed or this task was dropped
            }
            bool loaded = false;
            ScopeExit releaseOnFailure([&latch, &backendKey, &loaded, kind]() {
                if (!loaded) {
                    latch.MarkFailed(backendKey, Clock::now());
                    // ScopeExit callables must not throw, and this one often runs while an exception unwinds.
                    try {
                        LOG_TRACE("cache.lookup: saved %s rows for '%s' not loaded; retried after the backoff", kind,
                                  backendKey.c_str());
                    } catch (...) { // catch-all-ok: a failed trace must not skip the release or terminate the unwind
                    }
                }
            });
            const auto rows = store->LoadLookups(backendKey, kind);
            LOG_TRACE("cache.lookup: loaded %zu saved %s row(s) for '%s'", rows.size(), kind, backendKey.c_str());
            apply(backendKey, rows);
            loaded = true;
            latch.MarkLoaded(backendKey);
        });
    } catch (const std::exception& ex) {
        if (claim) {
            claim->ReleaseIfUntaken();
        } else {
            latch.MarkFailed(backendKey, Clock::now());
        }
        LOG_WARN("Loading %s did not start: %s", what, ex.what());
        return false;
    }
    return true;
}

/// Save a list that was just fetched, for LoadSavedRowsOnce in a later session. `serialize()` gives the payload. A
/// failed save is only logged: the caller already has the live list.
template <typename Store, typename SerializeFn>
void SaveFetchedList(Store& store, const std::string& backendKey, const char* kind, const std::string& rowKey,
                     SerializeFn serialize) {
    try {
        store.UpsertLookup(backendKey, kind, rowKey, serialize());
    } catch (const std::exception& ex) {
        LOG_WARN("Saving the %s row '%s' failed: %s", kind, rowKey.c_str(), ex.what());
    }
}

/// LoadSavedRowsOnce for a service whose rows are lists: each row is offered to `cache` as a list that is not live, so
/// it never replaces one fetched meanwhile. `parse(payload, list)` false skips the row, and so does a row without a
/// key. `entryKeyOf(backendKey, rowKey)` gives the cache's own key. `cache` must outlive the worker.
template <typename Deps, typename Cache, typename Element>
void LoadSavedListsOnce(Deps& deps, StoreLoadLatch& latch, const std::string& backendKey, const char* kind,
                        const char* what, Cache& cache, bool (*parse)(const std::string&, std::vector<Element>&),
                        std::string (*entryKeyOf)(const std::string&, const std::string&)) {
    LoadSavedRowsOnce(deps, latch, backendKey, kind, what,
                      [&cache, parse, entryKeyOf](const std::string& key, const std::vector<LookupCacheRow>& rows) {
                          for (const LookupCacheRow& row : rows) {
                              std::vector<Element> list;
                              if (!row.CacheKey.empty() && parse(row.PayloadJson, list)) {
                                  cache.SeedFromStore(entryKeyOf(key, row.CacheKey),
                                                      std::make_shared<const std::vector<Element>>(std::move(list)));
                              }
                          }
                      });
}

} // namespace offline
} // namespace smatchet
