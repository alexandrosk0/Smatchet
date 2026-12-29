#pragma once

#include "Ui/PaneKeysPure.h"

#include <cstring>
#include <string>

/// Dispatch rules for the app-wide action keys (refresh, save view, Views dashboard, paste as plain text).
/// Pure and ImGui-free so they are testable without a UI loop; SmatchetUI::dispatchKeybindings applies them
/// beside GlobalShortcutAllowedUnderModal. They gate a key press, never the command: CLI, MCP, Lua and the
/// palette run the same command id from anywhere.
namespace smatchet {
namespace ui {

/// "This window had the keyboard on the last frame it drew." Keys are dispatched before any window draws,
/// so a window's own focus is only known one frame late; a window that stops drawing stops holding it.
struct KeyboardStamp {
    int Frame = -1;
    void Note(int now) { Frame = now; }
    bool HeldAt(int now) const { return Frame >= 0 && now - Frame <= 1; }
};

/// Where the keyboard was when a bound key was pressed.
struct ActionKeyContext {
    bool typing = false;                    ///< a text field, or the Scripts editor, has the caret
    bool focusedPaneHasKeyboard = false;    ///< desktop layout, and the focused grid pane's window has it
    bool viewUnsaved = false;               ///< the unsaved-query strip is up
    bool viewsDashboardHasKeyboard = false; ///< the Views dashboard has it
    bool scriptsHasKeyboard = false;        ///< Scripts & Actions has it
};

/// True when a press bound to `commandId` may run. `plainF5` is F5 with no modifier, which belongs to the
/// Scripts window's Run button while that window has the keyboard, whatever command the chord is bound to.
inline bool ActionKeyAllowed(const char* commandId, bool plainF5, const ActionKeyContext& at) {
    if (commandId == nullptr) {
        return false;
    }
    if (plainF5 && at.scriptsHasKeyboard) {
        return false;
    }
    if (std::strcmp(commandId, "view.save_active") == 0 || std::strcmp(commandId, "view.save_as_new") == 0) {
        return at.focusedPaneHasKeyboard && at.viewUnsaved;
    }
    if (std::strcmp(commandId, "view.dashboard.apply") == 0) {
        return at.viewsDashboardHasKeyboard;
    }
    if (std::strcmp(commandId, "view.dashboard.new_view") == 0) {
        // Creates data, so a chord typed into a query field must not reach it.
        return at.viewsDashboardHasKeyboard && !at.typing;
    }
    return true;
}

/// True for a command whose menu item is greyed out until a tracker connection has worked once
/// (TrackerConfig::BackendHasBeenReachable): its key must not run then either. "Skip for now" on the first-run
/// setup opens the menus with that flag still off. Ctrl+O and Ctrl+Shift+E run one command; only Ctrl+O, "Open
/// Project View", needs the tracker, and its args say so.
inline bool KeyNeedsTracker(const std::string& commandId, const std::string& argsJson) {
    static const char* const kNeedsTracker[] = {"ui.command_palette",    "ui.open_view",    "view.switcher",
                                                "view.refresh_active",   "issue.new_draft", "view.toggle.bulk_import",
                                                "view.toggle.mcp_server"};
    for (const char* const id : kNeedsTracker) {
        if (commandId == id) {
            return true;
        }
    }
    return commandId == "view.toggle.views_dashboard" && argsJson.find("open_project_view") != std::string::npos;
}

/// Whether a new issue can be drafted: the header button, the draft row, File > New Issue and issue.new_draft all ask
/// this. Only the Read-only preference refuses. A tracker error banner does not: the draft of a tracker that cannot
/// be reached goes to the offline queue (AppController::CreateOrQueueIssueAsync).
inline bool NewIssueDraftAllowed(bool readOnlyPreference) { return !readOnlyPreference; }

/// Whether the grid header offers "+ New Issue". Before a tracker was ever reached (trackerEverReached is
/// TrackerConfig::BackendHasBeenReachable) the welcome state is drawn in place of the table, so a row could not show.
inline bool NewIssueButtonShown(bool trackerEverReached, bool readOnlyPreference) {
    return trackerEverReached && NewIssueDraftAllowed(readOnlyPreference);
}

/// Ctrl+Shift+V over a text field is "paste as plain text", as in a browser: no binding on the chord runs, and
/// the field is shown Ctrl+V instead. Every Smatchet field is plain text.
inline bool PastesAsPlainText(bool typing, bool ctrl, bool shift, bool alt, bool super, bool keyIsV) {
    return typing && ctrl && shift && !alt && !super && keyIsV;
}

/// Ctrl+B and Ctrl+I while a description or comment box has the caret make the selection bold or italic
/// (Ui/MarkdownFormatPure.h): no binding on the chord runs, so Ctrl+B does not also toggle the side bar.
inline bool FormatsText(bool markdownBoxHasCaret, bool ctrl, bool shift, bool alt, bool super, bool keyIsBOrI) {
    return markdownBoxHasCaret && ctrl && !shift && !alt && !super && keyIsBOrI;
}

/// A button's hover text with one more line naming its keys ("F5 / Ctrl+R"). `keys` is empty when the row was
/// cleared, and then the text names none.
inline std::string WithKeyLine(std::string tip, const char* label, const std::string& keys) {
    if (!keys.empty()) {
        tip += '\n';
        tip += label;
        tip += keys;
    }
    return tip;
}

/// What tells the two view.refresh_active rows apart in the shortcut editor, which shows the command's
/// summary for both. A plain scan: the shipped rows are the only args this reads.
inline std::string RefreshRowSuffix(const std::string& commandId, const std::string& argsJson) {
    std::string compact;
    for (const char c : argsJson) {
        if (c != ' ') {
            compact += c;
        }
    }
    const bool full = commandId == "view.refresh_active" && compact.find("\"full\":true") != std::string::npos;
    return full ? std::string(" (full download)") : std::string();
}

/// Tells the two shipped rows that open the Views dashboard apart: File > Open Project View (Ctrl+O) says so in its
/// args, the other (Ctrl+Shift+E) is the dashboard itself.
inline std::string OpenProjectViewRowSuffix(const std::string& commandId, const std::string& argsJson) {
    const bool fileMenu =
        commandId == "view.toggle.views_dashboard" && argsJson.find("open_project_view") != std::string::npos;
    return fileMenu ? std::string(" (File menu)") : std::string();
}

/// What follows the command's summary for a row in the shortcut editor, so rows of one command read apart: the
/// table row and the "<combo> is used by <action>" question both use it.
inline std::string KeybindingRowSuffix(const std::string& commandId, const std::string& argsJson) {
    return PaneFocusRowSuffix(commandId, argsJson) + RefreshRowSuffix(commandId, argsJson) +
           OpenProjectViewRowSuffix(commandId, argsJson);
}

} // namespace ui
} // namespace smatchet
