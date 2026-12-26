// WhisperHotkeyTapLatch.test.cpp — a tap of the dictation hotkey keeps recording, the next press ends the clip.

#include "HotkeyTapLatch.h"

#include <doctest/doctest.h>

using smatchet::whisper::HotkeyTapLatch;
using Press = HotkeyTapLatch::OnPressDo;
using Release = HotkeyTapLatch::OnReleaseDo;

TEST_CASE("HotkeyTapLatch: with the setting off every release ends the clip") {
    HotkeyTapLatch latch;
    CHECK(latch.Press() == Press::Start);
    latch.Started(1000);
    CHECK(latch.Release(1001, false, true) == Release::Stop);
    CHECK(latch.Press() == Press::Start);
}

TEST_CASE("HotkeyTapLatch: a tap keeps recording, the next press ends it and its release does nothing") {
    HotkeyTapLatch latch;
    CHECK(latch.Press() == Press::Start);
    latch.Started(1000);
    CHECK(latch.Release(1299, true, true) == Release::KeepRecording);
    CHECK(latch.Press() == Press::Stop);
    CHECK(latch.Release(5000, true, false) == Release::Nothing);
    CHECK(latch.Press() == Press::Start); // and the cycle starts over
    latch.Started(6000);
    CHECK(latch.Release(6010, true, true) == Release::KeepRecording);
}

TEST_CASE("HotkeyTapLatch: a second key-up that ends a kept clip leaves nothing latched") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    CHECK(latch.Release(1010, true, true) == Release::KeepRecording);
    CHECK(latch.Release(5000, true, true) == Release::Stop);
    CHECK(latch.Press() == Press::Start); // not the end of a clip that is over
}

TEST_CASE("HotkeyTapLatch: a hold is push-to-talk with the setting on too") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    CHECK(latch.Release(1300, true, true) == Release::Stop);
}

TEST_CASE("HotkeyTapLatch: a press that started nothing, or a cancelled clip, never latches") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    CHECK(latch.Release(1010, true, false) == Release::Stop);
    CHECK_FALSE(latch.CancelLatched());
}

TEST_CASE("HotkeyTapLatch: a cancel before the key comes up keeps the release from latching") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    CHECK_FALSE(latch.CancelLatched());
    CHECK(latch.Release(1010, true, true) == Release::Stop); // the caller read `capturing` before the cancel
    latch.Press();
    latch.Started(2000);
    CHECK(latch.Release(2010, true, true) == Release::KeepRecording); // only that clip
}

TEST_CASE("HotkeyTapLatch: a clip kept recording ends at the limit, once") {
    using Watch = HotkeyTapLatch::OnWatchDo;
    CHECK(smatchet::whisper::HotkeyLatchLimitMs(60) == 60000);
    CHECK(smatchet::whisper::HotkeyLatchLimitMs(0) == 600000); // "unlimited" still ends
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    latch.Release(1010, true, true);
    const std::uint64_t first = latch.LatchedClip();
    CHECK(latch.Watch(first, 60999, 60000) == Watch::Wait);
    CHECK(latch.Watch(first, 61000, 60000) == Watch::Stop);
    CHECK(latch.Watch(first, 61001, 60000) == Watch::Done);
    CHECK(latch.Press() == Press::Start); // the key starts a new clip, it does not end the old one

    latch.Started(70000);
    latch.Release(70010, true, true);
    CHECK(latch.Watch(first, 999999, 60000) == Watch::Done); // a watch left over from the first clip
    CHECK(latch.Watch(latch.LatchedClip(), 70020, 60000) == Watch::Wait);
}

TEST_CASE("HotkeyTapLatch: a cancel while latched has the caller end the capture, once") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    latch.Release(1010, true, true);
    CHECK(latch.CancelLatched());
    CHECK_FALSE(latch.CancelLatched());
    CHECK(latch.Press() == Press::Start);
}

TEST_CASE("HotkeyTapLatch: a clip ended by a cancel or the limit is ended by one caller only") {
    HotkeyTapLatch latch;
    CHECK_FALSE(latch.TakeEnding());
    latch.Press();
    latch.Started(1000);
    CHECK_FALSE(latch.CancelLatched()); // the key is down: its release ends the clip
    CHECK_FALSE(latch.TakeEnding());
    latch.Release(1010, true, true);

    latch.Press();
    latch.Started(2000);
    latch.Release(2010, true, true);
    CHECK(latch.CancelLatched());
    CHECK_FALSE(latch.CancelLatched()); // a second Esc does not take it back
    CHECK(latch.TakeEnding());          // the next press or the worker, whichever is first
    CHECK_FALSE(latch.TakeEnding());

    latch.Press();
    latch.Started(3000);
    latch.Release(3010, true, true);
    CHECK(latch.Watch(latch.LatchedClip(), 63000, 60000) == HotkeyTapLatch::OnWatchDo::Stop);
    CHECK(latch.TakeEnding());
    CHECK_FALSE(latch.TakeEnding());
}

TEST_CASE("HotkeyTapLatch: the setting turned off while latched still lets the next press end the clip") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    latch.Release(1010, true, true);
    CHECK(latch.Press() == Press::Stop);
    CHECK(latch.Release(1500, false, false) == Release::Nothing);
}
