#include <doctest/doctest.h>

#include "TicketFieldEditorDurationPopupPure.h"

#include <cstring>
#include <string>
#include <vector>

using TicketFieldEditorDurationPopupPure::AppendTypedChars;
using TicketFieldEditorDurationPopupPure::IsPrintableTypedChar;
using TicketFieldEditorDurationPopupPure::ShouldPullFocusForTypedChar;
using TicketFieldEditorDurationPopupPure::SpliceTypedCharsIntoBuf;

// Characters typed before a field has the caret: which count as text, when they are taken, and how they land in a fixed
// buffer and in a growing string.

TEST_CASE("IsPrintableTypedChar: printable characters land in the input") {
    CHECK(IsPrintableTypedChar(' '));
    CHECK(IsPrintableTypedChar('2'));
    CHECK(IsPrintableTypedChar('h'));
    CHECK(IsPrintableTypedChar('~'));
    CHECK(IsPrintableTypedChar(0x00E9u)); // é — non-ASCII text is typed text too
}

TEST_CASE("IsPrintableTypedChar: all WM_CHAR control codes below 0x20 plus DEL are filtered") {
    CHECK_FALSE(IsPrintableTypedChar('\r')); // Enter
    CHECK_FALSE(IsPrintableTypedChar('\n'));
    CHECK_FALSE(IsPrintableTypedChar(0x1Bu)); // Escape
    CHECK_FALSE(IsPrintableTypedChar('\b'));  // Backspace
    CHECK_FALSE(IsPrintableTypedChar('\t'));  // Tab
    CHECK_FALSE(IsPrintableTypedChar(0x01u)); // Ctrl+A queued as WM_CHAR control code
    CHECK_FALSE(IsPrintableTypedChar(0x1Fu)); // top of the C0 range
    CHECK_FALSE(IsPrintableTypedChar(0x7Fu)); // DEL
}

TEST_CASE("ShouldPullFocusForTypedChar: only a printable character that no item is taking") {
    CHECK(ShouldPullFocusForTypedChar(/*anyItemActive=*/false, /*hasPrintableQueuedChar=*/true));
    CHECK_FALSE(ShouldPullFocusForTypedChar(/*anyItemActive=*/true, true));
    CHECK_FALSE(ShouldPullFocusForTypedChar(false, /*hasPrintableQueuedChar=*/false));
}

TEST_CASE("AppendTypedChars: printables land whole at the end, whatever the length of the text") {
    std::string text(600, 'x');
    const unsigned int queue[] = {'a', 0x1Bu, 0x00E9u, 0x1F600u, 0x110000u};
    CHECK(AppendTypedChars(queue, 5, text));
    CHECK(text == std::string(600, 'x') + "a\xC3\xA9\xF0\x9F\x98\x80");
    const unsigned int controls[] = {'\r', '\t'};
    CHECK_FALSE(AppendTypedChars(controls, 2, text));
    CHECK_FALSE(AppendTypedChars(nullptr, 2, text));
}

TEST_CASE("SpliceTypedCharsIntoBuf: ASCII chars append at the end, NUL-terminated") {
    char buf[16] = "1";
    const unsigned int queue[] = {'2', 'h'};
    CHECK(SpliceTypedCharsIntoBuf(queue, 2, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "12h") == 0);
}

TEST_CASE("SpliceTypedCharsIntoBuf: control chars in the queue are skipped, printables land") {
    char buf[16] = "";
    const unsigned int queue[] = {0x1Bu, '2', '\r', 'h'};
    CHECK(SpliceTypedCharsIntoBuf(queue, 4, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "2h") == 0);
}

TEST_CASE("SpliceTypedCharsIntoBuf: a long mixed batch lands every printable that fits") {
    // The filter dropdown offers the whole queue: 64 printable, 64 control, then 40 more printable
    // characters must all land in a 128-byte buffer, whatever the number of queued entries.
    std::vector<unsigned int> queue;
    for (int i = 0; i < 64; ++i) {
        queue.push_back('a');
    }
    for (int i = 0; i < 64; ++i) {
        queue.push_back(0x09u);
    }
    for (int i = 0; i < 40; ++i) {
        queue.push_back('b');
    }
    char buf[128] = "";
    CHECK(SpliceTypedCharsIntoBuf(queue.data(), static_cast<int>(queue.size()), buf, sizeof(buf)));
    CHECK(std::strlen(buf) == 104);
    CHECK(buf[63] == 'a');
    CHECK(buf[64] == 'b');
    CHECK(buf[103] == 'b');
}

TEST_CASE("SpliceTypedCharsIntoBuf: non-ASCII codepoint is UTF-8 encoded (2-byte)") {
    char buf[16] = "";
    const unsigned int queue[] = {0x00E9u}; // é -> 0xC3 0xA9
    CHECK(SpliceTypedCharsIntoBuf(queue, 1, buf, sizeof(buf)));
    CHECK(static_cast<unsigned char>(buf[0]) == 0xC3u);
    CHECK(static_cast<unsigned char>(buf[1]) == 0xA9u);
    CHECK(buf[2] == '\0');
}

TEST_CASE("SpliceTypedCharsIntoBuf: stops at bufSize, keeps what landed, stays terminated") {
    char buf[4] = "1";
    const unsigned int queue[] = {'2', 'h', 'm'}; // '2' and 'h' fit (3 chars + NUL), 'm' must not
    CHECK(SpliceTypedCharsIntoBuf(queue, 3, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "12h") == 0);
}

TEST_CASE("SpliceTypedCharsIntoBuf: multibyte char that would straddle bufSize is dropped whole") {
    char buf[4] = "12";
    const unsigned int queue[] = {0x00E9u}; // needs 2 bytes + NUL, only 1 byte free
    CHECK_FALSE(SpliceTypedCharsIntoBuf(queue, 1, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "12") == 0);
}

TEST_CASE("SpliceTypedCharsIntoBuf: nothing printable or degenerate args -> false, buf untouched") {
    char buf[8] = "1h";
    const unsigned int queue[] = {0x1Bu, '\r'};
    CHECK_FALSE(SpliceTypedCharsIntoBuf(queue, 2, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "1h") == 0);
    CHECK_FALSE(SpliceTypedCharsIntoBuf(queue, 0, buf, sizeof(buf)));
    CHECK_FALSE(SpliceTypedCharsIntoBuf(nullptr, 2, buf, sizeof(buf)));
    CHECK_FALSE(SpliceTypedCharsIntoBuf(queue, 2, nullptr, 8));
    CHECK_FALSE(SpliceTypedCharsIntoBuf(queue, 2, buf, 0));
}
