#include <doctest/doctest.h>

#include "../../Source/Standalone/Dx12GpuWaitPure.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

using namespace smatchet::standalone::dx12wait;

namespace {

// A GPU on a virtual clock: `value` is completed at `doneAtMs`. A wait returns at the completion, at its
// time limit, or at once when a stale event is pending.
struct FakeGpu {
    std::uint64_t value = 0;
    std::uint64_t doneAtMs = 0;
    std::uint64_t now = 1000;
    int staleEvents = 0;
    bool canWait = true;
    int waits = 0;

    std::uint64_t NowMs() const { return now; }
    std::uint64_t CompletedValue() const { return now >= doneAtMs ? value : 0; }
    bool WaitForEvent(std::uint64_t /*target*/, std::uint32_t ms) {
        ++waits;
        if (!canWait) {
            return false;
        }
        if (staleEvents > 0) {
            --staleEvents;
            return true;
        }
        const std::uint64_t limit = now + ms;
        now = (doneAtMs > now && doneAtMs < limit) ? doneAtMs : limit;
        return true;
    }
};

constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

} // namespace

TEST_CASE("Dx12GpuWait: a GPU that never finishes ends the wait at its limit, not finished") {
    FakeGpu gpu;
    gpu.value = 7;
    gpu.doneAtMs = kNever;
    CHECK_FALSE(WaitForGpu(gpu, 7, kFrameWaitMs));
    CHECK(gpu.now == 1000 + kFrameWaitMs);
}

TEST_CASE("Dx12GpuWait: finished work needs no wait, and work that finishes in time ends it early") {
    FakeGpu gpu;
    gpu.value = 7;
    CHECK(WaitForGpu(gpu, 7, kFrameWaitMs));
    CHECK(gpu.waits == 0);

    gpu.doneAtMs = gpu.now + 20;
    CHECK(WaitForGpu(gpu, 7, kFrameWaitMs));
    CHECK(gpu.now == 1020);
}

TEST_CASE("Dx12GpuWait: an event left over from an earlier wait is not taken as finished work") {
    FakeGpu gpu;
    gpu.value = 7;
    gpu.doneAtMs = kNever;
    gpu.staleEvents = 1;
    CHECK_FALSE(WaitForGpu(gpu, 7, kFrameWaitMs));
    CHECK(gpu.waits == 2);
}

TEST_CASE("Dx12GpuWait: a wait that cannot be made ends at once and reports what the fence says") {
    FakeGpu gpu;
    gpu.value = 7;
    gpu.doneAtMs = kNever;
    gpu.canWait = false;
    CHECK_FALSE(WaitForGpu(gpu, 7, kFlushWaitMs));
    CHECK(gpu.waits == 1);
}

TEST_CASE("Dx12GpuWait: a removed device has finished everything") {
    CHECK(GpuReached(std::numeric_limits<std::uint64_t>::max(), 25327));
    CHECK(GpuReached(5, 5));
    CHECK_FALSE(GpuReached(4, 5));
}

TEST_CASE("Dx12GpuWait: a frame is drawn only when the fence proves its slot free") {
    CHECK(DecideFrame(false, false, true, PacingWait::Signaled) == FrameAction::Draw);
    CHECK(DecideFrame(false, false, false, PacingWait::Signaled) == FrameAction::Skip);
    CHECK(DecideFrame(false, false, false, PacingWait::Failed) == FrameAction::Skip);
    CHECK(DecideFrame(false, false, true, PacingWait::TimedOut) == FrameAction::Skip);
    CHECK(DecideFrame(true, false, true, PacingWait::Signaled) == FrameAction::Skip);
    CHECK(DecideFrame(false, true, true, PacingWait::Signaled) == FrameAction::Skip);
    // The pacing object protects no memory: without a usable one the frames are only not paced.
    CHECK(DecideFrame(false, false, true, PacingWait::Failed) == FrameAction::Draw);
}

TEST_CASE("Dx12GpuWait: a pending resize gets its turn on a slow GPU that is never idle by itself") {
    // The frame loop of Dx12Bootstrap: two slots, a GPU that works through the frames one after the other.
    struct SlowGpu {
        std::vector<std::uint64_t> doneAt; // of fence value index + 1
        std::uint64_t now = 0;
        std::uint64_t NowMs() const { return now; }
        std::uint64_t CompletedValue() const {
            std::uint64_t value = 0;
            while (value < doneAt.size() && doneAt[static_cast<std::size_t>(value)] <= now) {
                ++value;
            }
            return value;
        }
        bool WaitForEvent(std::uint64_t target, std::uint32_t ms) {
            const std::uint64_t done = doneAt[static_cast<std::size_t>(target - 1)];
            now = done < now + ms ? done : now + ms;
            return true;
        }
    };
    for (const std::uint64_t frameMs : {20u, 60u, 80u, 300u}) {
        CAPTURE(frameMs);
        SlowGpu gpu;
        std::uint64_t slots[2] = {0, 0};
        std::uint64_t frame = 0;
        bool resized = false;
        for (int pass = 0; pass < 200 && !resized; ++pass) {
            gpu.now += 2; // the UI work of a pass
            const bool wantsResize = pass >= 10;
            const bool pending = wantsResize && !WaitForGpu(gpu, gpu.doneAt.size(), kFrameWaitMs);
            resized = wantsResize && !pending;
            const std::uint64_t target = FrameFenceTarget(slots[(frame + 1) % 2], gpu.doneAt.size(), false);
            const bool slotFree = WaitForGpu(gpu, target, kFrameWaitMs);
            if (DecideFrame(false, pending, slotFree, PacingWait::Signaled) == FrameAction::Draw) {
                ++frame;
                const std::uint64_t start = gpu.doneAt.empty() ? gpu.now : std::max(gpu.now, gpu.doneAt.back());
                gpu.doneAt.push_back(start + frameMs);
                slots[frame % 2] = gpu.doneAt.size();
            }
        }
        CHECK(resized);
    }
}

TEST_CASE("Dx12GpuWait: texture work waits for every submitted frame, not only for its own slot") {
    CHECK(FrameFenceTarget(10, 11, false) == 10);
    CHECK(FrameFenceTarget(10, 11, true) == 11);
}

TEST_CASE("Dx12GpuWait: a stall is logged once, and one frame blocks the UI thread for at most 100 ms") {
    int logged = 0;
    for (int skipped = 1; skipped <= 10 * kSkippedFramesBeforeLog; ++skipped) {
        logged += ShouldLogStall(skipped) ? 1 : 0;
    }
    CHECK(logged == 1);
    CHECK(2 * kFrameWaitMs <= 100);
}

TEST_CASE("Dx12GpuWait: a resize that left no render targets is asked for again at any size") {
    CHECK(NeedsResize(true, false)); // the window is back at its old size
    CHECK(NeedsResize(false, false));
    CHECK(NeedsResize(false, true));
    CHECK_FALSE(NeedsResize(true, true));
}
