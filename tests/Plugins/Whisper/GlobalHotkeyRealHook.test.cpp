// The dictation hotkey's real hook thread (GlobalHotkey_Win32.cpp); no other test checks it. Whether Windows
// lets the hook in depends on the desktop the tests run on, so a refusal is reported and not a failure.

#include "doctest/doctest.h"

#ifdef _WIN32

#include "GlobalHotkey_Win32.h"
#include "HotkeyParse.h"

#include <chrono>
#include <future>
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

// Ends the hook threads of this process that wait for messages, so a Register that hangs fails its test instead of
// stopping the run.
void QuitWaitingHookThreads() {
    HWND window = nullptr;
    while ((window = FindWindowExW(HWND_MESSAGE, window, L"SmatchetWhisperHotkeyMsgWindow", nullptr)) != nullptr) {
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(window, &process);
        if (thread != 0 && process == GetCurrentProcessId()) {
            PostThreadMessageW(thread, WM_QUIT, 0, 0);
        }
    }
}

struct DelayScope {
    explicit DelayScope(std::chrono::milliseconds delay) { GlobalHotkey_Win32::SetHookThreadDelayForTests(delay); }
    ~DelayScope() { GlobalHotkey_Win32::SetHookThreadDelayForTests(std::chrono::milliseconds(0)); }
    DelayScope(const DelayScope&) = delete;
    DelayScope& operator=(const DelayScope&) = delete;
};

} // namespace

TEST_CASE("GlobalHotkey_Win32: the real hook registers, refuses a second one, and can be registered again") {
    GlobalHotkey_Win32 listener;
    CheckRoundTrip(listener);
    CheckRoundTrip(listener);
    listener.Unregister(); // nothing registered: no effect
    CHECK_FALSE(listener.IsRegistered());
}

// #3377: Register gives up on a late hook thread after two seconds and has to come back. The quit message it posted was
// lost when the thread had no message queue yet, and Register then waited for the thread for good.
TEST_CASE("GlobalHotkey_Win32: a hook thread that starts too late ends by itself") {
    GlobalHotkey_Win32 listener;
    std::string error;
    {
        const DelayScope late(std::chrono::milliseconds(5000)); // Register waits 2000
        std::future<bool> result = std::async(std::launch::async, [&] { return Register(listener, error); });
        const bool cameBack = result.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
        CHECK(cameBack);
        while (result.wait_for(std::chrono::milliseconds(200)) != std::future_status::ready) {
            QuitWaitingHookThreads();
        }
        CHECK_FALSE(result.get());
    }
    CHECK(error == "hotkey worker thread did not initialise within 2s");
    CHECK_FALSE(listener.IsRegistered());

    CheckRoundTrip(listener); // the same listener can be used again
}

#endif // _WIN32
