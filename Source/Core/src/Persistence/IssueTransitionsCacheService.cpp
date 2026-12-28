#include "IssueTransitionsCacheService.h"

#include "Config/ConfigManager.h"
#include "IEditMetaDeps.h"
#include "ILookupCache.h"
#include "ITrackerBackend.h"
#include "ITrackerFieldCatalog.h"
#include "ITrackerIssueReader.h"
#include "LearnedWorkflowPure.h"
#include "Logger.h"
#include "OfflineFirstPure.h"
#include "PendingActionTypes.h"
#include "StringUtil.h"
#include "Sync/LookupFreshnessPure.h"
#include "TimeNowPure.h"
#include "TrackerError.h"

#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

IssueTransitionsCacheService::IssueTransitionsCacheService(IEditMetaDeps& deps) : deps_(deps) {}

// Composite keys escape each free-text part (EscapeKeyPart) so two backends or issues never collide.
std::string IssueTransitionsCacheService::LiveKey(const std::string& backendKey, const std::string& issueId) {
    return smatchet::workflow::BuildScopedKey(backendKey, issueId);
}

std::string IssueTransitionsCacheService::LearnedMemoryKey(const std::string& backendKey,
                                                           const std::string& learnedKey) {
    return smatchet::workflow::EscapeKeyPart(backendKey) + "|" + learnedKey; // learnedKey is already escaped
}

PendingActionTarget IssueTransitionsCacheService::FocusedSource() const {
    PendingActionTarget source;
    source.Backend = deps_.BackendShared();
    source.BackendKey = deps_.CacheBackendKey();
    source.Connectivity = deps_.TrackerConnectivity();
    return source;
}

bool IssueTransitionsCacheService::BackendSupportsTransitions(const std::shared_ptr<ITrackerBackend>& backend) {
    const ITrackerFieldCatalog* catalog = backend ? backend->FieldCatalog() : nullptr;
    return catalog != nullptr && catalog->SupportsIssueTransitions();
}

TransitionsLookup IssueTransitionsCacheService::GetAvailableTransitions(const TransitionsQuery& q) const {
    return GetAvailableTransitions(q, FocusedSource());
}

TransitionsLookup IssueTransitionsCacheService::GetAvailableTransitions(const TransitionsQuery& q,
                                                                        const PendingActionTarget& source) const {
    TransitionsLookup lookup;
    if (q.IssueId.empty() || !BackendSupportsTransitions(source.Backend)) {
        return lookup;
    }
    lookup.applicable = true;
    const std::string& backendKey = source.BackendKey;
    const std::string liveKey = LiveKey(backendKey, q.IssueId);
    const TrackerConnectivityState connectivity = source.Connectivity;
    const auto entry = live_.Get(liveKey);
    // Live only for the from-status it was fetched for, and only while the issue was still there.
    if (entry.HasValue && entry.Live && !entry.Payload.ServerElsewhere &&
        entry.Payload.FromStatusKey == q.FromStatusKey) {
        lookup.options = entry.Payload.Options;
        lookup.freshness = live_.Freshness(liveKey, connectivity);
        lookup.fromLive = true;
        return lookup;
    }
    const std::string learnedKey =
        smatchet::workflow::BuildLearnedTransitionsKey(q.ProjectKey, q.IssueTypeKey, q.FromStatusKey);
    if (!learnedKey.empty()) {
        std::lock_guard<std::mutex> lock(learnedMutex_);
        const auto it = learned_.find(LearnedMemoryKey(backendKey, learnedKey));
        if (it != learned_.end()) {
            lookup.options = it->second;
            lookup.fromLearned = true;
        }
    }
    smatchet::offline::FreshnessInputs in;
    in.HasCache = !lookup.options.empty();
    in.Live = false;
    in.InFlight = entry.InFlight;
    in.LastAttemptFailed = entry.LastAttemptFailed;
    in.Connectivity = connectivity;
    lookup.freshness = smatchet::offline::ClassifyFreshness(in);
    return lookup;
}

void IssueTransitionsCacheService::EnsureIssueTransitionsLoaded(const TransitionsQuery& q,
                                                                const TrackerConfig* configSnapshot) {
    EnsureIssueTransitionsLoaded(q, FocusedSource(), configSnapshot);
}

