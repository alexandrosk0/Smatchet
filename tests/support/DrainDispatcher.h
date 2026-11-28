#pragma once

#include "MainThreadDispatcher.h"

namespace smatchet_tests {

// Runs everything queued at the call, however many frames that takes. One Drain() stops at its
// wall-clock budget (MainThreadDispatcher::DrainBudget) and defers the rest, so a slow or preempted
// runner can leave tasks queued. A task that posts another does not by itself add a pass; tasks that
// keep reposting while every pass runs over budget would keep this looping.
inline void DrainAll(MainThreadDispatcher& dispatcher) {
    do {
        dispatcher.Drain();
    } while (dispatcher.LastDrainDeferredCount() > 0);
}

} // namespace smatchet_tests
