// GlobalHotkey_Win32 implementation. The OS hook exists on Windows only; elsewhere
// registering fails, and only the test stand-in (SetFakeHookForTests) works.
// Thread model:
//   * Register() spawns a single message-pump thread (`hookThreadMain`).
//   * That thread:
//       - Installs a low-level keyboard hook via SetWindowsHookEx WH_KEYBOARD_LL.
//       - Creates a message-only window via CreateWindowExW + HWND_MESSAGE and
//         registers the in-focus hotkey with RegisterHotKey on it. (Both the
//         hook and the registered hotkey must live on the message thread.)
//       - Pumps the message loop (GetMessage / DispatchMessage). The LL hook
//         is process-global; the WM_HOTKEY arrives on the same thread.
//   * Unregister() posts WM_QUIT to the thread, joins it, and tears down the
//     hook + window in the thread's finaliser path (so the OS resource owner
//     matches the OS thread that created it).

#include "GlobalHotkey_Win32.h"

#include "HotkeyParse.h"
#include "Logger.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace smatchet {
namespace whisper {

#if defined(_WIN32)

namespace {

// A single global pointer to the active LL hook owner. The low-level keyboard
// hook callback is a free function (LRESULT CALLBACK), so it needs a way to
// reach the Impl that owns its state. We keep at most one GlobalHotkey_Win32
// registered at a time (one push-to-talk descriptor per process); on second
// Register without an intervening Unregister, the call fails before touching
// any state, so the global never has competing writers.
class HookOwnerSlot {
  public:
    void Set(struct GlobalHotkey_Win32::Impl* p) noexcept {
        std::lock_guard<std::mutex> lk(mutex_);
        owner_ = p;
    }
    struct GlobalHotkey_Win32::Impl* Get() noexcept {
        std::lock_guard<std::mutex> lk(mutex_);
        return owner_;
    }

  private:
    std::mutex mutex_;
    struct GlobalHotkey_Win32::Impl* owner_ = nullptr;
};

HookOwnerSlot& OwnerSlot() {
    static HookOwnerSlot s;
    return s;
}

// In-focus hotkey id passed to RegisterHotKey + WM_HOTKEY. Any nonzero int
// works; we pick a distinctive value so a stray WM_HOTKEY (very unusual) is
// recognisable in a debugger trace.
constexpr int kRegisteredHotkeyId = 0xCAFE;

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

} // namespace

struct GlobalHotkey_Win32::Impl {
    hotkey::Hotkey hk;
    PressCallback onPress;
    ReleaseCallback onRelease;

    HHOOK hook = nullptr;
    HWND messageWindow = nullptr;
    // Set by the hook thread once it can receive messages; 0 before that.
    std::atomic<DWORD> threadId{0};
    // Tells a hook thread that is not that far yet to end instead of starting.
    std::atomic<bool> stop{false};
    std::thread thread;

    std::atomic<bool> registered{false};
    // Rising-edge guard for the LL hook path. WASAPI / multi-event devices
    // occasionally repeat WM_KEYDOWN even with LLKHF_REPEAT clear; we treat the
    // logical "pressed" state as edge-triggered.
    std::atomic<bool> pressed{false};

    // Startup hand-shake so Register() returns success only after the worker
    // has finished installing the hook + window. The worker writes
    // `startupError` (empty on success), signals `startupDone`, and only then
    // enters the message pump.
    std::mutex startupMutex;
    std::condition_variable startupCv;
    bool startupDone = false;
    std::string startupError;

    bool RequiredModsHeld(DWORD vk) const {
        // Auto-suppress on the hotkey-key itself — modifier-state queries on
        // the modifier VKs are unreliable in LL hooks (the key event being
        // processed hasn't propagated to async key state yet).
        if (vk == hk.vk) {
            const bool needCtrl = (hk.mods & hotkey::mod::kControl) != 0;
            const bool needAlt = (hk.mods & hotkey::mod::kAlt) != 0;
            const bool needShift = (hk.mods & hotkey::mod::kShift) != 0;
            const bool needWin = (hk.mods & hotkey::mod::kWin) != 0;

            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool winDown =
                ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) || ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);

            if (needCtrl != ctrlDown)
                return false;
            if (needAlt != altDown)
                return false;
            if (needShift != shiftDown)
                return false;
            if (needWin != winDown)
                return false;
            return true;
        }
        return false;
    }
};