void IssueTransitionsCacheService::EnsureIssueTransitionsLoaded(const TransitionsQuery& q,
                                                                const PendingActionTarget& source,
                                                                const TrackerConfig* configSnapshot) {
    if (q.IssueId.empty()) {
        return;
    }
    // The source's own tracker, never the focused one: a split over two trackers asks each row's pane (#2489).
    const std::shared_ptr<ITrackerBackend> backend = source.Backend;
    ITrackerFieldCatalog* catalog = backend ? backend->FieldCatalog() : nullptr;
    if (catalog == nullptr || !catalog->SupportsIssueTransitions()) {
        return; // not applicable: no fetch, no log
    }
    const std::string backendKey = source.BackendKey;
    EnsureLearnedLoaded(backendKey);

    LiveCache::Ticket ticket;
    // The combo asks every frame it is open, so this must stay a cheap refusal: a live set is admitted again only
    // for another from-status or past its max age (the predicate runs under the cache's mutex).
    if (!live_.TryBeginFetchIf(LiveKey(backendKey, q.IssueId), source.Connectivity, deps_.SteadyNow(), ticket,
                               smatchet::offline::LiveMaxAgeAdmission(/*revalidate=*/false),
                               [&q](const LiveTransitions& live) { return live.FromStatusKey != q.FromStatusKey; })) {
        return; // in flight, current, offline, or inside the failure backoff
    }
    // Past the admission only: once per fetch, never per frame.
    LOG_TRACE("cache.lookup: transitions admitted issue=%s from_status=%s key='%s'", q.IssueId.c_str(),
              q.FromStatusKey.c_str(), backendKey.c_str());
    const std::shared_ptr<ILookupCache> store = deps_.LookupCacheShared();
    const bool haveCfg = configSnapshot != nullptr;
    TrackerConfig cfg = haveCfg ? *configSnapshot : TrackerConfig();
    try {
        // `backend` keeps `catalog` alive for the whole fetch (ADR-0012 latched handle).
        deps_.LaunchBackgroundTask([this, backend, catalog, ticket, q, backendKey, store, haveCfg, cfg]() {
            // Everything that can throw, the config load included, runs inside RunKeyedFetch: its guard
            // records a failure on every exit, so a throw can never leave the ticket in flight.
            using FetchResult = Result<LiveTransitions, TrackerError>;
            LearnOutcome learned = LearnOutcome::Skipped;
            std::vector<TrackerFieldOption> remember;
            const auto fetchBody = [&]() {
                const TrackerConfig useCfg = haveCfg ? cfg : ConfigManager::Load();
                auto r = catalog->FetchIssueTransitions(useCfg, q.IssueId);
                if (!r.has_value()) {
                    LOG_DEBUG("IssueTransitionsCacheService: transitions fetch failed issue=%s kind=%s",
                              q.IssueId.c_str(), ToString(r.error().Kind));
                    return FetchResult::Err(r.error());
                }
                LiveTransitions live;
                live.IssueId = q.IssueId;
                live.FromStatusKey = q.FromStatusKey;
                learned = ClassifyLearnable(q, r.value(), remember);
                live.ServerElsewhere = learned == LearnOutcome::ServerElsewhere;
                live.Options = std::move(r.value());
                return FetchResult::Ok(std::move(live));
            };
            const bool accepted =
                smatchet::offline::RunKeyedFetch(live_, ticket, fetchBody, [this]() { return deps_.SteadyNow(); });
            // Only from a result that was kept: one dropped because the issue's status was edited meanwhile says
            // nothing about the status the query named (#3017).
            if (accepted) {
                try {
                    // After the list is shown: this second read can be slow, and only saving needs it.
                    if (learned == LearnOutcome::Remembered || learned == LearnOutcome::Erased) {
                        learned = ConfirmFromStatus(*backend, haveCfg ? cfg : ConfigManager::Load(), backendKey, q,
                                                    remember, learned);
                    }
                    RememberLearned(backendKey, q, remember, learned, store);
                } catch (const std::exception& ex) {
                    // The live list is already stored and shown; only the offline copy is missing.
                    LOG_WARN("IssueTransitionsCacheService: the next statuses of %s could not be saved: %s",
                             q.IssueId.c_str(), ex.what());
                }
            }
            LOG_TRACE("cache.lookup: transitions fetched issue=%s accepted=%d learned=%s", q.IssueId.c_str(),
                      accepted ? 1 : 0, LearnOutcomeName(learned));
        });
    } catch (const std::exception& ex) {
        // The launch itself failed (or, with an inline runner, the fetch threw): record a failure so
        // the entry backs off and retries instead of staying in flight forever.
        LOG_WARN("IssueTransitionsCacheService: transitions fetch for %s did not complete: %s", q.IssueId.c_str(),
                 ex.what());
        live_.CompleteFailure(ticket, TrackerErrorUnknown("transitions fetch did not complete"), deps_.SteadyNow());
    }
}

void IssueTransitionsCacheService::InvalidateIssueTransitions(const std::string& issueId) {
    InvalidateIssueTransitions(deps_.CacheBackendKey(), issueId);
}

void IssueTransitionsCacheService::InvalidateIssueTransitions(const std::string& backendKey,
                                                              const std::string& issueId) {
    if (issueId.empty()) {
        return;
    }
    LOG_TRACE("cache.lookup: transitions invalidated issue=%s", issueId.c_str());
    live_.Invalidate(LiveKey(backendKey, issueId));
}

