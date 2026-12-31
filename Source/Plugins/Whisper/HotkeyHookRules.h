#pragma once

// What the Win32 keyboard hook (GlobalHotkey_Win32.cpp) does with a key event, apart from the Win32 calls: which
// events are its own, and which key keeps the held modifiers from opening a menu. No Win32 include, so the unit tests
// cover it on every host.

#include "HotkeyParse.h"

#include <atomic>
#include <cstdint>

namespace smatchet {
namespace whisper {
namespace hotkey {

/// Marks the key events the hook sends itself (INPUT ki.dwExtraInfo, read back as KBDLLHOOKSTRUCT::dwExtraInfo).
constexpr std::uintptr_t kOwnKeyTag = 0x534D5744u;

/// An unassigned virtual key: no program gives it a meaning.
constexpr unsigned int kVkUnassigned = 0xE8u;

/// True for an event the hook sent itself, which it lets through. Every other event counts as the user's key, an
/// injected one too: the on-screen keyboard, a key remapper and a remote-control tool all inject theirs (#3123).
constexpr bool IsOwnKeyEvent(bool injected, std::uintptr_t extraInfo) { return injected && extraInfo == kOwnKeyTag; }

/// Whether a key-down is the repeat of a key that is still held. `pressed`: no key-up came since the last down, which
/// was `sinceLastDownMs` ago. The key-up can get lost (a lock screen, a remote session that drops), so a down after a
/// long pause is a new press. Windows repeats a held key every 2 s at the slowest (Filter Keys).
constexpr bool IsAutoRepeat(bool pressed, std::uint32_t sinceLastDownMs) { return pressed && sinceLastDownMs < 3000u; }

/// Whether the hotkey is held, from its own key's events. Reset() may come from any thread, the events from one.
class HeldHotkey {
  public:
    enum class OnDownDo {
        Start,   // a press of the whole combo: report it, and keep the event from the program in front
        Swallow, // the repeat of such a press
        PassOn   // the key without the modifiers: the program in front gets it, and its key-up
    };

    /// `nowMs` may wrap around.
    OnDownDo Down(std::uint32_t nowMs, bool modifiersHeld) {
        const bool repeat = IsAutoRepeat(pressed_.load(std::memory_order_acquire), nowMs - lastDownMs_);
        lastDownMs_ = nowMs;
        if (repeat) {
            return OnDownDo::Swallow;
        }
        // Without the modifiers a press that still counts as held is over too: its key-up got lost.
        pressed_.store(modifiersHeld, std::memory_order_release);
        return modifiersHeld ? OnDownDo::Start : OnDownDo::PassOn;
    }

    /// After the press was reported. That can take seconds (a slow microphone), in which no repeat reaches the hook:
    /// the pause before the next one counts from here.
    void Reported(std::uint32_t nowMs) { lastDownMs_ = nowMs; }

    /// True for the key-up of a press that Down() started: report it, and keep the event back as the key-down was.
    bool Up() { return pressed_.exchange(false, std::memory_order_acq_rel); }

    void Reset() { pressed_.store(false, std::memory_order_release); }

  private:
    std::atomic<bool> pressed_{false};
    std::uint32_t lastDownMs_ = 0;
};

/// Windows can be set to switch the keyboard layout with these two.
constexpr unsigned int kLayoutSwitch = mod::kControl | mod::kShift;

/// The key to send after the hotkey's own key was swallowed, or 0 for none. Windows sees Alt or Win go down and up
/// with nothing between, and would open the menu bar or the Start menu; Ctrl with Shift can switch the keyboard layout
/// the same way. Either one of them alone does nothing (#3122).
constexpr unsigned int MenuSuppressingKey(unsigned int mods) {
    return (mods & (mod::kAlt | mod::kWin)) != 0u || (mods & kLayoutSwitch) == kLayoutSwitch ? kVkUnassigned : 0u;
}

} // namespace hotkey
} // namespace whisper
} // namespace smatchet
