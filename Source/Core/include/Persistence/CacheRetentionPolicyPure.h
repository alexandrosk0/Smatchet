#pragma once

// CacheRetentionPolicyPure — which cached namespaces the retention sweep ages out of the local cache.
//
// A namespace is one backend key's rows across the cache tables (tickets, field values, sync meta, saved lookups).
// The queue tables (pending_*, *_dead) and the left-view history are never part of it. Pure and header-only: no I/O,
// no clock, no Logger; the caller passes "now".
//
// The clock for a namespace starts the first time the sweep sees it (never from a row's own time, which the cache
// does not keep), so an upgrade never deletes anything on its first sweep: a namespace is purged only after the
// sweep has watched it go unused for the whole retention age. A key the configuration still reaches is stamped
// "seen" on every sweep and is never purged.

#include <cstddef>
#include <cstdint>
#include <string>

namespace smatchet {
namespace persistence {

/// A namespace that the configuration no longer reaches is purged once the sweep last saw it in use this long ago.
constexpr std::int64_t kCacheNamespaceMaxAgeSec = 90LL * 24 * 60 * 60;
/// The sweep runs at most this often (the last run is stored in the cache, so a restart does not reset it).
constexpr std::int64_t kRetentionSweepIntervalSec = 24LL * 60 * 60;
/// A stamp or a last-run time this far in the future is a clock that moved backwards, not a real time.
constexpr std::int64_t kRetentionClockSkewSec = 24LL * 60 * 60;
/// The first sweep of a launch waits this long, so it never competes with startup work.
constexpr std::int64_t kRetentionStartupDelaySec = 60;
/// Tickets one purge transaction deletes (~5 ms): the connection is free between chunks.
constexpr std::size_t kRetentionPurgeChunkRows = 500;

/// A cached row is removed once it was last saved, listed by the tracker or held by a pane this long ago (#3169).
constexpr std::int64_t kCachedRowMaxAgeSec = 30LL * 24 * 60 * 60;
/// A row's stamp is rewritten only when it is this much older, so a sync every few minutes does not write every row.
constexpr std::int64_t kRowSeenRefreshSec = 60LL * 60;
/// Rows one sweep removes at most, over all namespaces; the rest waits for the next one.
constexpr std::size_t kExpiredRowsPerSweep = 10000;

/// What the sweep knows about one namespace.
struct CacheNamespaceStat {
    std::string BackendKey;
    /// The sweep has stamped this key before (a `cache_namespace_seen` row exists).
    bool Seen = false;
    /// When the sweep last saw the key in use, seconds since the epoch; meaningful only when `Seen`.
    std::int64_t LastSeenAtSec = 0;
    /// A live queue table (pending_creates, pending_field_edits, pending_actions) holds a row for this key.
    bool HasQueuedRows = false;
};

struct CacheRetentionDecision {
    /// Record `now` as the time the key was last seen (the key is in use, or its clock starts or restarts now).
    bool StampNow = false;
    /// Delete the namespace's cache rows.
    bool Purge = false;
};

/// Decides one namespace. `keyIsKept` is true for a key the configuration, a pane or a live context still reaches.
///  - the empty key: nothing (it names no tracker, and nothing is ever purged under it);
///  - a kept key: stamped;
///  - never seen: stamped (its clock starts now);
///  - seen in the future (the clock went back): stamped again;
///  - seen no more than `maxAgeSec` ago: nothing;
///  - older: purged, unless a queue table still holds a row for it, which keeps the namespace.
inline CacheRetentionDecision DecideCacheRetention(const CacheNamespaceStat& stat, bool keyIsKept, std::int64_t nowSec,
                                                   std::int64_t maxAgeSec = kCacheNamespaceMaxAgeSec) {
    CacheRetentionDecision decision;
    if (stat.BackendKey.empty()) {
        return decision;
    }
    if (keyIsKept || !stat.Seen || stat.LastSeenAtSec > nowSec + kRetentionClockSkewSec) {
        decision.StampNow = true;
        return decision;
    }
    decision.Purge = (nowSec - stat.LastSeenAtSec) > maxAgeSec && !stat.HasQueuedRows;
    return decision;
}

/// True when the sweep is due: it never ran, the last run is more than `intervalSec` ago, or the stored time is
/// further in the future than clock skew explains.
inline bool RetentionSweepDue(std::int64_t nowSec, std::int64_t lastSweepAtSec,
                              std::int64_t intervalSec = kRetentionSweepIntervalSec) {
    if (lastSweepAtSec <= 0 || lastSweepAtSec > nowSec + kRetentionClockSkewSec) {
        return true;
    }
    return (nowSec - lastSweepAtSec) >= intervalSec;
}

} // namespace persistence
} // namespace smatchet
