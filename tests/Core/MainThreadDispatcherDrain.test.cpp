// MainThreadDispatcherDrain.test.cpp — Slice 2 of
// docs/plans/shipped/pillar-1-2-perf-review-system.md.
//
// Locks the new `dispatcher.drain` perf-scope instrumentation contract
// added to `Source/Core/include/MainThreadDispatcher.h`:
//
//   - LastDrainTaskCount() is 0 before any Drain() call.
//   - After Drain(), LastDrainTaskCount() == number of tasks that ran on
//     that drain (the snapshot, not a running counter — it overwrites
//     each call so perf.snapshot sees only the most recent value).
//   - Tasks posted after BeginShutdown() are no-ops and don't grow the
//     count.
//   - The 4096-task bound drops the oldest pending task on overflow and
//     counts it — draining runs exactly 4096.
//
// Pure header / no I/O / no UI thread — runs in the bucket-A doctest rig.

#include "MainThreadDispatcher.h"
#include "MainThreadDispatcherDrain.h"

#include "doctest/doctest.h"

#include <atomic>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace {

// One Drain() stops at its wall-clock budget, so a slow or preempted runner needs several. Drains
// until nothing is deferred and checks that each pass reports exactly the tasks that pass ran.
// Every queued task must add 1 to `ran`.
void DrainAllCheckingCounts(MainThreadDispatcher& d, const std::atomic<int>& ran) {
    do {
        const int before = ran.load();
        d.Drain();
        CHECK(d.LastDrainTaskCount() == static_cast<std::size_t>(ran.load() - before));
    } while (d.LastDrainDeferredCount() > 0);
}

} // namespace

TEST_CASE("MainThreadDispatcher::LastDrainTaskCount starts at zero") {
    MainThreadDispatcher d;
    CHECK(d.LastDrainTaskCount() == static_cast<std::size_t>(0));
}

TEST_CASE("MainThreadDispatcher::LastDrainTaskCount reflects most recent drain") {
    MainThreadDispatcher d;
    std::atomic<int> ran{0};

    d.PostToMainThread([&]() { ran.fetch_add(1); });
    d.PostToMainThread([&]() { ran.fetch_add(1); });
    d.PostToMainThread([&]() { ran.fetch_add(1); });

    DrainAllCheckingCounts(d, ran);
    CHECK(ran.load() == 3);

    // Second drain with zero posts should snapshot 0 — it's a per-drain
    // count, not a cumulative counter. perf.snapshot consumers depend on
    // this; a cumulative counter would let a quiet frame inherit yesterday's
    // load.
    d.Drain();
    CHECK(ran.load() == 3);
    CHECK(d.LastDrainTaskCount() == static_cast<std::size_t>(0));

    // Third drain with one fresh post. A lone task always runs in one pass, whatever the budget.
    d.PostToMainThread([&]() { ran.fetch_add(10); });
    d.Drain();
    CHECK(ran.load() == 13);
    CHECK(d.LastDrainTaskCount() == static_cast<std::size_t>(1));
}

TEST_CASE("MainThreadDispatcher::PostToMainThread no-ops after BeginShutdown") {
    MainThreadDispatcher d;
    std::atomic<int> ran{0};

    d.PostToMainThread([&]() { ran.fetch_add(1); });
    d.BeginShutdown();
    d.PostToMainThread([&]() { ran.fetch_add(100); });
    d.PostToMainThread([&]() { ran.fetch_add(100); });

    d.Drain();
    // Nothing ran. Post-shutdown posts are silently dropped — the contract for
    // late-arriving worker posts during AppController teardown — and the task
    // queued before BeginShutdown was discarded by it (#2306): no frame drains
    // once shutdown starts, so a queued task would only strand a worker waiting
    // on it.
    CHECK(ran.load() == 0);
    CHECK(d.LastDrainTaskCount() == static_cast<std::size_t>(0));
}

TEST_CASE("MainThreadDispatcher::PostToMainThread respects kMaxQueueSize bound") {
    MainThreadDispatcher d;
    std::atomic<int> ran{0};

    // Pre-C++17 static-constexpr members need an out-of-class definition for
    // ODR-use. Copy to a local to avoid that — the test is verifying behavior,
    // not the symbol address.
    const std::size_t cap = MainThreadDispatcher::kMaxQueueSize;

    // Post one over the cap. The oldest task is dropped, so we see exactly
    // kMaxQueueSize tasks run, not kMaxQueueSize + 1.
    for (std::size_t i = 0; i < cap + 1; ++i) {
        d.PostToMainThread([&]() { ran.fetch_add(1); });
    }
    CHECK(d.QueueLen() == cap);
    CHECK(d.DroppedTaskCount() == 1u);
    DrainAllCheckingCounts(d, ran);
    CHECK(ran.load() == static_cast<int>(cap));
}

