#pragma once

// Cap-decision logic for the offline queue replay loop. Lives in its own header
// with zero banned includes (no SQLite, no cpr, no ImGui) so the doctest rig
// under tests/ can exercise the boundary without dragging the full
// LocalCacheManager.h / SQLite cascade. See docs/self-improvement/AGENT_SELF_IMPROVEMENT.md
// entry "2026-05-15 · test-rig · OfflineCreateQueue::kMaxReplayAttempts".
// Source of truth for the replay-attempt cap. LocalCacheManager.h's
// OfflineCreateQueue::kMaxReplayAttempts / OfflineFieldEditQueue::kMaxReplayAttempts
// are kept as aliases to this constant so existing call sites continue to
// compile without churn.

#include "PendingActionTypes.h" // kMaxSendingClaimLeaseSec

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace OfflineQueueReplayPolicy {

/// Maximum replay attempts per offline-queued entry before it is moved to the
/// dead-letter (archive) bucket. Applies to both pending_creates and
/// pending_field_edits.
constexpr int kMaxReplayAttempts = 5;

/// Decision boundary for the offline-replay loop: returns true when an entry
/// that has reached `currentAttempts` attempts has exhausted its budget and
/// must be archived instead of retried.
/// Called in two shapes inside OfflineQueueService::TickOfflineFieldEdits /
/// TickOfflineCreates:
///   * Pre-attempt gate — `ShouldArchive(row.Attempts)` short-circuits replay
///     for rows that already reached the cap from a previous tick.
///   * Post-failure gate — `ShouldArchive(row.Attempts + 1)` archives a row
///     whose just-attempted replay tipped it over the cap.
inline bool ShouldArchive(int currentAttempts, int maxAttempts = kMaxReplayAttempts) {
    return currentAttempts >= maxAttempts;
}

/// Seconds until the next pass over the queued creates. A pass that sent nothing had only rows to wait for: another
/// Smatchet's send is over soon, anything else needs the user.
inline int CreateReplayDelaySec(bool hadRows, bool ranCreate, bool leftToOtherRun, bool onlyFailures) {
    if (hadRows && !ranCreate) {
        return leftToOtherRun ? 30 : 300;
    }
    return onlyFailures ? 30 : 5;
}

/// True while another process's claim on a queued create can still be a send that is running: one request timeout, and
/// one more for each file it uploads. After that the process is gone and nobody knows the outcome. Not claimed (0), and
/// a damaged value below 0, are never running.
inline bool CreateClaimMayStillRun(std::int64_t nowSec, std::int64_t claimedAtSec, std::size_t files) {
    if (claimedAtSec <= 0 || nowSec <= 0) {
        return false;
    }
    const auto counted = static_cast<std::int64_t>(std::min<std::size_t>(files, 100));
    // The distance, not the age: after a clock change a claim can lie in the future.
    const std::int64_t distance = nowSec > claimedAtSec ? nowSec - claimedAtSec : claimedAtSec - nowSec;
    return distance < kMaxSendingClaimLeaseSec * (counted + 1);
}

} // namespace OfflineQueueReplayPolicy
