#pragma once

/// How long a growing text field may get (SmatchetInput::GrowingText / GrowingMultiline). No ImGui here: the widget
/// hands over the text and the caret, and these say which bytes to take back out.

#include <algorithm>
#include <cstddef>

namespace smatchet {
namespace textinput {

/// The most characters typing or pasting can grow a field to: Jira's own limit for a text field. Longer text would be
/// refused on save, and a runaway paste must not reach a one-line editor.
constexpr std::size_t kMaxFieldChars = 32767;

inline bool IsUtf8Continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

/// Characters (code points) in `len` bytes of UTF-8.
inline std::size_t CountCodePoints(const char* text, std::size_t len) {
    return static_cast<std::size_t>(std::count_if(text, text + len, [](char c) { return !IsUtf8Continuation(c); }));
}

/// The same, or 0 while the byte count already proves the text is within `cap`: the per-frame form.
inline std::size_t CountCodePointsPast(const char* text, std::size_t len, std::size_t cap) {
    return len <= cap ? 0 : CountCodePoints(text, len);
}

/// Bytes to delete; Count 0 when the text may stay as it is.
struct TextCut {
    std::size_t Pos;
    std::size_t Count;
};

/// What to delete so an edit does not grow the text past `cap` characters. `charsBefore` is the longest the
/// field may stay: a value that was already longer when the caret entered (it came from the tracker) keeps its length
/// and can be shortened, and that undone; it only cannot grow. The characters just before the caret go, since those are
/// the ones typed or pasted; when there are not enough of them the end of the text goes instead. Whole characters only.
inline TextCut OverflowCut(const char* text, std::size_t len, std::size_t cursor, std::size_t charsBefore,
                           std::size_t cap) {
    TextCut cut = {0, 0};
    const std::size_t chars = CountCodePointsPast(text, len, cap);
    const std::size_t limit = (std::max)(cap, charsBefore);
    if (chars <= limit) {
        return cut;
    }
    std::size_t excess = chars - limit;
    std::size_t end = (std::min)(cursor, len);
    while (end > 0 && end < len && IsUtf8Continuation(text[end])) {
        --end;
    }
    if (CountCodePoints(text, end) < excess) {
        end = len;
    }
    std::size_t start = end;
    while (excess > 0 && start > 0) {
        --start;
        if (!IsUtf8Continuation(text[start])) {
            --excess;
        }
    }
    cut.Pos = start;
    cut.Count = end - start;
    return cut;
}

} // namespace textinput
} // namespace smatchet