namespace {

// Synthesize a benign non-modifier keystroke so Windows does not interpret
// the user's Alt-down ... Alt-up pair (with our hotkey's main vk swallowed
// in the middle) as a menu-activation trigger. VK_CANCEL (the Break key) is
// rarely bound by apps and is a "non-modifier" from Windows' menu-activation
// state-machine point of view — sending a down+up pair makes Alt look
// paired and suppresses the focus-stealing menu-bar pop / system-menu pop.
// Marked as injected via the LL hook's LLMHF_INJECTED flag check below so
// our own hook ignores the synthetic event.
void SuppressAltMenuActivationViaSyntheticKey() {
    INPUT in[2];
    ZeroMemory(in, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CANCEL;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = VK_CANCEL;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    bool swallow = false;
    if (nCode == HC_ACTION) {
        const KBDLLHOOKSTRUCT* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        // Skip events we synthesised ourselves (the Alt-neutraliser
        // SendInput in SuppressAltMenuActivationViaSyntheticKey) so they
        // don't bounce back through our press/release tracking.
        if (k != nullptr && (k->flags & LLKHF_INJECTED) != 0) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }
        if (k != nullptr) {
            struct GlobalHotkey_Win32::Impl* impl = OwnerSlot().Get();
            if (impl != nullptr) {
                const DWORD vk = k->vkCode;
                const bool autoRepeat = (k->flags & LLKHF_UP) == 0 && impl->pressed.load(std::memory_order_acquire);
                if (vk == impl->hk.vk) {
                    if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                        if (!autoRepeat && impl->RequiredModsHeld(vk)) {
                            const bool wasPressed = impl->pressed.exchange(true, std::memory_order_acq_rel);
                            if (!wasPressed && impl->onPress) {
                                try {
                                    impl->onPress();
                                } catch (...) {
                                    LOG_ERROR("GlobalHotkey_Win32: onPress threw");
                                }
                            }
                            // Swallow the down event so the OS doesn't see e.g.
                            // Alt+Space and pop the system menu (which steals
                            // focus from the currently-focused InputText and
                            // leaves the dictation router with no target on
                            // post-back). Auto-repeat downs are also swallowed
                            // to keep the keystroke fully contained.
                            swallow = true;
                            // Also inject a synthetic non-modifier key so the
                            // user's eventual Alt-release does not trigger
                            // menu-bar focus (the "Alt alone" Windows
                            // behaviour, since we just swallowed the only
                            // non-modifier in their Alt+vk combo).
                            SuppressAltMenuActivationViaSyntheticKey();
                        } else if (autoRepeat) {
                            // Already-pressed repeat of the hotkey vk while
                            // we own the press — swallow to avoid leaking
                            // duplicate Space presses to the foreground app.
                            swallow = true;
                        }
                    } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
                        const bool wasPressed = impl->pressed.exchange(false, std::memory_order_acq_rel);
                        if (wasPressed && impl->onRelease) {
                            try {
                                impl->onRelease();
                            } catch (...) {
                                LOG_ERROR("GlobalHotkey_Win32: onRelease threw");
                            }
                            // Swallow the up event so the matched-pair
                            // contract holds — anything downstream that
                            // expected the up only sees it if it also saw
                            // the down (which we just swallowed).
                            swallow = true;
                        }
                    }
                }
            }
        }
    }
    if (swallow) {
        return 1;
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

// Message-only window class used for the in-focus RegisterHotKey path. WM_HOTKEY
// routes to whatever window registered the hotkey, so we need a window to act
// as the dispatch target. Message-only windows (`HWND_MESSAGE` parent) never
// render and are cheap.
constexpr const wchar_t* kMessageWindowClass = L"SmatchetWhisperHotkeyMsgWindow";

LRESULT CALLBACK HotkeyMsgWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_HOTKEY && static_cast<int>(wParam) == kRegisteredHotkeyId) {
        // In-focus path: RegisterHotKey fired. The LL hook also fired (LL hook
        // is process-global and sees all key events) so onPress already ran
        // and `pressed` is true — we suppress the duplicate here. Release is
        // detected by the LL hook on WM_KEYUP.
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool EnsureMessageWindowClass() {
    // Race-free one-shot registration. Multiple threads can hit Register() at
    // once (Preferences rebind triggers ReregisterHotkey on the UI thread while
    // the legacy hook thread is unwinding); call_once guarantees a single
    // RegisterClassExW call and consistent visibility of the s_ok result.
    static std::once_flag s_once;
    static bool s_ok = false;
    std::call_once(s_once, []() {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = HotkeyMsgWindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kMessageWindowClass;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            s_ok = true;
        }
    });
    return s_ok;
}

// See SetHookThreadDelayForTests.
std::atomic<long long>& HookThreadDelayMs() {
    static std::atomic<long long> s{0};
    return s;
}