void IssueTransitionsCacheService::PruneLiveToActiveTickets() {
    const std::size_t cap = static_cast<std::size_t>(smatchet::limits::Get().TransitionsLiveCacheMax);
    if (live_.Size() <= cap) {
        return;
    }
    // The union over every live pane: the map is process-wide, so one pane's roster would evict the sets another
    // pane's open status combo is using.
    std::unordered_set<std::string> active;
    for (const std::shared_ptr<const std::vector<CachedTicket>>& snap : deps_.GetActiveTicketsSnapshotsAllPanes()) {
        if (!snap) {
            continue;
        }
        active.reserve(active.size() + snap->size());
        for (const CachedTicket& ticket : *snap) {
            if (!ticket.id.empty()) {
                active.insert(ticket.id);
            }
        }
    }
    // Keyed on the issue id the entry holds (its map key also carries the backend namespace).
    const std::size_t erased = live_.RetainIf(deps_.SteadyNow(), [&active](const std::string&, const LiveEntry& entry) {
        return active.count(entry.Payload.IssueId) != 0;
    });
    LOG_DEBUG("IssueTransitionsCacheService: pruned %zu live transitions sets (cap %zu, %zu kept)", erased, cap,
              live_.Size());
}

void IssueTransitionsCacheService::OnConnectivityRecovered() {
    live_.OnConnectivityRecovered();
    learnedLoad_.ClearBackoff();
}

IssueTransitionsCacheService::StoredLearned
IssueTransitionsCacheService::DecodeStoredLearned(const std::string& backendKey,
                                                  const std::vector<LookupCacheRow>& rows, std::size_t& aged) {
    // A remembered edge not refreshed for learned_workflow_max_age_days is not offered after a restart (the stored
    // row stays; relearning it online refreshes its stamp).
    const std::int64_t nowSec = TimeNowPure::NowUnixSeconds();
    const std::int64_t maxAgeSec =
        static_cast<std::int64_t>(smatchet::limits::Get().LearnedWorkflowMaxAgeDays) * 24 * 60 * 60;
    StoredLearned decoded;
    decoded.reserve(rows.size());
    for (const LookupCacheRow& row : rows) {
        if (!smatchet::sync::IsLookupRowRetained(row.UpdatedAtEpochSec, nowSec, maxAgeSec)) {
            ++aged;
            continue;
        }
        std::vector<TrackerFieldOption> opts;
        if (smatchet::workflow::ParseTransitionTargets(row.PayloadJson, opts) && !opts.empty()) {
            decoded.emplace_back(LearnedMemoryKey(backendKey, row.CacheKey), std::move(opts));
        }
    }
    return decoded;
}

void IssueTransitionsCacheService::EnsureLearnedLoaded(const std::string& backendKey) {
    // SQLite read on a worker; never hold learnedMutex_ across it or across the launch.
    smatchet::offline::LoadSavedRowsOnce(
        deps_, learnedLoad_, backendKey, smatchet::workflow::kLearnedTransitionsKind, "the saved workflow",
        [this](const std::string& key, const std::vector<LookupCacheRow>& rows) {
            std::size_t aged = 0;
            StoredLearned parsed = DecodeStoredLearned(key, rows, aged);
            if (aged != 0) {
                LOG_DEBUG("IssueTransitionsCacheService: skipped %zu remembered workflow rows older than %d days", aged,
                          smatchet::limits::Get().LearnedWorkflowMaxAgeDays);
            }
            std::lock_guard<std::mutex> lock(learnedMutex_);
            std::size_t tombstoned = 0;
            for (auto& kv : parsed) {
                if (learnedErased_.count(kv.first) != 0) {
                    ++tombstoned;
                    continue; // erased after this load read its row: the stored copy is obsolete
                }
                learned_.emplace(std::move(kv.first), std::move(kv.second)); // never overwrite a newer edge
            }
            LOG_TRACE("cache.lookup: learned workflow for '%s': %zu row(s), %zu aged out, %zu tombstoned", key.c_str(),
                      rows.size(), aged, tombstoned);
        });
}

const char* IssueTransitionsCacheService::LearnOutcomeName(LearnOutcome outcome) {
    switch (outcome) {
    case LearnOutcome::Remembered:
        return "remembered";
    case LearnOutcome::Erased:
        return "erased (tombstone)";
    case LearnOutcome::ServerElsewhere:
        return "server-elsewhere";
    case LearnOutcome::Skipped:
        break;
    }
    return "skipped";
}

bool IssueTransitionsCacheService::IsFromStatus(const TransitionsQuery& q, const std::string& id,
                                                const std::string& name) {
    return (!id.empty() && id == q.FromStatusKey) ||
           (!q.FromStatusName.empty() && !name.empty() && ToLowerAsciiCopy(name) == ToLowerAsciiCopy(q.FromStatusName));
}

