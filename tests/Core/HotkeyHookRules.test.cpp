// What the dictation hotkey's keyboard hook does with a key event (HotkeyHookRules.h).

#include <doctest/doctest.h>

#include "HotkeyHookRules.h"

namespace hotkey = smatchet::whisper::hotkey;

TEST_CASE("HotkeyHookRules: only the hook's own key events are passed over (#3123)") {
    CHECK(hotkey::IsOwnKeyEvent(true, hotkey::kOwnKeyTag));
    CHECK_FALSE(hotkey::IsOwnKeyEvent(true, 0u));                      // on-screen keyboard, remapper, remote control
    CHECK_FALSE(hotkey::IsOwnKeyEvent(true, hotkey::kOwnKeyTag + 1u)); // another program's own mark
    CHECK_FALSE(hotkey::IsOwnKeyEvent(false, 0u));                     // a real key
    CHECK_FALSE(hotkey::IsOwnKeyEvent(false, hotkey::kOwnKeyTag));
}

TEST_CASE("HotkeyHookRules: a key-down long after the last one is a new press, not a repeat") {
    CHECK(hotkey::IsAutoRepeat(true, 0u));
    CHECK(hotkey::IsAutoRepeat(true, 2000u)); // the slowest repeat Windows can be set to
    CHECK_FALSE(hotkey::IsAutoRepeat(true, 3000u));
    CHECK_FALSE(hotkey::IsAutoRepeat(false, 0u));
}

TEST_CASE("HeldHotkey: one press per hold, and the key alone goes to the program in front") {
    using Down = hotkey::HeldHotkey::OnDownDo;
    hotkey::HeldHotkey held;
    CHECK(held.Down(1000u, false) == Down::PassOn);
    CHECK_FALSE(held.Up());
    CHECK(held.Down(2000u, true) == Down::Start);
    CHECK(held.Down(2500u, true) == Down::Swallow);
    CHECK(held.Down(2530u, false) == Down::Swallow); // the modifiers came up first
    CHECK(held.Down(5500u, true) == Down::Swallow);  // counted from the last repeat, not from the press
    CHECK(held.Up());
    CHECK_FALSE(held.Up());
    CHECK(held.Down(5600u, true) == Down::Start); // at once: the key-up came
    held.Reported(10000u);                        // the microphone took its time
    CHECK(held.Down(10030u, true) == Down::Swallow);
    held.Reset();
    CHECK_FALSE(held.Up());
}

TEST_CASE("HeldHotkey: after a lost key-up the combo works again, and the key alone keeps its own key-up") {
    using Down = hotkey::HeldHotkey::OnDownDo;
    hotkey::HeldHotkey held;
    CHECK(held.Down(0xFFFFFF00u, true) == Down::Start);
    CHECK(held.Down(0x00000010u, true) == Down::Swallow); // the clock wrapped: 272 ms later
    CHECK(held.Down(0x00001000u, true) == Down::Start);
    CHECK(held.Down(0x00003000u, false) == Down::PassOn);
    CHECK_FALSE(held.Up()); // passed on as well, and no clip ends as if the user had let go of the hotkey
}

TEST_CASE("HotkeyHookRules: a key is sent only for a hotkey that needs it, and never Break (#3122)") {
    constexpr unsigned int kVkCancel = 0x03u; // with Ctrl held it is Ctrl+Break, which ends a console program
    CHECK(hotkey::MenuSuppressingKey(hotkey::mod::kControl) == 0u);
    CHECK(hotkey::MenuSuppressingKey(hotkey::mod::kShift) == 0u);
    CHECK(hotkey::MenuSuppressingKey(hotkey::mod::kControl | hotkey::mod::kShift) != 0u); // switches the layout
    CHECK(hotkey::MenuSuppressingKey(0u) == 0u);
    for (unsigned int mods = 0u; mods < 16u; ++mods) {
        if ((mods & (hotkey::mod::kAlt | hotkey::mod::kWin)) != 0u) {
            CHECK(hotkey::MenuSuppressingKey(mods) != 0u);
        }
        CHECK(hotkey::MenuSuppressingKey(mods) != kVkCancel);
    }
}
