#pragma once

// Tap to start and stop for the dictation hotkey: a quick tap keeps recording, the next press ends it. A longer hold
// works as push-to-talk whether the setting is on or not. No Win32, no clock: the caller passes the time.

#include <cstdint>
#include <mutex>

namespace smatchet {
namespace whisper {

/// A press shorter than this is a tap.
constexpr std::int64_t kHotkeyTapMs = 300;

/// The longest a tap keeps recording: the clip-length setting, or its largest value when that is off (0). Without an
/// end, a tap made by accident in another program would leave the microphone on.
inline std::int64_t HotkeyLatchLimitMs(int maxClipSec) {
    constexpr int kLongestSec = 600;
    return static_cast<std::int64_t>(maxClipSec > 0 ? maxClipSec : kLongestSec) * 1000;
}

/// Thread-safe: the hotkey hook thread, a command thread and the UI thread (a cancel) all report here. The answers are
/// decided under the lock and carried out by the caller after it, because starting and stopping the microphone is slow.
class HotkeyTapLatch {
  public:
    enum class OnPressDo { Start, Stop };
    enum class OnReleaseDo { Stop, KeepRecording, Nothing };
    enum class OnWatchDo { Wait, Stop, Done };

    /// Before a press is carried out.
    OnPressDo Press() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (latched_) {
            latched_ = false;
            ignoreRelease_ = true; // the key-up of the press that ends the clip
            return OnPressDo::Stop;
        }
        ignoreRelease_ = false;
        cancelled_ = false;
        return OnPressDo::Start;
    }

    /// After the start that Press() asked for: the hold is timed from when the microphone is on, so a slow device
    /// does not turn a tap into a hold.
    void Started(std::int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        startedAtMs_ = nowMs;
    }

    /// `capturing`: the clip is still being recorded and nobody asked to drop it.
    OnReleaseDo Release(std::int64_t nowMs, bool tapEnabled, bool capturing) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ignoreRelease_) {
            ignoreRelease_ = false;
            return OnReleaseDo::Nothing;
        }
        if (tapEnabled && capturing && !cancelled_ && nowMs - startedAtMs_ < kHotkeyTapMs) {
            latched_ = true;
            ++clip_;
            return OnReleaseDo::KeepRecording;
        }
        latched_ = false; // the clip ends now, whatever kept it recording
        return OnReleaseDo::Stop;
    }

    /// The clip that a tap keeps recording, for Watch().
    std::uint64_t LatchedClip() {
        std::lock_guard<std::mutex> lock(mutex_);
        return clip_;
    }

    /// Asked now and then while `clip` is kept recording. Stop (once) when it reached `limitMs`, Done when it ended
    /// another way.
    OnWatchDo Watch(std::uint64_t clip, std::int64_t nowMs, std::int64_t limitMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!latched_ || clip != clip_) {
            return OnWatchDo::Done;
        }
        if (nowMs - startedAtMs_ < limitMs) {
            return OnWatchDo::Wait;
        }
        latched_ = false;
        ending_ = true;
        return OnWatchDo::Stop;
    }

    /// The clip was cancelled. True when it was latched: no key-up will come, so the caller has to end the capture. A
    /// cancel while the key is still down keeps its release from latching.
    bool CancelLatched() {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool was = latched_;
        latched_ = false;
        ending_ = ending_ || was;
        cancelled_ = true;
        return was;
    }

    /// True once after Watch() or CancelLatched() left a clip for a worker to end. A press that comes before the worker
    /// takes it, and ends the clip before it starts its own; the worker then finds nothing to do.
    bool TakeEnding() {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool was = ending_;
        ending_ = false;
        return was;
    }

  private:
    std::mutex mutex_;
    bool latched_ = false;
    bool ignoreRelease_ = false;
    bool cancelled_ = false;
    bool ending_ = false;
    std::uint64_t clip_ = 0;
    std::int64_t startedAtMs_ = 0;
};

} // namespace whisper
} // namespace smatchet
