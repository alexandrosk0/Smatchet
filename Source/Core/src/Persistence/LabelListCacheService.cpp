#include "LabelListCacheService.h"

#include "ConfigManager.h"
#include "IEditMetaDeps.h"
#include "ILookupCache.h"
#include "ITrackerBackend.h"
#include "ITrackerFieldCatalog.h"
#include "LearnedWorkflowPure.h"
#include "Logger.h"
#include "LookupPayloadsPure.h"
#include "OfflineFirstPure.h"
#include "TrackerError.h"

#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using smatchet::workflow::BuildScopedKey;

LabelListCacheService::LabelListCacheService(IEditMetaDeps& deps) : deps_(deps) {}

LabelListLookup LabelListCacheService::LabelsFor(const std::string& projectKey) {
    const std::shared_ptr<ITrackerBackend> backend = deps_.BackendShared();
    ITrackerFieldCatalog* catalog = backend ? backend->FieldCatalog() : nullptr;
    if (catalog == nullptr || !catalog->SupportsLabelList()) {
        return LabelListLookup();
    }
    const std::string scope = catalog->LabelListIsPerProject() ? projectKey : smatchet::lookup::kSiteLabelsKey;
    if (scope.empty()) {
        return LabelListLookup(); // no project chosen yet
    }
    const std::string backendKey = deps_.CacheBackendKey();
    const std::string entryKey = BuildScopedKey(backendKey, scope);
    smatchet::offline::LoadSavedListsOnce(deps_, savedLoad_, backendKey, smatchet::lookup::kLabelsKind,
                                          "saved label lists", cache_, smatchet::lookup::ParseLabels, BuildScopedKey);

    Cache::Ticket ticket;
    if (cache_.TryBeginFetch(entryKey, deps_.TrackerConnectivity(), deps_.SteadyNow(), ticket,
                             smatchet::offline::LiveMaxAgeAdmission(/*revalidate=*/false))) {
        const std::shared_ptr<ILookupCache> store = deps_.LookupCacheShared();
        try {
            deps_.LaunchBackgroundTask([this, backend, ticket, backendKey, scope, store]() {
                Fetch(backend, ticket, backendKey, scope, store);
            });
        } catch (const std::exception& ex) {
            // Recorded as a failure, so the entry backs off and retries instead of staying in flight.
            LOG_WARN("LabelListCacheService: the label list fetch did not complete: %s", ex.what());
            cache_.CompleteFailure(ticket, TrackerErrorUnknown("label list fetch did not complete"), deps_.SteadyNow());
        }
    }
    const Cache::Entry entry = cache_.Get(entryKey);
    return LabelListLookup{entry.Payload, cache_.Freshness(entryKey, deps_.TrackerConnectivity()), entry.LastError};
}

void LabelListCacheService::OnConnectivityRecovered() {
    cache_.OnConnectivityRecovered();
    savedLoad_.ClearBackoff();
}

void LabelListCacheService::Fetch(const std::shared_ptr<ITrackerBackend>& backend, const Cache::Ticket& ticket,
                                  const std::string& backendKey, const std::string& scope,
                                  const std::shared_ptr<ILookupCache>& store) {
    using FetchResult = Result<Labels, TrackerError>;
    Labels fetched;
    const auto fetchBody = [&]() {
        ITrackerFieldCatalog* catalog = backend->FieldCatalog();
        if (deps_.IsShuttingDown() || catalog == nullptr) {
            return FetchResult::Err(TrackerErrorCancelled("the label list is no longer wanted"));
        }
        auto result = catalog->FetchLabels(ConfigManager::Load(), scope);
        if (!result) {
            LOG_DEBUG("LabelListCacheService: label list fetch failed scope='%s' kind=%s err=%s", scope.c_str(),
                      ToString(result.error().Kind), result.error().Detail.c_str());
            return FetchResult::Err(result.error());
        }
        fetched = std::make_shared<const std::vector<std::string>>(std::move(result.value()));
        return FetchResult::Ok(fetched);
    };
    smatchet::offline::RunKeyedFetch(cache_, ticket, fetchBody, [this]() { return deps_.SteadyNow(); });
    if (!fetched || !store) {
        return;
    }
    LOG_TRACE("cache.lookup: labels scope='%s': fetched live (%zu)", scope.c_str(), fetched->size());
    // Saved after the live list is recorded, so a store failure cannot cost the user the list.
    smatchet::offline::SaveFetchedList(*store, backendKey, smatchet::lookup::kLabelsKind, scope,
                                       [&fetched]() { return smatchet::lookup::SerializeLabels(*fetched); });
}
