#include "StartupTimeline.h"

#include <chrono>

namespace smatchet {

namespace {

// Nanoseconds since the steady-clock epoch; 0 means "not marked". A clock that reads exactly 0 is stored as 1 ns so
// the mark still counts as set.
std::atomic<std::int64_t>
    g_marks[StartupTimeline::kMarkCount]; // static storage: zero-initialized before any dynamic init

std::int64_t NowNs() noexcept {
    const std::int64_t ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    return ns != 0 ? ns : 1;
}

bool InRange(StartupMark mark) noexcept {
    const int i = static_cast<int>(mark);
    return i >= 0 && i < StartupTimeline::kMarkCount;
}

} // namespace

std::atomic<std::int64_t>& StartupTimeline::Slot(StartupMark mark) noexcept { return g_marks[static_cast<int>(mark)]; }

void StartupTimeline::Mark(StartupMark mark) noexcept {
    if (!InRange(mark)) {
        return;
    }
    std::atomic<std::int64_t>& slot = Slot(mark);
    if (slot.load(std::memory_order_relaxed) != 0) {
        return; // already set: the per-frame callers stop here
    }
    std::int64_t expected = 0;
    slot.compare_exchange_strong(expected, NowNs(), std::memory_order_release, std::memory_order_relaxed);
}

bool StartupTimeline::IsMarked(StartupMark mark) noexcept {
    return InRange(mark) && Slot(mark).load(std::memory_order_acquire) != 0;
}

double StartupTimeline::ElapsedMs(StartupMark from, StartupMark to) noexcept {
    if (!InRange(from) || !InRange(to)) {
        return -1.0;
    }
    const std::int64_t a = Slot(from).load(std::memory_order_acquire);
    const std::int64_t b = Slot(to).load(std::memory_order_acquire);
    if (a == 0 || b == 0 || b < a) {
        return -1.0;
    }
    return static_cast<double>(b - a) / 1.0e6;
}

std::int64_t StartupTimeline::MsSinceProcessStart(StartupMark mark) noexcept {
    const double ms = ElapsedMs(StartupMark::ProcessStart, mark);
    return ms < 0.0 ? -1 : static_cast<std::int64_t>(ms);
}

void StartupTimeline::ResetForTest() noexcept {
    for (std::atomic<std::int64_t>& slot : g_marks) {
        slot.store(0, std::memory_order_release);
    }
}

} // namespace smatchet
