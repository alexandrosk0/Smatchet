#pragma once

// How tall the Assistant's message box is, and when it says how full it is. No ImGui.

#include <algorithm>
#include <cstddef>

namespace smatchet {
namespace ai {

constexpr int kAiComposerMinLines = 4;
constexpr int kAiComposerMaxLines = 10;

/// Lines `text` takes in the box. A line break at the end opens one more line: the caret is on it.
inline int AiComposerLineCount(const char* text, std::size_t length) {
    return 1 + static_cast<int>(std::count(text, text + length, '\n'));
}

/// Height of the box in pixels: 4 lines tall, it grows with its text up to 10 lines and to half of `room`, so the
/// conversation stays in view. `padding`: what the frame takes above and below the text. `room`: what the box and the
/// conversation share.
inline float AiComposerHeight(int textLines, float lineHeight, float padding, float room) {
    const float least = lineHeight * static_cast<float>(kAiComposerMinLines);
    const float wanted = lineHeight * static_cast<float>((std::min)(textLines, kAiComposerMaxLines)) + padding;
    return (std::max)(least, (std::min)(wanted, room * 0.5f));
}

/// The size counter shows from 80 percent of the limit.
inline bool AiComposerShowsCounter(std::size_t usedBytes, std::size_t limitBytes) {
    return limitBytes > 0 && usedBytes >= limitBytes - limitBytes / 5;
}

} // namespace ai
} // namespace smatchet
