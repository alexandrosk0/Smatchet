#pragma once

// A way for a worker's caller to end it early: the app closes and joins its workers, so none may sit out a recording
// or a request (#3124).

#include <algorithm>
#include <chrono>
#include <functional>
#include <thread>

namespace smatchet {
namespace whisper {

/// Returns true once the work is no longer wanted. Called on the worker, also from inside a transfer and from the C
/// code of whisper.cpp, so it must be quick and must not throw. An empty one never stops anything.
using StopCheck = std::function<bool()>;

inline bool StopRequested(const StopCheck& stop) { return stop && stop(); }

/// The error text of a step that StopCheck ended.
constexpr const char* kStoppedError = "stopped before it finished";

/// Sleeps for `duration`, in short slices. False when `stop` ended the wait. Worker threads only.
inline bool WaitUnlessStopped(std::chrono::milliseconds duration, const StopCheck& stop) {
    constexpr std::chrono::milliseconds kSlice(50);
    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + duration;
    while (!StopRequested(stop)) {
        const std::chrono::steady_clock::duration left = end - std::chrono::steady_clock::now();
        if (left <= std::chrono::steady_clock::duration::zero()) {
            return true;
        }
        std::this_thread::sleep_for((std::min<std::chrono::steady_clock::duration>)(left, kSlice));
    }
    return false;
}

} // namespace whisper
} // namespace smatchet
