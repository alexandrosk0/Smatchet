#pragma once

// ModelPresenceCache — keeps the Preferences page's "is this model on disk" answer off the UI thread.
//
// The page used to call catalog::IsModelPresent (a filesystem stat) once per catalog entry on every
// frame it was drawn. This cache turns that into a read of an in-memory snapshot. The stats run on a
// background task and the result is posted back to the UI thread, so the draw path does no file I/O
// and never blocks (Pillar 2); it also needs no network (Pillar 6).
//
// Threading: every public member runs on the UI thread. The only code that runs elsewhere is the
// probe loop, which touches nothing but its own captured copies. The shared state is owned through a
// shared_ptr that the posted lambda co-owns, so a result arriving after the cache is destroyed is
// harmless.
//
// Freshness: the snapshot is "stale" when it was never loaded, was explicitly invalidated, or is older
// than the TTL. Poll() launches at most one refresh at a time. Explicit invalidation (model directory
// change, selected model change, a downloader state transition, a Poll gap longer than the TTL, Invalidate()) bumps a
// generation so a refresh launched before it cannot overwrite the snapshot. IsSettled() is false from an explicit
// invalidation until a result of the current generation lands; the page keeps the Download button
// disabled meanwhile, because ModelDownloader::Start does not refuse a model that already exists.
// A plain TTL expiry does not unsettle the snapshot, so the button does not flicker every few seconds.
// A Poll gap longer than the TTL (the page was closed) does: a model may have changed with no downloader
// transition seen, so the labels are kept but Download is held until a fresh result lands.

#include "ModelDownloader.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class IAppThreading; // narrow AppController threading facet — see Commands/IAppThreading.h

namespace smatchet {
namespace whisper {

class ModelPresenceCache {
  public:
    using Clock = std::chrono::steady_clock;
    using ProbeFn = std::function<bool(const std::string& id, const std::string& dir)>;
    using NowFn = std::function<Clock::time_point()>;

    /// `probe` runs on a background thread and must be safe to call there (catalog::IsModelPresent is).
    /// An empty `probe` reports every model as absent. An empty `now` uses steady_clock.
    ModelPresenceCache(ProbeFn probe, Clock::duration ttl, NowFn now = NowFn());

    ModelPresenceCache(const ModelPresenceCache&) = delete;
    ModelPresenceCache& operator=(const ModelPresenceCache&) = delete;

    ~ModelPresenceCache();

    /// Cached answer for `id`; false while unknown (never loaded, or not in the last probe set).
    bool IsPresent(const std::string& id) const;

    /// True when the snapshot has an answer for `id` (an empty id counts as known). The page uses it to
    /// hold Download for the one frame after a selection to an id the last probe did not cover.
    bool IsKnown(const std::string& id) const;

    /// False from an explicit invalidation (and before the first result) until a refresh of the
    /// current generation lands. A TTL expiry alone leaves this true; a Poll gap longer than the TTL
    /// clears it.
    bool IsSettled() const;

    /// Drops the claim that the snapshot is current and discards any refresh already in flight.
    void Invalidate();

    /// Call once per frame before reading. Detects the invalidating changes (directory, selected id,
    /// downloader state transition, a gap since the last Poll longer than the TTL), and launches one background refresh
    /// when the snapshot is stale or older than the TTL. Costs a few comparisons when nothing is due. The probe set is
    /// `catalogIds` plus `selectedId` when that is non-empty and not already listed.
    void Poll(IAppThreading& app, const std::string& dir, const std::string& selectedId,
              const std::vector<std::string>& catalogIds, ModelDownloader::State downloaderState);

  private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace whisper
} // namespace smatchet
