// Unreal overlay: what a stream of WM_CHAR messages types (#3286). Delivery of the messages needs an engine.

#include "../../Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/SmatchetTextInputPure.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {

std::vector<std::uint32_t> Typed(std::initializer_list<std::uint16_t> units) {
    smatchet::unreal_input::Utf16TextAssembler assembler;
    std::vector<std::uint32_t> out;
    for (const std::uint16_t unit : units) {
        const std::uint32_t c = assembler.Push(unit);
        if (c != 0) {
            out.push_back(c);
        }
    }
    return out;
}

using Chars = std::vector<std::uint32_t>;

} // namespace

TEST_CASE("Utf16TextAssembler: characters typed with AltGr arrive as they are") {
    CHECK(Typed({'@', '[', '{', '\\', 0x20AC}) == Chars{'@', '[', '{', '\\', 0x20AC});
    CHECK(Typed({' ', 'a', 'A', 0x00E9, 0xFFFD}) == Chars{' ', 'a', 'A', 0x00E9, 0xFFFD});
}

TEST_CASE("Utf16TextAssembler: control characters are keys, not text") {
    // Ctrl+V, Backspace, Tab, Enter, Esc, Ctrl+Backspace, a C1 control.
    CHECK(Typed({0x16, 0x08, 0x09, 0x0D, 0x1B, 0x7F, 0x85}).empty());
}

TEST_CASE("Utf16TextAssembler: a surrogate pair is one character") {
    CHECK(Typed({0xD83D, 0xDE00}) == Chars{0x1F600});
    CHECK(Typed({0xD800, 0xDC00, 0xDBFF, 0xDFFF}) == Chars{0x10000, 0x10FFFF});
}

TEST_CASE("Utf16TextAssembler: a half without its partner types nothing and does not eat what follows") {
    CHECK(Typed({0xDE00, 'a'}) == Chars{'a'});
    CHECK(Typed({0xD83D, 'a', 0xDE00, 'b'}) == Chars{'a', 'b'});
    CHECK(Typed({0xD83D, 0xD83D, 0xDE00}) == Chars{0x1F600});
}

TEST_CASE("Unreal key events type their character only where no WM_CHAR does, and never with Ctrl or Alt held") {
    using smatchet::unreal_input::KeyEventCharacter;
    CHECK(KeyEventCharacter(false, false, 'a') == 'a');
    CHECK(KeyEventCharacter(false, false, 0x20AC) == 0x20AC);
    CHECK(KeyEventCharacter(false, false, 0) == 0); // a key without a character, such as F1
    CHECK(KeyEventCharacter(false, true, 'v') == 0);
    CHECK(KeyEventCharacter(true, false, 'a') == 0);
    CHECK(KeyEventCharacter(true, true, 'q') == 0);
}
