#pragma once

// When a dictation clip ends. A quick tap can keep recording until the next press; a longer hold works as push-to-talk
// whether that setting is on or not. Either way a cancel or the longest clip length ends the clip without waiting for
// the key: a key-up can get lost. No Win32, no clock: the caller passes the time.

#include <cstdint>
#include <limits>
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

/// The same while the key is held, where 0 means no limit, as the setting's hint says.
inline std::int64_t HotkeyHoldLimitMs(int maxClipSec) {
    return maxClipSec > 0 ? HotkeyLatchLimitMs(maxClipSec) : (std::numeric_limits<std::int64_t>::max)();
}

/// Thread-safe: the hotkey hook thread, a command thread and the UI thread (a cancel) all report here. The answers are
/// decided under the lock and carried out by the caller after it, because starting and stopping the microphone is slow.
class HotkeyTapLatch {
  public:
    enum class OnPressDo { Start, Stop };
    enum class OnReleaseDo { Stop, KeepRecording, Nothing };
    enum class OnWatchDo { Wait, Stop, Done };

    /// Before a press is carried out. A held clip whose key-up got lost is left to TakeEnding(): the user did not end
    /// it.
    OnPressDo Press() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (latched_) {
            latched_ = open_ = false;
            ignoreRelease_ = true; // the key-up of the press that ends the clip
            return OnPressDo::Stop;
        }
        if (open_) {
            LeaveToWorker(); // held, but the key came down again: its key-up got lost
        }
        ignoreRelease_ = false;
        cancelled_ = false;
        return OnPressDo::Start;
    }

    /// After the start that Press() asked for, if it worked: the hold is timed from when the microphone is on, so a
    /// slow device does not turn a tap into a hold. Returns the clip, for Watch(). A cancel that came before this
    /// leaves the clip to TakeEnding().
    std::uint64_t Started(std::int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        startedAtMs_ = nowMs;
        open_ = true;
        ++clip_;
        if (cancelled_) {
            LeaveToWorker();
        }
        return clip_;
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
            return OnReleaseDo::KeepRecording;
        }
        latched_ = open_ = false; // the clip ends now, whatever kept it recording
        return OnReleaseDo::Stop;
    }

    /// Asked now and then while `clip` records. Stop (once) when it reached the longest length for `maxClipSec`, Done
    /// when it ended another way.
    OnWatchDo Watch(std::uint64_t clip, std::int64_t nowMs, int maxClipSec) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!open_ || clip != clip_) {
            return OnWatchDo::Done;
        }
        const std::int64_t limitMs = latched_ ? HotkeyLatchLimitMs(maxClipSec) : HotkeyHoldLimitMs(maxClipSec);
        if (nowMs - startedAtMs_ < limitMs) {
            return OnWatchDo::Wait;
        }
        LeaveToWorker();
        return OnWatchDo::Stop;
    }

    /// The clip was cancelled. True when one was recording: the caller then ends the capture, and a key that is still
    /// down has nothing left to do when it comes up.
    bool Cancel() {
        std::lock_guard<std::mutex> lock(mutex_);
        cancelled_ = true;
        const bool was = open_;
        if (was) {
            LeaveToWorker();
        }
        return was;
    }

    /// True once after Press(), Watch(), Cancel() or Started() left a clip for a worker to end. A press that comes
    /// before the worker takes it, and ends the clip before it starts its own; the worker then finds nothing to do.
    bool TakeEnding() {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool was = ending_;
        ending_ = false;
        return was;
    }

  private:
    // Ends the clip without a key press. The caller holds mutex_.
    void LeaveToWorker() {
        ignoreRelease_ = !latched_; // the key is still down
        latched_ = open_ = false;
        ending_ = true;
    }

    std::mutex mutex_;
    bool open_ = false;    // a clip records
    bool latched_ = false; // and a tap keeps it so
    bool ignoreRelease_ = false;
    bool cancelled_ = false;
    bool ending_ = false;
    std::uint64_t clip_ = 0;
    std::int64_t startedAtMs_ = 0;
};

} // namespace whisper
} // namespace smatchet
