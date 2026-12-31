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
    CHECK_FALSE(latch.Cancel());
    latch.Press(); // no microphone: nothing started
    CHECK_FALSE(latch.Cancel());
}

TEST_CASE("HotkeyTapLatch: a cancel while the key is down ends the clip, and the key-up has nothing left to do") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    CHECK(latch.Cancel());
    CHECK(latch.TakeEnding());
    CHECK(latch.Release(1010, true, true) == Release::Nothing); // the caller read `capturing` before the cancel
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
    const std::uint64_t first = latch.Started(1000);
    latch.Release(1010, true, true);
    CHECK(latch.Watch(first, 60999, 60) == Watch::Wait);
    CHECK(latch.Watch(first, 61000, 60) == Watch::Stop);
    CHECK(latch.Watch(first, 61001, 60) == Watch::Done);
    CHECK(latch.Press() == Press::Start); // the key starts a new clip, it does not end the old one

    const std::uint64_t second = latch.Started(70000);
    latch.Release(70010, true, true);
    CHECK(latch.Watch(first, 999999, 60) == Watch::Done); // a watch left over from the first clip
    CHECK(latch.Watch(second, 70020, 60) == Watch::Wait);
}

TEST_CASE("HotkeyTapLatch: a cancel while latched has the caller end the capture, once") {
    HotkeyTapLatch latch;
    latch.Press();
    latch.Started(1000);
    latch.Release(1010, true, true);
    CHECK(latch.Cancel());
    CHECK_FALSE(latch.Cancel());
    CHECK(latch.Press() == Press::Start);
}

TEST_CASE("HotkeyTapLatch: a clip ended by a cancel or the limit is ended by one caller only") {
    HotkeyTapLatch latch;
    CHECK_FALSE(latch.TakeEnding());
    latch.Press();
    latch.Started(1000);
    latch.Release(1500, true, true); // a normal end leaves nothing
    CHECK_FALSE(latch.Cancel());
    CHECK_FALSE(latch.TakeEnding());

    latch.Press();
    latch.Started(2000);
    latch.Release(2010, true, true);
    CHECK(latch.Cancel());
    CHECK_FALSE(latch.Cancel()); // a second Esc does not take it back
    CHECK(latch.TakeEnding());   // the next press or the worker, whichever is first
    CHECK_FALSE(latch.TakeEnding());

    latch.Press();
    const std::uint64_t clip = latch.Started(3000);
    latch.Release(3010, true, true);
    CHECK(latch.Watch(clip, 63000, 60) == HotkeyTapLatch::OnWatchDo::Stop);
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

TEST_CASE("HotkeyTapLatch: a held clip whose key-up never comes ends at the limit too") {
    using Watch = HotkeyTapLatch::OnWatchDo;
    HotkeyTapLatch latch;
    latch.Press();
    const std::uint64_t held = latch.Started(1000);
    CHECK(latch.Watch(held, 60999, 60) == Watch::Wait);
    CHECK(latch.Watch(held, 9999999, 0) == Watch::Wait); // the setting's 0: no limit while the key is held
    CHECK(latch.Watch(held, 61000, 60) == Watch::Stop);
    CHECK(latch.TakeEnding());
    CHECK(latch.Release(62000, true, true) == Release::Nothing); // the key-up came after all
    CHECK(latch.Press() == Press::Start);
    latch.Started(70000);
    CHECK(latch.Release(71000, true, true) == Release::Stop); // and the next clip ends as usual
}

TEST_CASE("HotkeyTapLatch: a press while a clip is held ends that one, not as the user's, and starts the next") {
    HotkeyTapLatch latch;
    latch.Press();
    const std::uint64_t lost = latch.Started(1000);
    CHECK(latch.Press() == Press::Start);
    CHECK(latch.TakeEnding());
    const std::uint64_t next = latch.Started(9000);
    CHECK_FALSE(latch.TakeEnding());
    CHECK(latch.Watch(lost, 9010, 60) == HotkeyTapLatch::OnWatchDo::Done);
    CHECK(latch.Watch(next, 9010, 60) == HotkeyTapLatch::OnWatchDo::Wait);
    CHECK(latch.Release(9500, true, true) == Release::Stop); // the key-up counts for the new clip
}

TEST_CASE("HotkeyTapLatch: a cancel that comes before the start is counted ends that clip") {
    HotkeyTapLatch latch;
    latch.Press();
    CHECK_FALSE(latch.Cancel());
    const std::uint64_t clip = latch.Started(1000);
    CHECK(latch.TakeEnding());
    CHECK(latch.Watch(clip, 1010, 60) == HotkeyTapLatch::OnWatchDo::Done);
    CHECK(latch.Release(1020, true, true) == Release::Nothing);
}
