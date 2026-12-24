#ifndef LUA_CONSOLE_LINES_H
#define LUA_CONSOLE_LINES_H

// The lines behind the Scripting window's output and error lists. Free of ImGui, so tests cover it without a window.

#include <algorithm>
#include <cstddef>
#include <deque>
#include <string>
#include <utility>

struct LuaConsoleLine {
    std::string Text;
    std::size_t Repeats = 1;

    // The drawn size, filled in by the window on first use; 0 = not measured yet.
    float Width = 0.0f;
    float Height = 0.0f;

    /// The text as shown and copied: a repeated line carries its count.
    std::string Shown() const { return Repeats > 1 ? Text + "  (x" + std::to_string(Repeats) + ")" : Text; }
};

/// Keeps the newest lines, up to a number of lines and of bytes. A line equal to the one before it only raises that
/// one's count. Not locked.
class LuaConsoleLines {
  public:
    LuaConsoleLines(std::size_t maxLines, std::size_t maxBytes)
        : maxLines_(std::max<std::size_t>(maxLines, 1)), maxBytes_(maxBytes) {}

    void Add(std::string text) {
        if (!lines_.empty() && lines_.back().Text == text) {
            LuaConsoleLine& last = lines_.back();
            ++last.Repeats;
            last.Width = 0.0f;
            last.Height = 0.0f;
            return;
        }
        LuaConsoleLine line;
        line.Text = std::move(text);
        bytes_ += line.Text.size();
        lines_.push_back(std::move(line));
        while (lines_.size() > maxLines_ || (bytes_ > maxBytes_ && lines_.size() > 1)) { // the newest always stays
            bytes_ -= lines_.front().Text.size();
            lines_.pop_front();
        }
    }

    void Clear() {
        lines_.clear();
        bytes_ = 0;
    }

    bool Empty() const { return lines_.empty(); }
    std::deque<LuaConsoleLine>& Lines() { return lines_; }
    const std::deque<LuaConsoleLine>& Lines() const { return lines_; }

  private:
    std::size_t maxLines_;
    std::size_t maxBytes_;
    std::size_t bytes_ = 0;
    std::deque<LuaConsoleLine> lines_;
};

#endif // LUA_CONSOLE_LINES_H