void HookThreadMain(GlobalHotkey_Win32::Impl* impl) {
    std::this_thread::sleep_for(std::chrono::milliseconds(HookThreadDelayMs().load()));
    // A thread has no message queue until it asks for one, and a WM_QUIT posted before that is lost.
    MSG probe;
    PeekMessageW(&probe, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    // Published first, checked second; StopHookThread does the reverse. So this thread sees `stop`, or WM_QUIT reaches
    // its queue. Both atomics keep the default (sequentially consistent) order for that.
    impl->threadId = GetCurrentThreadId();
    if (impl->stop) {
        return;
    }

    auto signalStartup = [impl](const std::string& err) {
        {
            std::lock_guard<std::mutex> lk(impl->startupMutex);
            impl->startupError = err;
            impl->startupDone = true;
        }
        impl->startupCv.notify_all();
    };

    if (!EnsureMessageWindowClass()) {
        signalStartup("failed to register message-only window class");
        return;
    }

    const HWND msgWindow = CreateWindowExW(0, kMessageWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                           GetModuleHandleW(nullptr), nullptr);
    if (msgWindow == nullptr) {
        signalStartup("CreateWindowExW(HWND_MESSAGE) failed");
        return;
    }
    impl->messageWindow = msgWindow;

    if (!RegisterHotKey(msgWindow, kRegisteredHotkeyId, impl->hk.mods, impl->hk.vk)) {
        const DWORD lastErr = GetLastError();
        DestroyWindow(msgWindow);
        impl->messageWindow = nullptr;
        signalStartup(std::string("RegisterHotKey failed (likely already claimed) — GetLastError=") +
                      std::to_string(lastErr));
        return;
    }

    OwnerSlot().Set(impl);
    impl->hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    if (impl->hook == nullptr) {
        const DWORD lastErr = GetLastError();
        OwnerSlot().Set(nullptr);
        UnregisterHotKey(msgWindow, kRegisteredHotkeyId);
        DestroyWindow(msgWindow);
        impl->messageWindow = nullptr;
        signalStartup(std::string("SetWindowsHookEx(WH_KEYBOARD_LL) failed — GetLastError=") + std::to_string(lastErr));
        return;
    }

    impl->registered.store(true, std::memory_order_release);
    signalStartup(std::string());

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Tear-down on this same thread (OS resource owner == OS thread).
    if (impl->hook != nullptr) {
        UnhookWindowsHookEx(impl->hook);
        impl->hook = nullptr;
    }
    OwnerSlot().Set(nullptr);
    if (impl->messageWindow != nullptr) {
        UnregisterHotKey(impl->messageWindow, kRegisteredHotkeyId);
        DestroyWindow(impl->messageWindow);
        impl->messageWindow = nullptr;
    }
    impl->registered.store(false, std::memory_order_release);
}

// Ends the hook thread, however far it has come, and waits for it.
void StopHookThread(GlobalHotkey_Win32::Impl& impl) {
    impl.stop = true;
    const DWORD tid = impl.threadId;
    if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (impl.thread.joinable()) {
        impl.thread.join();
    }
    impl.threadId = 0;
}

} // namespace

bool GlobalHotkey_Win32::RegisterOsHook(const hotkey::Hotkey& hk, PressCallback onPress, ReleaseCallback onRelease,
                                        std::string& outError) {
    outError.clear();
    if (impl_->registered.load(std::memory_order_acquire) || impl_->thread.joinable()) {
        outError = "hotkey already registered";
        return false;
    }
    if (hk.vk == 0) {
        outError = "hotkey has no key";
        return false;
    }
    if (hk.mods == 0) {
        // Refuse modifier-free hotkeys at registration time. A bare global key
        // (e.g. just "Space") would steal every key event from the rest of the
        // system; it is never what the user means even if they hand-edit the
        // Preferences descriptor. The Preferences capture UI already refuses
        // bare-key combos, but we belt-and-suspender it here so config-file or
        // CLI callers cannot bypass.
        outError = "hotkey must include at least one modifier (Ctrl / Alt / Shift / Win)";
        return false;
    }
    if (OwnerSlot().Get() != nullptr) {
        outError = "another GlobalHotkey_Win32 instance already owns the LL hook in this process";
        return false;
    }

    impl_->hk = hk;
    impl_->onPress = std::move(onPress);
    impl_->onRelease = std::move(onRelease);
    impl_->pressed.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(impl_->startupMutex);
        impl_->startupDone = false;
        impl_->startupError.clear();
    }
    impl_->stop = false;

    impl_->thread = std::thread(HookThreadMain, impl_.get());

    // Block briefly until the worker either reports success or fails to
    // install the hook. A 2-second ceiling is generous — Win32 SetWindowsHookEx
    // returns in microseconds in normal operation.
    std::unique_lock<std::mutex> lk(impl_->startupMutex);
    if (!impl_->startupCv.wait_for(lk, std::chrono::seconds(2), [this]() { return impl_->startupDone; })) {
        outError = "hotkey worker thread did not initialise within 2s";
        lk.unlock();
        StopHookThread(*impl_);
        return false;
    }
    if (!impl_->startupError.empty()) {
        outError = impl_->startupError;
        lk.unlock();
        StopHookThread(*impl_);
        return false;
    }
    return true;
}

