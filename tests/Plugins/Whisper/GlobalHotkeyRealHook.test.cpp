// The dictation hotkey's real hook thread (GlobalHotkey_Win32.cpp); no other test checks it. Whether Windows
// lets the hook in depends on the desktop the tests run on, so a refusal is reported and not a failure.

#include "doctest/doctest.h"

#ifdef _WIN32

#include "GlobalHotkey_Win32.h"
#include "HotkeyParse.h"

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>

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

bool SendKey(WORD key, bool down) {
    INPUT event;
    ZeroMemory(&event, sizeof(event));
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = key;
    event.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    return SendInput(1, &event, sizeof(INPUT)) == 1;
}

template <typename Pred> bool WaitFor(Pred pred) {
    for (int i = 0; i < 100 && !pred(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

// Holds Ctrl, Alt and Shift, and lets go of them whatever the test does.
struct HeldModifiers {
    HeldModifiers() { Send(true); }
    ~HeldModifiers() { Send(false); }
    HeldModifiers(const HeldModifiers&) = delete;
    HeldModifiers& operator=(const HeldModifiers&) = delete;

    static void Send(bool down) {
        for (const WORD key :
             {static_cast<WORD>(VK_CONTROL), static_cast<WORD>(VK_MENU), static_cast<WORD>(VK_SHIFT)}) {
            SendKey(key, down);
        }
    }
    static bool Arrived() {
        return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 &&
               (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    }
};

} // namespace

// The on-screen keyboard, a key remapper and a remote-control tool send keys the way this test does.
TEST_CASE("GlobalHotkey_Win32: a combo sent by another program works like a pressed one (#3123)") {
    std::atomic<int> presses{0};
    std::atomic<int> releases{0};
    GlobalHotkey_Win32 listener;
    std::string error;
    if (!listener.Register(UnusedCombo(), [&presses] { ++presses; }, [&releases] { ++releases; }, error)) {
        MESSAGE("no OS hook here: " << error);
        return;
    }
    {
        const HeldModifiers held;
        if (!WaitFor(&HeldModifiers::Arrived)) {
            MESSAGE("this desktop takes no sent keys");
            return;
        }
        CHECK(SendKey(VK_F24, true));
        CHECK(WaitFor([&presses] { return presses.load() == 1; }));
        CHECK(SendKey(VK_F24, false));
        CHECK(WaitFor([&releases] { return releases.load() == 1; }));

        // A key-up that got lost: the key works again on the next press, while a repeat right after the first is none.
        CHECK(SendKey(VK_F24, true));
        CHECK(WaitFor([&presses] { return presses.load() == 2; }));
        CHECK(SendKey(VK_F24, true));
        std::this_thread::sleep_for(std::chrono::milliseconds(3500));
        CHECK(presses.load() == 2);
        CHECK(SendKey(VK_F24, true));
        CHECK(WaitFor([&presses] { return presses.load() == 3; }));
        CHECK(SendKey(VK_F24, false));
        CHECK(WaitFor([&releases] { return releases.load() == 2; }));
    }
    listener.Unregister();
    CHECK(presses.load() == 3);
    CHECK(releases.load() == 2);
}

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
