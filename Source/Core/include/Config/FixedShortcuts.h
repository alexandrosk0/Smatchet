#pragma once

/// The keys Smatchet reads directly, which no binding can move (docs/audits/INPUT_UX_AUDIT.md #152, #153). One table
/// for the three places that have to agree: the shortcut editor's clash warning (Ui/FixedShortcutsPure.h), its
/// System shortcuts section, and the "Fixed keys" table of docs/guides/keyboard-shortcuts.md, which a doctest compares
/// with this one. A new `IsKeyPressed` / `IsKeyChordPressed` handler adds its row here and in the guide.
/// Constant data, ImGui-free.

#include <cstddef>

namespace smatchet {
namespace ui {

/// Where a fixed key is read.
enum class FixedScope {
    Anywhere,
    TextField,
    Grid,
    Preferences,
    ViewsDashboard,
    Scripts,
    Annotate,
    NewIssueRow,
    Assistant,
    OfflineQueue,
    CommandPalette,
    Dialog, ///< a modal dialog or popup: app shortcuts are muted while one is up
};

struct FixedShortcut {
    FixedScope Scope;
    const char* Id;     ///< localisation key suffix, unique
    const char* Action; ///< English
    /// What the user reads. Alternatives are separated by " / "; each one that parses as a combo can clash.
    const char* Keys;
    /// The combos to check instead, " / " separated, when `Keys` is not a plain list (a sequence); else null.
    const char* ClashKeys;
};

struct FixedShortcutList {
    const FixedShortcut* Items;
    std::size_t Count;
};

inline const char* FixedScopeName(FixedScope scope) {
    switch (scope) {
    case FixedScope::Anywhere:
        return "Anywhere";
    case FixedScope::TextField:
        return "Text fields";
    case FixedScope::Grid:
        return "Ticket grid";
    case FixedScope::Preferences:
        return "Preferences";
    case FixedScope::ViewsDashboard:
        return "Views dashboard";
    case FixedScope::Scripts:
        return "Scripts & Actions";
    case FixedScope::Annotate:
        return "Annotate";
    case FixedScope::NewIssueRow:
        return "New issue row";
    case FixedScope::Assistant:
        return "Assistant";
    case FixedScope::OfflineQueue:
        return "Offline queue";
    case FixedScope::CommandPalette:
        return "Command palette";
    case FixedScope::Dialog:
        return "Dialogs";
    }
    return "";
}

/// Every fixed key, grouped by scope (rows of one scope are adjacent).
inline FixedShortcutList FixedShortcuts() {
    static const FixedShortcut kRows[] = {
        {FixedScope::Anywhere, "zen_toggle", "Toggle Zen mode", "Ctrl+M, then Z", "Ctrl+M"},
        {FixedScope::Anywhere, "zen_exit", "Exit Zen mode", "Esc Esc", ""},
        {FixedScope::Anywhere, "toast_undo", "Undo the action of the newest notification", "Ctrl+Z", nullptr},
        {FixedScope::Anywhere, "jira_links_paste", "Open the Jira links on the clipboard", "Ctrl+V / Shift+Insert",
         nullptr},
        {FixedScope::Anywhere, "app_exit", "Quit (standalone app)", "Alt+F4", nullptr},

        {FixedScope::TextField, "text_select_all", "Select all", "Ctrl+A", nullptr},
        {FixedScope::TextField, "text_clipboard", "Copy, cut, paste", "Ctrl+C / Ctrl+X / Ctrl+V / Shift+Insert",
         nullptr},
        {FixedScope::TextField, "text_paste_plain", "Paste as plain text", "Ctrl+Shift+V", nullptr},
        {FixedScope::TextField, "text_undo", "Undo, redo", "Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z", nullptr},
        {FixedScope::TextField, "text_word", "Move or delete by word",
         "Ctrl+Left / Ctrl+Right / Ctrl+Backspace / Ctrl+Delete", nullptr},

        {FixedScope::Grid, "grid_move", "Move the active cell (Shift grows the range)", "Up / Down / Left / Right",
         nullptr},
        {FixedScope::Grid, "grid_row_ends", "First or last cell of the row", "Home / End", nullptr},
        {FixedScope::Grid, "grid_ends", "First or last cell of the grid",
         "Ctrl+Home / Ctrl+End / Ctrl+Shift+Home / Ctrl+Shift+End", nullptr},
        {FixedScope::Grid, "grid_page", "Move one page", "PageUp / PageDown", nullptr},
        {FixedScope::Grid, "grid_edge", "Jump to the edge of the column or row (Shift grows the range)",
         "Ctrl+Up / Ctrl+Down / Ctrl+Left / Ctrl+Right",
         "Ctrl+Up / Ctrl+Down / Ctrl+Left / Ctrl+Right / Ctrl+Shift+Up / Ctrl+Shift+Down / Ctrl+Shift+Left / "
         "Ctrl+Shift+Right"},
        {FixedScope::Grid, "grid_edit", "Edit the active cell", "F2 / Enter", nullptr},
        {FixedScope::Grid, "grid_select_all", "Select every row", "Ctrl+A", nullptr},
        {FixedScope::Grid, "grid_select_row", "Select the active cell's row", "Shift+Space", nullptr},
        {FixedScope::Grid, "grid_select_column", "Select the active cell's column", "Ctrl+Space", nullptr},
        {FixedScope::Grid, "grid_copy", "Copy the selection", "Ctrl+C", nullptr},
        {FixedScope::Grid, "grid_cut", "Cut the selection", "Ctrl+X", nullptr},
        {FixedScope::Grid, "grid_paste", "Paste", "Ctrl+V", nullptr},
        {FixedScope::Grid, "grid_fill_down", "Fill down", "Ctrl+D", nullptr},
        {FixedScope::Grid, "grid_clear", "Clear the selected cells", "Delete", nullptr},
        {FixedScope::Grid, "grid_undo", "Undo a grid edit", "Ctrl+Z", nullptr},
        {FixedScope::Grid, "grid_redo", "Redo a grid edit", "Ctrl+Y / Ctrl+Shift+Z", nullptr},
        {FixedScope::Grid, "grid_clear_selection", "Clear the selection", "Esc", nullptr},

        {FixedScope::Preferences, "prefs_save", "Save & Sync", "Ctrl+S", nullptr},

        {FixedScope::ViewsDashboard, "views_search", "Pick a view in the search box and open it", "Up / Down / Enter",
         nullptr},

        {FixedScope::Scripts, "scripts_run", "Run the open script", "Ctrl+Enter / F5", nullptr},
        {FixedScope::Scripts, "scripts_suggest", "Open the suggestion list", "Ctrl+Space", nullptr},

        {FixedScope::Annotate, "annotate_process", "Process the callstack", "Ctrl+Enter", nullptr},

        {FixedScope::NewIssueRow, "new_issue_create", "Create the issue", "Ctrl+Enter", nullptr},
        {FixedScope::NewIssueRow, "new_issue_preview", "Show or hide the description preview", "Ctrl+P", nullptr},

        {FixedScope::Assistant, "assistant_send", "Send the message", "Enter", nullptr},
        {FixedScope::Assistant, "assistant_newline", "New line", "Ctrl+Enter", nullptr},
        {FixedScope::Assistant, "assistant_stop", "Stop the reply, else leave the box", "Esc", nullptr},

        {FixedScope::OfflineQueue, "queue_resolve", "Open the merge-conflict resolver", "Enter", nullptr},

        {FixedScope::CommandPalette, "palette_nav", "Move through the list",
         "Up / Down / PageUp / PageDown / Ctrl+Home / Ctrl+End", nullptr},
        {FixedScope::CommandPalette, "palette_run", "Run (Shift+Enter for a destructive command), close",
         "Enter / Shift+Enter / Esc", nullptr},

        {FixedScope::Dialog, "dialog_submit", "Submit the form", "Ctrl+Enter", nullptr},
        {FixedScope::Dialog, "dialog_cancel", "Cancel or close", "Esc", nullptr},
        {FixedScope::Dialog, "dialog_preview", "Long-text editor and Quick Create: preview", "Ctrl+P", nullptr},
        {FixedScope::Dialog, "dialog_mine_theirs", "Merge-conflict resolver: Use Mine, Use Theirs", "Alt+M / Alt+T",
         nullptr},
        {FixedScope::Dialog, "dialog_date", "Date picker: previous or next month, first or last day, today",
         "PageUp / PageDown / Home / End / T", nullptr},
    };
    return {kRows, sizeof(kRows) / sizeof(kRows[0])};
}

} // namespace ui
} // namespace smatchet
