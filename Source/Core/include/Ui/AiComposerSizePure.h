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

/// Height of the box in pixels: it follows its text from 4 to 10 lines, and past 4 it takes at most half of the panel,
/// so the conversation stays in view.
inline float AiComposerHeight(int textLines, float lineHeight, float panelHeight) {
    const int lines = (std::min)((std::max)(textLines, kAiComposerMinLines), kAiComposerMaxLines);
    const float least = lineHeight * static_cast<float>(kAiComposerMinLines);
    return (std::max)(least, (std::min)(lineHeight * static_cast<float>(lines), panelHeight * 0.5f));
}

/// The size counter shows from 80 percent of the limit.
inline bool AiComposerShowsCounter(std::size_t usedBytes, std::size_t limitBytes) {
    return limitBytes > 0 && usedBytes >= limitBytes - limitBytes / 5;
}

} // namespace ai
} // namespace smatchet
