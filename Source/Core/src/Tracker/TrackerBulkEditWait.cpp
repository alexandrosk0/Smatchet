#include "Tracker/TrackerBulkEditWait.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace smatchet {
namespace tracker {

bool WaitUnlessStopped(long delayMs, const std::function<bool()>& shouldStop) {
    constexpr long kSliceMs = 50;
    for (long waited = 0;;) {
        if (shouldStop && shouldStop()) {
            return false;
        }
        if (waited >= delayMs) {
            return true;
        }
        const long step = (std::min)(kSliceMs, delayMs - waited);
        /* PILLAR2_WORKER_ONLY */ // est-latency: 50ms
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        waited += step;
    }
}

} // namespace tracker
} // namespace smatchet
