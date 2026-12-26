// The dictation hotkey's real hook thread (GlobalHotkey_Win32.cpp); every other test uses a fake hook. Whether Windows
// lets the hook in depends on the desktop the tests run on, so a refusal is reported and not a failure.

#include "doctest/doctest.h"

#ifdef _WIN32

#include "GlobalHotkey_Win32.h"
#include "HotkeyParse.h"

#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using smatchet::whisper::GlobalHotkey_Win32;
namespace hotkey = smatchet::whisper::hotkey;

namespace {

hotkey::Hotkey UnusedCombo() { // one nobody presses
    hotkey::Hotkey combo;
    combo.mods = hotkey::mod::kControl | hotkey::mod::kAlt | hotkey::mod::kShift;
    combo.vk = VK_F24;
    return combo;
}

bool Register(GlobalHotkey_Win32& listener, std::string& error) {
    return listener.Register(UnusedCombo(), GlobalHotkey_Win32::PressCallback(), GlobalHotkey_Win32::ReleaseCallback(),
                             error);
}

// Registers and unregisters `listener`, which has no hook yet.
void CheckRoundTrip(GlobalHotkey_Win32& listener) {
    std::string error;
    if (!Register(listener, error)) {
        MESSAGE("no OS hook here: " << error);
        CHECK_FALSE(error.empty());
        CHECK(error != "hotkey already registered");
        CHECK_FALSE(listener.IsRegistered());
        return;
    }
    CHECK(listener.IsRegistered());
    CHECK_FALSE(Register(listener, error));
    CHECK(error == "hotkey already registered");
    CHECK(listener.IsRegistered());
    listener.Unregister();
    CHECK_FALSE(listener.IsRegistered());
}

} // namespace

TEST_CASE("GlobalHotkey_Win32: the real hook registers, refuses a second one, and can be registered again") {
    GlobalHotkey_Win32 listener;
    CheckRoundTrip(listener);
    CheckRoundTrip(listener);
    listener.Unregister(); // nothing registered: no effect
    CHECK_FALSE(listener.IsRegistered());
}

#endif // _WIN32