IssueTransitionsCacheService::LearnOutcome
IssueTransitionsCacheService::ClassifyLearnable(const TransitionsQuery& q,
                                                const std::vector<TrackerFieldOption>& options,
                                                std::vector<TrackerFieldOption>& remember) {
    if (options.empty() ||
        smatchet::workflow::BuildLearnedTransitionsKey(q.ProjectKey, q.IssueTypeKey, q.FromStatusKey).empty()) {
        return LearnOutcome::Skipped;
    }
    // The from-status itself among the targets means the issue moved on the server (these targets
    // belong to another from-status) — unless a global or looped transition offers it, which Jira lists
    // from every status (every status of a team-managed workflow allows all). Such a self-target is
    // dropped from what is remembered; the combo always shows the current status anyway.
    remember.reserve(options.size());
    for (const TrackerFieldOption& opt : options) {
        if (!IsFromStatus(q, opt.Id, opt.Value)) {
            remember.push_back(opt);
        } else if (!opt.ReachableFromAnyStatus) {
            return LearnOutcome::ServerElsewhere;
        }
    }
    // Every option was a global or looped self-target: this status has no other move now, so an edge learned from an
    // earlier fetch is obsolete and must not be offered offline.
    return remember.empty() ? LearnOutcome::Erased : LearnOutcome::Remembered;
}

IssueTransitionsCacheService::LearnOutcome IssueTransitionsCacheService::ConfirmFromStatus(
    ITrackerBackend& backend, const TrackerConfig& cfg, const std::string& backendKey, const TransitionsQuery& q,
    const std::vector<TrackerFieldOption>& remember, LearnOutcome learned) const {
    if (learned == LearnOutcome::Remembered) {
        const std::string memoryKey = LearnedMemoryKey(
            backendKey, smatchet::workflow::BuildLearnedTransitionsKey(q.ProjectKey, q.IssueTypeKey, q.FromStatusKey));
        std::lock_guard<std::mutex> lock(learnedMutex_);
        const auto known = learned_.find(memoryKey);
        if (known != learned_.end() && smatchet::workflow::SerializeTransitionTargets(known->second) ==
                                           smatchet::workflow::SerializeTransitionTargets(remember)) {
            return learned; // nothing new to save, so nothing to confirm
        }
    }
    Result<std::vector<CachedTicket>, TrackerError> issue =
        Result<std::vector<CachedTicket>, TrackerError>::Ok(std::vector<CachedTicket>());
    try {
        issue = backend.Reader().FetchIssuesForKeys(cfg, {q.IssueId}, ViewsStore());
    } catch (const std::exception& ex) { // the next statuses are here already: only saving them needed this read
        LOG_WARN("IssueTransitionsCacheService: reading the status of %s failed: %s", q.IssueId.c_str(), ex.what());
    }
    if (!issue.has_value() || issue.value().size() != 1u) {
        LOG_DEBUG("IssueTransitionsCacheService: the status of %s is not known; its next statuses are not saved",
                  q.IssueId.c_str());
        return LearnOutcome::Skipped;
    }
    const std::string status = issue.value().front().GetFieldValue("status");
    if (!status.empty() && IsFromStatus(q, status, status)) {
        return learned;
    }
    // Another status, or one this query cannot name. Not saved, but still offered: this read can come from a search
    // index that lags behind the issue, while the next statuses are the issue's own.
    return LearnOutcome::Skipped;
}

void IssueTransitionsCacheService::RememberLearned(const std::string& backendKey, const TransitionsQuery& q,
                                                   const std::vector<TrackerFieldOption>& remember,
                                                   LearnOutcome learned, const std::shared_ptr<ILookupCache>& store) {
    if (learned != LearnOutcome::Remembered && learned != LearnOutcome::Erased) {
        return;
    }
    const std::string learnedKey =
        smatchet::workflow::BuildLearnedTransitionsKey(q.ProjectKey, q.IssueTypeKey, q.FromStatusKey);
    const std::string memoryKey = LearnedMemoryKey(backendKey, learnedKey);
    const bool erase = learned == LearnOutcome::Erased;
    {
        std::lock_guard<std::mutex> lock(learnedMutex_);
        if (erase) {
            learned_.erase(memoryKey);
            learnedErased_.insert(memoryKey);
        } else {
            learned_[memoryKey] = remember;
            learnedErased_.erase(memoryKey);
        }
    }
    if (!store) {
        return;
    }
    if (erase) {
        store->DeleteLookup(backendKey, smatchet::workflow::kLearnedTransitionsKind, learnedKey);
    } else {
        store->UpsertLookup(backendKey, smatchet::workflow::kLearnedTransitionsKind, learnedKey,
                            smatchet::workflow::SerializeTransitionTargets(remember));
    }
}
