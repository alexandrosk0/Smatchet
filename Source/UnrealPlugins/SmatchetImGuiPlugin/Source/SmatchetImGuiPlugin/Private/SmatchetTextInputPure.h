#pragma once

// Turns the WM_CHAR stream into characters for ImGui. No Unreal or Windows types, so
// tests/Core/UnrealTextInputPure.test.cpp runs it without an engine.

#include <cstdint>

namespace smatchet {
namespace unreal_input {

/// WM_CHAR carries one UTF-16 unit per message: a character outside the BMP (an emoji) arrives as two.
class Utf16TextAssembler {
  public:
    /// Returns the character that `unit` completes, or 0 when there is none to type: the first half of a pair, a
    /// half without its partner, or a control character (Ctrl+V arrives as 0x16, Backspace as 0x08; ImGui handles
    /// those as keys).
    std::uint32_t Push(std::uint16_t unit) {
        const std::uint16_t high = pendingHigh_;
        pendingHigh_ = 0;
        if (unit >= 0xD800u && unit <= 0xDBFFu) {
            pendingHigh_ = unit;
            return 0;
        }
        if (unit >= 0xDC00u && unit <= 0xDFFFu) {
            return high == 0 ? 0u : 0x10000u + ((high - 0xD800u) << 10) + (unit - 0xDC00u);
        }
        const bool control = unit < 0x20u || (unit >= 0x7Fu && unit < 0xA0u);
        return control ? 0u : unit;
    }

  private:
    std::uint16_t pendingHigh_ = 0;
};

} // namespace unreal_input
} // namespace smatchet
