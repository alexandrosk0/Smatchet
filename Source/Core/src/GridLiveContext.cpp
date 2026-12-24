#include "GridLiveContext.h"

// Full definition required here: ~GridLiveContext destroys the
// unique_ptr<TicketSyncService> member (forward-declared in the header — see the
// header comment for why the include lives in this TU and not there).
#include "TicketSyncService.h"
// Full ViewDefinition required so ~GridLiveContext can destroy the
// shared_ptr<const ViewDefinition> resolvedOwnView member (forward-declared in the header).
#include "ConfigManager.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

// One disjoint 2^32-wide band per context. The low half stays available for this context's own
// SetBackend / retirement bumps (a pane would need 4 billion backend swaps in one process lifetime
// to reach the next band), so no two live contexts ever share a generation value.
std::uint64_t NextBackendGenerationSeed() {
    static std::atomic<std::uint64_t> s_nextBand(1);
    return s_nextBand.fetch_add(1) << 32;
}

GridLiveContext::GridLiveContext() = default;

GridLiveContext::~GridLiveContext() = default;

LatchedBackend GridLiveContext::LatchBackend() const {
    LatchedBackend latched;
    std::lock_guard<std::mutex> lk(backendKeyMutex_);
    // Every live swap holds this mutex across all three. Startup fills the slot after its key, and a pane retirement
    // empties it, without the mutex: a latch then holds the pane's own client or none, never another site's.
    latched.Generation = backendGeneration_.load();
    latched.Backend = std::atomic_load(&Backend);
    latched.CacheKey = backendKey;
    return latched;
}

std::shared_ptr<ITrackerBackend> GridLiveContext::InstallBackend(std::shared_ptr<ITrackerBackend> backend,
                                                                 const std::string& key) {
    std::string newKey = key; // copied before the lock: nothing below can throw between the two writes
    std::lock_guard<std::mutex> lk(backendKeyMutex_);
    // atomic_exchange although the mutex is held: readers that need no key load the slot without it (ADR 0012).
    std::shared_ptr<ITrackerBackend> replaced = std::atomic_exchange(&Backend, std::move(backend));
    backendKey.swap(newKey);
    // Invalidates in-flight work captured against the replaced client (issue #1081): workers capture the generation
    // at work-capture time and drop their apply on mismatch.
    backendGeneration_.fetch_add(1);
    return replaced;
}