void GlobalHotkey_Win32::UnregisterOsHook() {
    if (!impl_) {
        return;
    }
    StopHookThread(*impl_);
    impl_->pressed.store(false, std::memory_order_release);
    impl_->onPress = PressCallback();
    impl_->onRelease = ReleaseCallback();
}

bool GlobalHotkey_Win32::IsOsHookRegistered() const noexcept {
    return impl_ && impl_->registered.load(std::memory_order_acquire);
}

void GlobalHotkey_Win32::SetHookThreadDelayForTests(std::chrono::milliseconds delay) {
    HookThreadDelayMs().store(delay.count());
}

#else // !_WIN32

// Stub for non-Windows hosts: there is no OS hook to install, so registering fails.

struct GlobalHotkey_Win32::Impl {};

// cppcheck-suppress functionStatic
bool GlobalHotkey_Win32::RegisterOsHook(const hotkey::Hotkey& /*hk*/, PressCallback /*onPress*/,
                                        ReleaseCallback /*onRelease*/, std::string& outError) {
    outError = "GlobalHotkey_Win32 is Windows-only";
    return false;
}

// cppcheck-suppress functionStatic
void GlobalHotkey_Win32::UnregisterOsHook() {}

// cppcheck-suppress functionStatic
bool GlobalHotkey_Win32::IsOsHookRegistered() const noexcept { return false; }

void GlobalHotkey_Win32::SetHookThreadDelayForTests(std::chrono::milliseconds /*delay*/) {}

#endif // _WIN32

namespace {

// UI thread only (see SetFakeHookForTests).
std::shared_ptr<GlobalHotkey_Win32::FakeHook>& FakeHookSlot() {
    static std::shared_ptr<GlobalHotkey_Win32::FakeHook> s;
    return s;
}

} // namespace

void GlobalHotkey_Win32::SetFakeHookForTests(std::shared_ptr<FakeHook> fake) { FakeHookSlot() = std::move(fake); }

GlobalHotkey_Win32::GlobalHotkey_Win32() : impl_(std::make_unique<Impl>()) {} // pimpl — Impl complete here

GlobalHotkey_Win32::~GlobalHotkey_Win32() { Unregister(); }

bool GlobalHotkey_Win32::Register(const hotkey::Hotkey& hk, PressCallback onPress, ReleaseCallback onRelease,
                                  std::string& outError) {
    const std::shared_ptr<FakeHook> fake = FakeHookSlot();
    if (fake == nullptr && fakeOwner_ == nullptr) {
        return RegisterOsHook(hk, std::move(onPress), std::move(onRelease), outError);
    }
    if (fakeOwner_ != nullptr || IsOsHookRegistered()) {
        outError = "hotkey already registered";
        return false;
    }
    fakeCombo_ = hotkey::Stringify(hk);
    fake->calls.push_back("register " + fakeCombo_);
    outError = fake->registerError;
    if (!outError.empty()) {
        return false;
    }
    fake->onPress = std::move(onPress);
    fake->onRelease = std::move(onRelease);
    fakeOwner_ = fake;
    fakeRegistered_.store(true, std::memory_order_release);
    return true;
}

void GlobalHotkey_Win32::Unregister() {
    if (fakeOwner_ != nullptr) {
        fakeRegistered_.store(false, std::memory_order_release);
        fakeOwner_->calls.push_back("unregister " + fakeCombo_);
        fakeOwner_->onPress = PressCallback();
        fakeOwner_->onRelease = ReleaseCallback();
        fakeOwner_.reset();
        return;
    }
    UnregisterOsHook();
}

bool GlobalHotkey_Win32::IsRegistered() const noexcept {
    return fakeRegistered_.load(std::memory_order_acquire) || IsOsHookRegistered();
}

bool IsThisProcessForeground() {
#if defined(_WIN32)
    DWORD ownerPid = 0;
    const HWND front = ::GetForegroundWindow();
    return front != nullptr && ::GetWindowThreadProcessId(front, &ownerPid) != 0 && ownerPid == ::GetCurrentProcessId();
#else
    return true;
#endif
}

} // namespace whisper
} // namespace smatchet
