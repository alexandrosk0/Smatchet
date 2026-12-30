#ifndef SMATCHET_STANDALONE_DX12_GPU_WAIT_PURE_H
#define SMATCHET_STANDALONE_DX12_GPU_WAIT_PURE_H

// How long the standalone DX12 renderer waits for the GPU, and what a wait result allows.
// Every wait runs on the UI thread, so each has a limit. A wait that ran out proves nothing about the GPU:
// it may still read the memory. Only the fence's completed value allows reuse or release.
// No D3D12 or Windows types, so the tests run on every platform.

#include <cstdint>

namespace smatchet {
namespace standalone {
namespace dx12wait {

/// Limit of the waits of one frame: Resize() and BeginFrame() can both use it up in the same frame, and
/// together they stay within the 100 ms the UI thread may block.
constexpr std::uint32_t kFrameWaitMs = 50;
/// Limit where the caller needs the result now: a screenshot, and the last wait before the GPU objects go.
constexpr std::uint32_t kFlushWaitMs = 2000;
/// Skipped frames in a row before the stall is logged (about two seconds).
constexpr int kSkippedFramesBeforeLog = 40;

/// True when the GPU is done with all work up to `target`. A removed device reports UINT64_MAX: it runs nothing.
constexpr bool GpuReached(std::uint64_t completed, std::uint64_t target) { return completed >= target; }

/// The fence value the next frame has to wait for. Its own slot's last submission is enough for the command
/// allocator and the vertex buffers. When a texture is to be uploaded or destroyed, all submitted work has to be
/// done: a frame of the other slot may still sample a texture that is destroyed now, and the ImGui backend waits
/// for its upload without a limit, behind everything queued before it.
constexpr std::uint64_t FrameFenceTarget(std::uint64_t slotFence, std::uint64_t lastSignaled, bool textureWorkPending) {
    return textureWorkPending ? lastSignaled : slotFence;
}

/// Whether the swap chain has to be resized before the next frame. Also at an unchanged size while a failed resize
/// has left no render targets: only another one can bring them back.
constexpr bool NeedsResize(bool sameSize, bool hasRenderTargets) { return !sameSize || !hasRenderTargets; }

enum class PacingWait {
    Signaled,
    TimedOut,
    Failed ///< No usable handle.
};

enum class FrameAction {
    Draw,
    Skip ///< Touch no GPU object; try the same frame slot again next time.
};

/// `slotFree`: the fence reached FrameFenceTarget. The frame-latency object only paces the frames and protects no
/// memory, so a failed wait on it does not stop the drawing.
/// `resizePending`: a resize waits for the GPU to be idle. Drawing on would keep a slow GPU busy, and the window
/// would keep its old size for good.
constexpr FrameAction DecideFrame(bool deviceLost, bool resizePending, bool slotFree, PacingWait pacing) {
    return (!deviceLost && !resizePending && slotFree && pacing != PacingWait::TimedOut) ? FrameAction::Draw
                                                                                         : FrameAction::Skip;
}

/// True once per stall, for the frame that reaches the logging threshold.
constexpr bool ShouldLogStall(int skippedFramesInARow) { return skippedFramesInARow == kSkippedFramesBeforeLog; }

/// Waits until `gpu` has completed `target`, for at most `limitMs`. Returns whether it has.
/// `Gpu` provides `CompletedValue()`, `NowMs()` (monotonic) and `WaitForEvent(target, ms)`, which returns false
/// when it cannot wait. The event may be left over from an earlier wait, so the loop trusts the value alone.
template <typename Gpu> bool WaitForGpu(Gpu& gpu, std::uint64_t target, std::uint32_t limitMs) {
    const std::uint64_t start = gpu.NowMs();
    while (!GpuReached(gpu.CompletedValue(), target)) {
        const std::uint64_t elapsed = gpu.NowMs() - start;
        if (elapsed >= limitMs) {
            return false;
        }
        if (!gpu.WaitForEvent(target, static_cast<std::uint32_t>(limitMs - elapsed))) {
            return GpuReached(gpu.CompletedValue(), target);
        }
    }
    return true;
}

} // namespace dx12wait
} // namespace standalone
} // namespace smatchet

#endif // SMATCHET_STANDALONE_DX12_GPU_WAIT_PURE_H
