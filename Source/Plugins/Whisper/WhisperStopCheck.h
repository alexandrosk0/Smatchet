#pragma once

// StopCheck: how a transcription worker learns that the application is closing. The worker is joined on the UI thread
// at shutdown, so every wait it does has to end soon after `stop` turns true.

#include <algorithm>
#include <chrono>
#include <functional>
#include <thread>

namespace smatchet {
namespace whisper {

/// True when the work is no longer wanted. Called from the worker thread, and often. Empty: never stop.
using StopCheck = std::function<bool()>;

inline bool StopRequested(const StopCheck& stop) { return stop && stop(); }

/// Waits for `duration` in short slices. False as soon as `stop` asks to end, true after the whole wait.
/// Worker threads only.
inline bool WaitUnlessStopped(std::chrono::milliseconds duration, const StopCheck& stop) {
    using Clock = std::chrono::steady_clock;
    const Clock::duration slice = std::chrono::milliseconds(50);
    const Clock::time_point until = Clock::now() + duration;
    while (!StopRequested(stop)) {
        const Clock::duration left = until - Clock::now();
        if (left <= Clock::duration::zero()) {
            return true;
        }
        std::this_thread::sleep_for((std::min)(slice, left));
    }
    return false;
}

} // namespace whisper
} // namespace smatchet
