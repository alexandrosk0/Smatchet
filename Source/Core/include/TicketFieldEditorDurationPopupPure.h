#pragma once

#include <cstddef>
#include <string>

// Typed characters that arrive before a field has the caret, for the inline cell editor and the duration field. Pure
// (no ImGui: the caller passes the queried state). Such a character would be lost: SetKeyboardFocusHere() is applied on
// the next frame, the character queue is cleared at the end of this one, and a field activated that way skips the
// characters of its first frame. So the caller puts the queued characters into the text itself and asks for the caret
// separately.
namespace TicketFieldEditorDurationPopupPure {

// Printable typed character (one that should land in the input). Filters ALL control codes below
// 0x20 plus DEL (0x7F) — this covers the navigation/dismiss keys the Win32 backend queues via
// WM_CHAR (\r Enter, \x1b Escape, \b Backspace, \t Tab) and also the control codes Ctrl+letter
// combos produce as WM_CHAR — those keep their existing key-handling behaviour.
inline bool IsPrintableTypedChar(unsigned int c) { return c >= 0x20 && c != 0x7F; }

// True if a printable keystroke should go to a field that does not have the caret. anyItemActive: some widget already
// owns the keystroke (e.g. another InputText is consuming the queue) and it is never taken from it.
inline bool ShouldPullFocusForTypedChar(bool anyItemActive, bool hasPrintableQueuedChar) {
    return !anyItemActive && hasPrintableQueuedChar;
}

// Writes codepoint `c` (at most U+10FFFF) as UTF-8 into enc and returns its length. Here so the header stays ImGui-free
// for the desktop test build; equivalent to ImTextCharToUtf8 for valid scalar values.
inline size_t EncodeTypedChar(unsigned int c, char (&enc)[4]) {
    size_t n = 0;
    if (c < 0x80) {
        enc[n++] = static_cast<char>(c);
    } else if (c < 0x800) {
        enc[n++] = static_cast<char>(0xC0 | (c >> 6));
        enc[n++] = static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        enc[n++] = static_cast<char>(0xE0 | (c >> 12));
        enc[n++] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        enc[n++] = static_cast<char>(0x80 | (c & 0x3F));
    } else {
        enc[n++] = static_cast<char>(0xF0 | (c >> 18));
        enc[n++] = static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        enc[n++] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        enc[n++] = static_cast<char>(0x80 | (c & 0x3F));
    }
    return n;
}

// Appends the printable chars of a typed-character queue to a growing string. Returns true if at least one landed.
inline bool AppendTypedChars(const unsigned int* queueChars, int queueCount, std::string& text) {
    const size_t before = text.size();
    for (int i = 0; queueChars != nullptr && i < queueCount; ++i) {
        if (IsPrintableTypedChar(queueChars[i]) && queueChars[i] <= 0x10FFFF) {
            char enc[4];
            text.append(enc, EncodeTypedChar(queueChars[i], enc));
        }
    }
    return text.size() != before;
}

// The same onto the end of a fixed buffer. Non-printables and codepoints above
// U+10FFFF are skipped; encoding stops at the first char that would not fit alongside the
// terminator, keeping whatever already landed. buf stays NUL-terminated. Returns true if at least
// one char landed — the caller then marks the buffer manually-edited and arms the caret-to-end
// focus return. See the header comment above for why a direct splice (not next-frame queue
// replay) is required.
inline bool SpliceTypedCharsIntoBuf(const unsigned int* queueChars, int queueCount, char* buf, size_t bufSize) {
    if (buf == nullptr || bufSize == 0 || queueChars == nullptr) {
        return false;
    }
    size_t len = 0;
    while (len < bufSize && buf[len] != '\0') {
        ++len;
    }
    if (len >= bufSize) {
        return false; // unterminated input buffer — refuse rather than write past the end
    }
    bool splicedAny = false;
    for (int i = 0; i < queueCount; ++i) {
        const unsigned int c = queueChars[i];
        if (!IsPrintableTypedChar(c) || c > 0x10FFFF) {
            continue;
        }
        char enc[4];
        const size_t n = EncodeTypedChar(c, enc);
        if (len + n + 1 > bufSize) {
            break; // would not fit with the terminator — keep what already landed
        }
        for (size_t k = 0; k < n; ++k) {
            buf[len++] = enc[k];
        }
        splicedAny = true;
    }
    buf[len] = '\0';
    return splicedAny;
}

} // namespace TicketFieldEditorDurationPopupPure
