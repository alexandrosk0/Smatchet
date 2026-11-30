#pragma once

// Process-wide cold-start timeline: four steady-clock marks, each set once (the first Mark wins), read by the
// cold-start perf scenario. A mark is one relaxed atomic load when it is already set and one compare-exchange the
// first time, so a call on the frame path costs nothing measurable after the first frame. No SQLite, no I/O, no
// lock, no allocation. Kept free of GLFW / OpenGL / ImGui includes: the DX12 target compiles it too.
//
// Callers:
//   ProcessStart        — first statement of the standalone main() (after the DLL search hardening), and the
//                         Unreal host's SmatchetHost_Create (the plugin's StartupModule has no Core includes).
//   CacheOpenBegin      — AppController::LaunchStartupCacheOpen_, the launch open (not a later reopen).
//   CacheOpenPublished  — end of FinishStartupCacheOpen_, the launch open only, and not a session-only fallback.
//   FirstFramePresented — the first presented frame of a visible window in each standalone loop, never a skipped
//                         0x0 one, and the first frame the Unreal host's RenderDrawData records for the engine.

#include <atomic>
#include <cstdint>

namespace smatchet {

enum class StartupMark : int { ProcessStart = 0, CacheOpenBegin, CacheOpenPublished, FirstFramePresented };

class StartupTimeline {
  public:
    static constexpr int kMarkCount = 4;

    /// Records the mark at the current steady-clock time. The first call for a mark wins; later calls do nothing.
    static void Mark(StartupMark mark) noexcept;

    /// True once the mark has been recorded.
    static bool IsMarked(StartupMark mark) noexcept;

    /// Whole milliseconds from ProcessStart to the mark; -1 when either is unset or the mark precedes ProcessStart.
    static std::int64_t MsSinceProcessStart(StartupMark mark) noexcept;

    /// Fractional milliseconds from `from` to `to`; -1.0 when either is unset or `to` precedes `from`.
    static double ElapsedMs(StartupMark from, StartupMark to) noexcept;

    /// Clears every mark. Tests only: production never resets the timeline.
    static void ResetForTest() noexcept;

  private:
    static std::atomic<std::int64_t>& Slot(StartupMark mark) noexcept;
};

} // namespace smatchet
