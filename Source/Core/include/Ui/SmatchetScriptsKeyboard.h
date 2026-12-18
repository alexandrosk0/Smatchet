#pragma once

/// The Scripts & Actions window (a plugin) tells the app it has the keyboard, so the app-wide action keys
/// leave F5 (Run) and Ctrl+Shift+V (paste into the script editor) to it. Call once per frame the window is
/// focused, from the UI thread. See Ui/ActionKeysPure.h.
namespace smatchet {
namespace ui {

void NoteScriptsWindowKeyboard();

} // namespace ui
} // namespace smatchet
