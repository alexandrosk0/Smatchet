#include "ModelPresenceCache.h"

#include "Commands/IAppThreading.h"
#include "LaunchClaim.h"
#include "Logger.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <map>
#include <utility>

namespace smatchet {
namespace whisper {

namespace {
using ProbeResults = std::vector<std::pair<std::string, bool>>;
} // namespace

// Touched on the UI thread only, except `inFlight`, which a LaunchClaim may clear from the launcher's
// thread when the task is dropped unrun. The background task never sees a State&.
struct ModelPresenceCache::State {
    ProbeFn probe;
    NowFn now;
    Clock::duration ttl;

    std::string dir;
    std::string selectedId;
    ModelDownloader::State downloaderState = ModelDownloader::State::Idle;
    std::map<std::string, bool> present;
    Clock::time_point lastRefresh;
    std::uint64_t generation = 0;
    bool stale = true; // explicit invalidation; cleared only by a result of the current generation
    std::atomic<bool> inFlight{false};
    Clock::time_point notBefore; // back-off after a failed or dropped launch, so it is not retried per frame
    Clock::time_point lastPoll;
    bool polled = false;
    bool launchFailureLogged = false; // one warning per failure streak, not one per retry

    void MarkStale() {
        ++generation;
        stale = true;
    }

    // Runs on the UI thread via PostToMainThread.
    void Apply(std::uint64_t launchedGeneration, ProbeResults&& results) {
        inFlight.store(false, std::memory_order_release);
        if (launchedGeneration != generation) {
            return; // an invalidation landed while probing; stale stays set, the next Poll relaunches
        }
        present.clear();
        for (ProbeResults::iterator it = results.begin(); it != results.end(); ++it) {
            present[it->first] = it->second;
        }
        lastRefresh = now();
        stale = false;
        launchFailureLogged = false;
    }
};

namespace {

// Background body. Owns copies of everything it reads; a throwing probe counts as "absent" so an
// unreadable directory can neither crash the task nor leave the cache stuck in flight.
ProbeResults RunProbes(const ModelPresenceCache::ProbeFn& probe, const std::string& dir,
                       const std::vector<std::string>& ids) {
    ProbeResults results;
    results.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        bool found = false;
        try {
            found = probe(ids[i], dir);
        } catch (const std::exception& e) {
            LOG_WARN("Whisper model presence probe failed for '%s': %s", ids[i].c_str(), e.what());
        } catch (...) {
            LOG_WARN("Whisper model presence probe failed for '%s': unknown exception", ids[i].c_str());
        }
        results.emplace_back(ids[i], found);
    }
    return results;
}

} // namespace

ModelPresenceCache::ModelPresenceCache(ProbeFn probe, Clock::duration ttl, NowFn now)
    : state_(std::make_shared<State>()) {
    state_->probe = probe ? std::move(probe) : ProbeFn([](const std::string&, const std::string&) { return false; });
    state_->now = now ? std::move(now) : NowFn([]() { return Clock::now(); });
    state_->ttl = ttl;
}

ModelPresenceCache::~ModelPresenceCache() = default;

bool ModelPresenceCache::IsPresent(const std::string& id) const {
    const std::map<std::string, bool>::const_iterator it = state_->present.find(id);
    return it != state_->present.end() && it->second;
}

bool ModelPresenceCache::IsKnown(const std::string& id) const {
    return id.empty() || state_->present.find(id) != state_->present.end();
}

bool ModelPresenceCache::IsSettled() const { return !state_->stale; }

void ModelPresenceCache::Invalidate() { state_->MarkStale(); }

void ModelPresenceCache::Poll(IAppThreading& app, const std::string& dir, const std::string& selectedId,
                              const std::vector<std::string>& catalogIds, ModelDownloader::State downloaderState) {
    State& st = *state_;
    const Clock::time_point now = st.now();

    if (st.polled && (now - st.lastPoll) > st.ttl) {
        // The page was closed (or not drawn) for longer than the TTL: a model may have been downloaded or
        // deleted meanwhile with no state transition seen here. Keep the labels (no flicker) but unsettle,
        // which holds the Download button until the fresh answer lands.
        st.MarkStale();
    }
    st.polled = true;
    st.lastPoll = now;

    if (dir != st.dir) {
        st.dir = dir;
        st.present.clear(); // answers for another directory must not be shown
        st.MarkStale();
    }
    if (selectedId != st.selectedId) {
        st.selectedId = selectedId;
        st.MarkStale();
    }
    if (downloaderState != st.downloaderState) {
        // Start, Complete, Failed and Cancelled can all change what is on disk (rename onto the final path).
        // The bump also discards a refresh launched before the transition.
        st.downloaderState = downloaderState;
        st.MarkStale();
    }

    if (st.inFlight.load(std::memory_order_acquire)) {
        return;
    }
    if (now < st.notBefore || (!st.stale && (now - st.lastRefresh) < st.ttl)) {
        return;
    }

    std::vector<std::string> ids(catalogIds);
    if (!selectedId.empty() && std::find(ids.begin(), ids.end(), selectedId) == ids.end()) {
        ids.push_back(selectedId);
    }

    st.inFlight.store(true, std::memory_order_release);
    const std::uint64_t launchedGeneration = st.generation;
    const std::shared_ptr<State> keepAlive = state_;
    IAppThreading* const appPtr = &app;
    // The latch is released by the claim when the launch throws or the launcher drops the task unrun
    // (shutdown); otherwise the posted Apply releases it.
    std::shared_ptr<LaunchClaim> claim =
        std::make_shared<LaunchClaim>([keepAlive]() { keepAlive->inFlight.store(false, std::memory_order_release); });
    try {
        app.LaunchBackgroundTask([claim, keepAlive, appPtr, launchedGeneration, dir, ids, probe = st.probe]() {
            if (!claim->TakeForRun()) {
                return;
            }
            // From here this body owns the latch. The posted closure carries its own claim, so a throw
            // before the post, or a post dropped unrun, releases it exactly once.
            const std::shared_ptr<LaunchClaim> postClaim = std::make_shared<LaunchClaim>(
                [keepAlive]() { keepAlive->inFlight.store(false, std::memory_order_release); });
            try {
                ProbeResults results = RunProbes(probe, dir, ids);
                appPtr->PostToMainThread(
                    [postClaim, keepAlive, launchedGeneration, results = std::move(results)]() mutable {
                        if (postClaim->TakeForRun()) {
                            keepAlive->Apply(launchedGeneration, std::move(results));
                        }
                    });
            } catch (const std::exception& e) {
                LOG_WARN("Whisper model presence refresh failed: %s", e.what());
                postClaim->ReleaseIfUntaken();
            } catch (...) {
                LOG_WARN("Whisper model presence refresh failed: unknown exception");
                postClaim->ReleaseIfUntaken();
            }
        });
        claim.reset(); // the launched closure is now the only owner, so a dropped task releases the latch
    } catch (const std::exception& e) {
        if (!st.launchFailureLogged) {
            LOG_WARN("Whisper model presence refresh could not be launched: %s", e.what());
            st.launchFailureLogged = true;
        }
        st.notBefore = now + st.ttl;
        claim->ReleaseIfUntaken();
    } catch (...) {
        if (!st.launchFailureLogged) {
            LOG_WARN("Whisper model presence refresh could not be launched: unknown exception");
            st.launchFailureLogged = true;
        }
        st.notBefore = now + st.ttl;
        claim->ReleaseIfUntaken();
    }
    if (!st.inFlight.load(std::memory_order_acquire)) {
        st.notBefore = now + st.ttl; // the launcher dropped the task unrun: do not relaunch every frame
    }
}

} // namespace whisper
} // namespace smatchet
