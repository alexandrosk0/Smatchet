#ifndef SMATCHET_UI_SPENT_TYPED_KEY_PURE_H
#define SMATCHET_UI_SPENT_TYPED_KEY_PURE_H

// The character of a bare shortcut key ("/" focuses the search box, "?" opens the shortcut list) after the shortcut
// ran: the press is spent, so the grid's type-to-edit must not read its character as text for the active cell.
// ImGui may deliver the character a frame after the key (it splits a frame that also moved the mouse), and the system
// repeats it while the key is held, so the press stays spent until its key is released. Every other character passes.
// Pure: the keys are ImGuiKey values as ints.

namespace smatchet {
namespace ui {

class SpentTypedKey {
  public:
    /// A shortcut on a character key with no Ctrl / Alt / Super ran on this frame's press.
    void Arm(int key) {
        key_ = key;
        character_ = 0;
    }
    bool Armed() const { return key_ != 0; }
    int Key() const { return key_; }

    /// Once a frame, after the shortcuts ran: takes the spent press's character out of the `count` characters queued
    /// this frame, keeping the others in order, and returns how many are left.
    template <typename Char> int TakeFrom(Char* chars, int count, bool keyDown) {
        if (key_ == 0) {
            return count;
        }
        int kept = 0;
        for (int i = 0; i < count; ++i) {
            const unsigned int c = static_cast<unsigned int>(chars[i]);
            if (character_ == 0) {
                character_ = c; // the first one after the press is the press's own
            }
            if (c != character_) {
                chars[kept++] = chars[i];
            }
        }
        if (!keyDown) {
            key_ = 0;
        }
        return kept;
    }

  private:
    int key_ = 0;
    unsigned int character_ = 0; ///< what the press typed; 0 until it comes
};

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_SPENT_TYPED_KEY_PURE_H
