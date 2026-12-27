#pragma once

// LabelListCacheService — the tracker's own label list behind every labels field (Quality Pillar 6). One
// KeyedLookupCache keyed by (backend namespace, project key), or by the backend alone when the tracker keeps one list
// for the whole site. It never fetches while the tracker is offline, backs off after a failure, retries on reconnect,
// and a failure never drops the list on hand. Every live list is saved to the lookup cache on the worker (kind
// `labels`) and loaded back once per backend, so the suggestions survive a restart without a network.
// Suggestions only: an editor adds these names to the labels on loaded tickets, and a label in neither can be typed.
// Lifetime mirrors ProjectComponentsCacheService: owned by AppController, its workers joined before it dies.

#include "KeyedLookupCache.h"
#include "OfflineFirstPure.h"
#include "StoreLoadLatch.h"

#include <memory>
#include <string>
#include <vector>

class IEditMetaDeps;
class ILookupCache;
class ITrackerBackend;

/// One project's label list as it is known now. Fresh without a list means that there is nothing to wait for: the
/// tracker has no label list, or no project is chosen yet.
struct LabelListLookup {
    std::shared_ptr<const std::vector<std::string>> labels; ///< null when nothing is known
    smatchet::offline::DataFreshness freshness = smatchet::offline::DataFreshness::Fresh;
    std::string lastError; ///< why the last fetch failed; "" otherwise
};

class LabelListCacheService {
  public:
    using Labels = std::shared_ptr<const std::vector<std::string>>;

    explicit LabelListCacheService(IEditMetaDeps& deps);

    /// The focused backend's label list for `projectKey` ("owner/repo" or a project key; ignored by a tracker with
    /// one list per site): live, or saved from an earlier session, with how fresh it is. Starts a background fetch when
    /// one is allowed. Non-blocking: call it each frame a labels list is open, not for closed cells.
    LabelListLookup LabelsFor(const std::string& projectKey);

    /// Connectivity came back: clear every failure backoff so the next use retries.
    void OnConnectivityRecovered();

  private:
    using Cache = smatchet::offline::KeyedLookupCache<Labels>;

    /// Worker body: fetch, record the outcome, then save a success.
    void Fetch(const std::shared_ptr<ITrackerBackend>& backend, const Cache::Ticket& ticket,
               const std::string& backendKey, const std::string& scope, const std::shared_ptr<ILookupCache>& store);

    IEditMetaDeps& deps_;
    Cache cache_;
    smatchet::offline::StoreLoadLatch savedLoad_;
};