// ---- Phase 4 drain-time budget: pure requeue step (memory-budget-and-lifetime-hardening.md) ----
// The time-budget path itself is wall-clock dependent (a normal frame drains fully, so a unit
// test cannot deterministically trip it), but the ordering+trim it relies on is pure and tested
// here. RequeueDeferredFront puts the deferred tail ahead of tasks posted during the drain, then
// trims oldest-first to the cap.

TEST_CASE("RequeueDeferredFront: deferred tail leads, arrived follow") {
    std::vector<int> deferred = {1, 2, 3};
    std::vector<int> arrived = {4, 5};
    std::vector<int> out;
    smatchet::RequeueDeferredFront(deferred, arrived, 100, out);
    REQUIRE(out.size() == 5);
    CHECK(out[0] == 1);
    CHECK(out[1] == 2);
    CHECK(out[2] == 3);
    CHECK(out[3] == 4);
    CHECK(out[4] == 5);
}

TEST_CASE("RequeueDeferredFront: trims oldest-first to maxSize") {
    std::vector<int> deferred = {1, 2, 3};
    std::vector<int> arrived = {4, 5, 6};
    std::vector<int> out;
    smatchet::RequeueDeferredFront(deferred, arrived, 4, out);
    // 6 combined, cap 4 -> drop the 2 oldest (1, 2), keep the newest 4 in order.
    REQUIRE(out.size() == 4);
    CHECK(out[0] == 3);
    CHECK(out[1] == 4);
    CHECK(out[2] == 5);
    CHECK(out[3] == 6);
}

TEST_CASE("RequeueDeferredFront: empty inputs and exact-fit are no-op-safe") {
    std::vector<int> empty1, empty2, out;
    smatchet::RequeueDeferredFront(empty1, empty2, 10, out);
    CHECK(out.empty());

    std::vector<int> deferred = {1, 2};
    std::vector<int> arrived = {3, 4};
    smatchet::RequeueDeferredFront(deferred, arrived, 4, out); // exactly at cap -> no trim
    REQUIRE(out.size() == 4);
    CHECK(out[0] == 1);
    CHECK(out[3] == 4);
}

TEST_CASE("TrimDispatcherQueue: drops the oldest droppable entries first, completions only past their cap") {
    // Negative values stand in for completions, non-negative for droppable tasks.
    auto isCompletion = [](int v) { return v < 0; };
    std::vector<int> q = {-1, 0, 1, -2, 2, 3};
    smatchet::DispatcherQueueTrim trim = smatchet::TrimDispatcherQueue(q, 2, 10, isCompletion);
    CHECK(trim.DroppedDroppable == 2);
    CHECK(trim.DroppedCompletions == 0);
    CHECK(trim.CompletionsLeft == 2);
    CHECK(q == std::vector<int>({-1, -2, 2, 3})); // survivors keep their order

    std::vector<int> completions = {-1, -2, -3, 0};
    trim = smatchet::TrimDispatcherQueue(completions, 10, 2, isCompletion);
    CHECK(trim.DroppedCompletions == 1);
    CHECK(trim.CompletionsLeft == 2);
    CHECK(completions == std::vector<int>({-2, -3, 0}));

    std::vector<int> underCaps = {-1, 0};
    trim = smatchet::TrimDispatcherQueue(underCaps, 1, 1, isCompletion);
    CHECK(trim.DroppedDroppable + trim.DroppedCompletions == 0);
    CHECK(underCaps.size() == 2);
}

// A frame-loop exception ends the app, and unwinding used to destroy the rest of the batch unrun and uncounted.
TEST_CASE("MainThreadDispatcher::Drain runs the tasks behind one that throws, and counts the throw") {
    MainThreadDispatcher d;
    std::vector<int> ran;
    d.PostToMainThread([&]() { ran.push_back(1); });
    d.PostToMainThread([]() { throw std::runtime_error("task 2"); });
    d.PostToMainThread([]() { throw 3; });
    d.PostCompletionToMainThread([&]() { ran.push_back(4); });
    std::size_t taken = 0;
    CHECK_NOTHROW(do {
        d.Drain();
        taken += d.LastDrainTaskCount();
    } while (d.LastDrainDeferredCount() > 0));
    CHECK(ran == std::vector<int>{1, 4});
    CHECK(taken == static_cast<std::size_t>(4));
    CHECK(d.FailedTaskCount() == 2u);
    CHECK(d.DroppedTaskCount() == 0u); // they ran: a failure is not a loss
    CHECK(d.QueueLen() == static_cast<std::size_t>(0));
}
