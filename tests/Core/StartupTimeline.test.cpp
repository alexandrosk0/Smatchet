// StartupTimeline — the process-wide cold-start marks the cold-start perf scenario reads.
// Pure: no I/O, no SQLite. Each case resets the timeline first (ResetForTest) because the marks are process-global.

#include <doctest/doctest.h>

#include "StartupTimeline.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using smatchet::StartupMark;
using smatchet::StartupTimeline;

namespace {

// Busy-waits until the steady clock has advanced, so two marks taken around it cannot share a timestamp.
void WaitForClockTick() {
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::microseconds(200)) {
    }
}

} // namespace

TEST_CASE("StartupTimeline: unset marks read as missing") {
    StartupTimeline::ResetForTest();
    for (int i = 0; i < StartupTimeline::kMarkCount; ++i) {
        const StartupMark mark = static_cast<StartupMark>(i);
        CHECK_FALSE(StartupTimeline::IsMarked(mark));
        CHECK(StartupTimeline::MsSinceProcessStart(mark) == -1);
    }
    CHECK(StartupTimeline::ElapsedMs(StartupMark::CacheOpenBegin, StartupMark::CacheOpenPublished) == -1.0);
}

TEST_CASE("StartupTimeline: a mark without ProcessStart has no span from it") {
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::FirstFramePresented);
    CHECK(StartupTimeline::IsMarked(StartupMark::FirstFramePresented));
    CHECK(StartupTimeline::MsSinceProcessStart(StartupMark::FirstFramePresented) == -1);
    CHECK(StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::FirstFramePresented) == -1.0);
}

TEST_CASE("StartupTimeline: marks taken in boot order give non-negative, ordered spans") {
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    WaitForClockTick();
    StartupTimeline::Mark(StartupMark::CacheOpenBegin);
    WaitForClockTick();
    StartupTimeline::Mark(StartupMark::FirstFramePresented);
    WaitForClockTick();
    StartupTimeline::Mark(StartupMark::CacheOpenPublished);

    CHECK(StartupTimeline::MsSinceProcessStart(StartupMark::ProcessStart) == 0);
    const double toBegin = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::CacheOpenBegin);
    const double toFrame = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::FirstFramePresented);
    const double toPublish = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::CacheOpenPublished);
    const double cacheOpen = StartupTimeline::ElapsedMs(StartupMark::CacheOpenBegin, StartupMark::CacheOpenPublished);
    CHECK(toBegin > 0.0);
    CHECK(toFrame > toBegin);
    CHECK(toPublish > toFrame);
    CHECK(cacheOpen > 0.0);
    CHECK(cacheOpen < toPublish);
    CHECK(StartupTimeline::MsSinceProcessStart(StartupMark::CacheOpenPublished) >= 0);
    // A span read backwards (to before from) is reported as missing, not as a negative time.
    CHECK(StartupTimeline::ElapsedMs(StartupMark::CacheOpenPublished, StartupMark::ProcessStart) == -1.0);
}

TEST_CASE("StartupTimeline: the first mark wins and a later call does not move it") {
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    StartupTimeline::Mark(StartupMark::FirstFramePresented);
    const double first = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::FirstFramePresented);
    REQUIRE(first >= 0.0);
    WaitForClockTick();
    StartupTimeline::Mark(StartupMark::FirstFramePresented); // the per-frame call on every later frame
    StartupTimeline::Mark(StartupMark::ProcessStart);
    CHECK(StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::FirstFramePresented) == first);
}

TEST_CASE("StartupTimeline: racing marks from several threads leave exactly one value") {
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&go]() {
            while (!go.load()) {
            }
            for (int n = 0; n < 1000; ++n) {
                StartupTimeline::Mark(StartupMark::CacheOpenPublished);
            }
        });
    }
    go.store(true);
    for (std::thread& t : threads) {
        t.join();
    }
    const double once = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::CacheOpenPublished);
    CHECK(once >= 0.0);
    WaitForClockTick();
    StartupTimeline::Mark(StartupMark::CacheOpenPublished);
    CHECK(StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::CacheOpenPublished) == once);
}

TEST_CASE("StartupTimeline: ResetForTest clears every mark") {
    StartupTimeline::Mark(StartupMark::ProcessStart);
    StartupTimeline::Mark(StartupMark::CacheOpenBegin);
    StartupTimeline::ResetForTest();
    for (int i = 0; i < StartupTimeline::kMarkCount; ++i) {
        CHECK_FALSE(StartupTimeline::IsMarked(static_cast<StartupMark>(i)));
    }
}
