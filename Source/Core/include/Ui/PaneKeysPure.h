#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

/// Dispatch rules for the tab keys (Ctrl+W, Ctrl+T, Ctrl+Tab, Ctrl+1..9). Pure and ImGui-free so they are
/// testable without a UI loop; SmatchetUI::dispatchKeybindings applies them beside
/// GlobalShortcutAllowedUnderModal. They gate a key press, never the command: CLI, MCP and Lua calls to the
/// same command id run as before.
namespace smatchet {
namespace ui {

/// Commands a key press must not run while a text field has the caret. Every Ctrl combo otherwise fires in a
/// text field (dispatchKeybindings' typing gate lets them through so Ctrl+F and friends work from anywhere),
/// and a close chord in the middle of an edit would take the tab, and the edit with it.
inline bool PaneKeyBlockedWhileTyping(const char* commandId) {
    return commandId != nullptr && std::strcmp(commandId, "pane.close") == 0;
}

/// Commands a key press runs only when a grid pane window had the keyboard on the last frame. `pane.close`
/// with no id acts on the last focused pane, which would be a tab the user is not looking at while
/// Preferences, the Log or the Assistant has the keyboard.
inline bool PaneKeyNeedsPaneWindowFocus(const char* commandId) {
    return commandId != nullptr && std::strcmp(commandId, "pane.close") == 0;
}

/// True for a pane.* command. The pane windows exist only in the desktop layout; the mobile shell never
/// applies a pane request, so a pane key pressed there would leave a latch armed for the way back.
inline bool IsPaneCommandId(const char* commandId) {
    return commandId != nullptr && std::strncmp(commandId, "pane.", 5) == 0;
}

/// True when a key press of `commandId` may run. `typing` is ImGui's WantTextInput; `paneWindowFocused` is
/// whether a grid pane window held ImGui focus on the last frame (UiDrawSession::lastPaneFocusReport);
/// `desktopMode` is false while the mobile shell is up.
inline bool PaneKeyAllowed(const char* commandId, bool typing, bool paneWindowFocused, bool desktopMode) {
    if (!desktopMode && IsPaneCommandId(commandId)) {
        return false;
    }
    if (typing && PaneKeyBlockedWhileTyping(commandId)) {
        return false;
    }
    if (!paneWindowFocused && PaneKeyNeedsPaneWindowFocus(commandId)) {
        return false;
    }
    return true;
}

/// Zero-based tab position for `pane.focus`, or -1 when there is none. `index` is 1-based (Ctrl+1 is the
/// first tab), `last` picks the last tab whatever the count (Ctrl+9). `last` wins over `index`. An index
/// past the last tab resolves to nothing, as in a browser: Ctrl+5 with three tabs does nothing.
inline int ResolvePaneTabIndex(int paneCount, int index, bool last) {
    if (paneCount <= 0) {
        return -1;
    }
    if (last) {
        return paneCount - 1;
    }
    if (index < 1 || index > paneCount) {
        return -1;
    }
    return index - 1;
}

/// What tells the nine pane.focus rows apart in the shortcut editor, which shows the command's summary for
/// every one of them: " (tab 3)" for {"index":3}, " (last tab)" for {"last":true}, empty for any other
/// args. A plain scan, not a JSON parse: the defaults are the only args this reads, and a row whose args
/// were edited into something else simply shows no suffix.
inline std::string PaneFocusRowSuffix(const std::string& commandId, const std::string& argsJson) {
    if (commandId != "pane.focus") {
        return std::string();
    }
    if (argsJson.find("\"last\"") != std::string::npos && argsJson.find("true") != std::string::npos) {
        return " (last tab)";
    }
    const std::size_t at = argsJson.find("\"index\"");
    if (at == std::string::npos) {
        return std::string();
    }
    const std::size_t colon = argsJson.find(':', at);
    if (colon == std::string::npos) {
        return std::string();
    }
    const long n = std::strtol(argsJson.c_str() + colon + 1, nullptr, 10);
    return n >= 1 && n <= 99 ? " (tab " + std::to_string(n) + ")" : std::string();
}

} // namespace ui
} // namespace smatchet
