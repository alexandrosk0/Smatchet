#pragma once

// Up / Down in the Assistant's message box: recall of earlier prompts. No ImGui.
// The arrows recall only while the box is empty or shows a recalled prompt nobody changed, and only from the first
// (Up) or last (Down) line, so they keep moving the caret inside any other text.

#include "AiTypes.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace ai {

/// The user's own messages, newest first; the same prompt sent twice in a row counts once. One longer than `maxBytes`
/// cannot fit the box and is left out.
inline std::vector<std::string> AiPromptsNewestFirst(const std::vector<AiMessage>& history, std::size_t maxBytes) {
    std::vector<std::string> prompts;
    for (std::size_t i = history.size(); i > 0; --i) {
        const AiMessage& m = history[i - 1];
        const bool usable = m.Role == "user" && !m.Content.empty() && m.Content.size() <= maxBytes;
        if (usable && (prompts.empty() || prompts.back() != m.Content)) {
            prompts.push_back(m.Content);
        }
    }
    return prompts;
}

inline bool AiCaretOnFirstLine(const char* text, int caret) {
    for (int i = 0; i < caret; ++i) {
        if (text[i] == '\n') {
            return false;
        }
    }
    return true;
}

inline bool AiCaretOnLastLine(const char* text, int length, int caret) {
    for (int i = caret; i < length; ++i) {
        if (text[i] == '\n') {
            return false;
        }
    }
    return true;
}

class AiPromptRecall {
  public:
    /// Whether the arrows recall while the box shows `text`.
    bool Owns(const std::string& text) const { return text.empty() || (back_ > 0 && text == shown_); }

    /// One step to an older (`older`) or newer prompt. True when the box changes to `out`; past the newest prompt it
    /// is empty again.
    bool Step(const std::vector<std::string>& newestFirst, const std::string& text, bool older, std::string& out) {
        if (!Owns(text)) {
            return false;
        }
        if (text.empty()) {
            back_ = 0;
        }
        if (older) {
            if (back_ >= newestFirst.size()) {
                return false;
            }
            ++back_;
        } else {
            if (back_ == 0) {
                return false;
            }
            --back_;
        }
        shown_ = back_ == 0 || back_ > newestFirst.size() ? std::string() : newestFirst[back_ - 1];
        out = shown_;
        return true;
    }

  private:
    std::size_t back_ = 0; // how many prompts back from the newest; 0 = not recalling
    std::string shown_;
};

} // namespace ai
} // namespace smatchet
