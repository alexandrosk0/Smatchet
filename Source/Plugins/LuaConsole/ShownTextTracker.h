#pragma once

namespace lua_console_detail {

/// Tells whether the text in the editor was already on screen when the user pressed a button. A button acts on the
/// release, and a load can land between the two.
class ShownTextTracker {
  public:
    void OnTextReplaced() { ++text_; } ///< a load blanked or filled the editor, or the user edited it
    /// `visible`: false when the pane clipped the editor away. Returns true the first time the current text is visible.
    bool OnTextDrawn(bool visible) {
        if (!visible || drawn_ == text_) {
            return false;
        }
        drawn_ = text_;
        return true;
    }
    void OnPress() { pressed_ = drawn_; }
    bool ShownAtPress() const { return pressed_ == text_; }

  private:
    unsigned long long text_ = 1;
    unsigned long long drawn_ = 0;
    unsigned long long pressed_ = 0;
};

} // namespace lua_console_detail
