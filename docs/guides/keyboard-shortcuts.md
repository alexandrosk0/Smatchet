# Keyboard shortcuts

Smatchet has two kinds of keys. A **command shortcut** maps a key combo to a *command* (the same command id the
palette, CLI, MCP and Lua all dispatch), and you can rebind it: rebinding changes only the keystroke, never what the
command does. A **fixed key** belongs to one window or widget and cannot be moved. This page lists both.

Press **F1** or **?**, or pick **Help → Keyboard Shortcuts...**, to open the list in Preferences with the caret in
its filter box.

## Rebind from Preferences

**Preferences → Keyboard Shortcuts** is the full editor.

- A searchable table lists every rebindable command. Type in the filter box to
  narrow by action name or current combo.
- Each combo on a row is a **chip**. Click a chip to **capture** a replacement:
  press the keys you want (e.g. `Ctrl+Shift+G`), or press **Esc** to cancel. The
  capture widget shows the live combo as you hold modifiers.
- **On** toggles a binding off without forgetting its combos — an off binding
  never fires but keeps its assignments for when you turn it back on.
- **Clear** removes **every** combo on the row, leaving the command unbound (an
  **Undo** toast puts them back).
- **Reset** appears on a row that differs from its shipped default and restores
  just that row.
- **Reset all to defaults** restores the shipped default set (table below).
- **System shortcuts**, under the list, shows the fixed keys, grouped by the window that reads them.

### Several combos for one command

A command can carry any number of **alternative** combos — press any one of them
and the command runs. Zoom In ships this way, because "Ctrl and +" is a different
physical keystroke from `Ctrl+=` on most layouts and the numeric keypad `+` is a
third.

- **+ Add** on a row captures another combo and appends it.
- The **x** beside a chip drops just that combo; the others stay (an **Undo**
  toast puts it back).
- **Clear** (in the row's right-hand column) drops all of them at once.

Menus and the command palette show only the **first** combo — their shortcut
columns are too narrow for a list. Hover a toolbar button to see the full set.

Changes save automatically (no Apply button) via the same off-thread config
write the rest of Preferences uses.

## Quick-bind from where you use a command

You don't have to open Preferences. **Right-click → Set shortcut…** is available
on:

- **Toolbar buttons** that run a command.
- **Command-palette rows** (`Ctrl+Shift+P`, then right-click any entry).

The quick-bind popup captures one combo for that command, warns if the combo is
already taken, and offers **Set** / **Clear** / **Cancel**. **Set** makes the
captured combo the command's *only* combo — if the command already has several,
the popup lists them first so you know what you are replacing. Use the Preferences
editor to add a combo without dropping the others.

## Conflicts ask before they are written

A combo captured in the editor that another action already uses is not written
yet: the row asks *"<combo> is used by <other action>."* with **Replace** (move
the combo here, off the other action), **Keep both** (both actions keep it and
both fire) and **Cancel**. A combo kept on two actions stays flagged inline with
*"conflicts with <other action>"*. The quick-bind popup shows *"Already bound
to: <other action>"* with **Replace**, and **Set** keeps both.

A combo that a **fixed key** also uses is flagged the same way, naming the fixed action and where it acts. Both can
then answer the key, depending on what has the keyboard. The default bindings that share a key on purpose (`Ctrl+S`,
`F5`, `Delete`, `Ctrl+Enter`) are not flagged.

Several combos per command are supported — a command can carry any number of
alternative combos, and all of them fire it. Multi-key **chords** (press-then-press
sequences like `Ctrl+M` then `Z`) are still not user-rebindable.

## Writing a combo by hand

The editor is the normal route, but `smatchet_config.json` is readable and the
grammar is worth knowing:

- Modifiers: `Ctrl` (or `Control`), `Shift`, `Alt`, `Super` (or `Win` / `Cmd`),
  joined to the key with `+` — `Ctrl+Shift+F`.
- Main keys: `A`–`Z`, `0`–`9`, `F1`–`F12`, the punctuation keys
  `= - , . / ; ' \` [ ] \`, and the named keys `Space`, `Enter`/`Return`, `Tab`,
  `Backspace`, `Delete`/`Del`, `Escape`/`Esc`, `Insert`/`Ins`, `Home`, `End`,
  `PageUp`/`PgUp`, `PageDown`/`PgDn`, `Up`, `Down`, `Left`, `Right`.
- **The `+` key itself**: write it last — `Ctrl++` — or spell it `Ctrl+Plus`.
  Both mean the same keystroke as `Ctrl+Shift+=`, because on a US/ANSI layout the
  `+` character *is* `Shift` and `=`. Smatchet stores the canonical
  `Ctrl+Shift+=` form, so that is what you will see written back. `_` / `Underscore`
  works the same way for `Shift+-`. A `+` anywhere other than the end is still the
  separator, so `Ctrl++B` means `Ctrl+B`.
- **Numeric keypad** keys are punctuation-free tokens (a `Num+` token would split
  on the `+`): `Num0`–`Num9`, `NumAdd`, `NumSubtract`, `NumMultiply`, `NumDivide`,
  `NumDecimal`, `NumEnter`, `NumEqual`. These are layout-independent, which is why
  the zoom defaults include them alongside the main-row combos. With NumLock off,
  some keyboards report `Num0`–`Num9` as navigation keys instead; the `NumAdd` /
  `NumSubtract` keys are unaffected.
- **Mouse wheel**: `MouseWheelUp` / `MouseWheelDown` (aliases `WheelUp` /
  `WheelDown`). These match the current frame's wheel delta sign (not a key
  press). The zoom defaults bind `Ctrl+MouseWheelUp` / `Ctrl+MouseWheelDown`.
  Bare wheel stays unbound so ordinary scrolling is unchanged; capture requires
  Ctrl, Alt, or Win like any other non-F-key combo.

An unparseable combo is skipped with a warning in the log — the rest of your
bindings still load.

## Where a bound combo shows up

Once a command has a binding, its combo surfaces automatically at every place
that command appears:

- **Menu items** show the combo on the right (View, Windows, Tools, Help menus, etc.).
- **Toolbar buttons** show it in their hover tooltip.
- **Command-palette rows** show it on the right of the row.

These read live from your bindings, so a rebind is reflected everywhere the next
frame — no restart.

## Fixed keys

These keys are not rebindable. The editor's **System shortcuts** section shows the same list, and binding a command
to one of them is flagged. A key listed under a window acts only while that window has the keyboard. An `Esc` that
closes a popup or the command palette, or leaves a text field, does not count towards `Esc Esc`.

| Where | Keys | Action |
|---|---|---|
| Anywhere | `Ctrl+M, then Z` | Toggle Zen mode |
| Anywhere | `Esc Esc` | Exit Zen mode |
| Anywhere | `Ctrl+Z` | Undo the action of the newest notification |
| Anywhere | `Ctrl+V` / `Shift+Insert` | Open the issue links on the clipboard |
| Anywhere | `Esc` | Close a small tool window (Annotate, user profile) |
| Anywhere | `Alt+F4` | Quit (standalone app) |
| Text fields | `Ctrl+A` | Select all |
| Text fields | `Ctrl+C` / `Ctrl+X` / `Ctrl+V` / `Shift+Insert` | Copy, cut, paste |
| Text fields | `Ctrl+Shift+V` | Paste as plain text |
| Text fields | `Ctrl+Z` / `Ctrl+Y` / `Ctrl+Shift+Z` | Undo, redo |
| Text fields | `Ctrl+Left` / `Ctrl+Right` / `Ctrl+Backspace` / `Ctrl+Delete` | Move or delete by word |
| Text fields | `Ctrl+B` / `Ctrl+I` | Description and comment boxes: bold, italic |
| Ticket grid | `Up` / `Down` / `Left` / `Right` | Move the active cell (Shift grows the range) |
| Ticket grid | `Home` / `End` | First or last cell of the row |
| Ticket grid | `Ctrl+Home` / `Ctrl+End` / `Ctrl+Shift+Home` / `Ctrl+Shift+End` | First or last cell of the grid |
| Ticket grid | `PageUp` / `PageDown` | Move one page |
| Ticket grid | `Ctrl+Up` / `Ctrl+Down` / `Ctrl+Left` / `Ctrl+Right` | Jump to the edge of the column or row (Shift grows the range) |
| Ticket grid | `F2` / `Enter` | Edit the active cell |
| Ticket grid | `Ctrl+A` | Select every row |
| Ticket grid | `Shift+Space` | Select the active cell's row |
| Ticket grid | `Ctrl+Space` | Select the active cell's column |
| Ticket grid | `Ctrl+C` | Copy the selection |
| Ticket grid | `Ctrl+X` | Cut the selection |
| Ticket grid | `Ctrl+V` | Paste |
| Ticket grid | `Ctrl+D` | Fill down |
| Ticket grid | `Delete` | Clear the selected cells |
| Ticket grid | `Ctrl+Z` | Undo a grid edit |
| Ticket grid | `Ctrl+Y` / `Ctrl+Shift+Z` | Redo a grid edit |
| Ticket grid | `Esc` | Clear the selection |
| Ticket grid | `Enter` / `Shift+Enter` / `Tab` / `Shift+Tab` / `Esc` | While editing a text cell: save and move, or drop the change |
| Ticket grid | `Enter` / `Space` / `Delete` | Filter chip: open its list, remove it |
| Preferences | `Ctrl+S` | Save & Sync |
| Preferences | `Enter` | Test the connection, or go to the first search result |
| Preferences | `Esc` | Clear the settings search |
| Views dashboard | `Up` / `Down` / `Enter` | Pick a view in the search box and open it |
| Scripts & Actions | `Ctrl+Enter` / `F5` | Run the open script |
| Scripts & Actions | `Ctrl+Space` | Open the suggestion list |
| Annotate | `Ctrl+Enter` | Process the callstack |
| New issue row | `Ctrl+Enter` | Create the issue |
| New issue row | `Ctrl+P` | Show or hide the description preview |
| New issue row | `Ctrl+V` / `Shift+Insert` | Attach the copied files or image |
| New issue row | `Esc` | Leave the field, or close the row |
| Assistant | `Enter` | Send the message |
| Assistant | `Ctrl+Enter` | New line |
| Assistant | `Up` / `Down` | Earlier or later message, in the empty box |
| Assistant | `Esc` | Stop the reply, else leave the box |
| Offline queue | `Enter` | Open the merge-conflict resolver |
| Offline queue | `Ctrl+C` | Copy the selected rows |
| Command palette | `Up` / `Down` / `PageUp` / `PageDown` / `Ctrl+Home` / `Ctrl+End` | Move through the list |
| Command palette | `Enter` / `Shift+Enter` / `Esc` | Run (Shift+Enter for a destructive command), close |
| Open lists | `Up` / `Down` / `Tab` / `Enter` / `Esc` | Suggestion list: move, accept, close |
| Open lists | `Up` / `Down` / `PageUp` / `PageDown` / `Space` / `Enter` / `Esc` | Column filter list: move, tick, apply, close |
| Date picker | `PageUp` / `PageDown` / `Home` / `End` / `T` | Previous or next month (Shift: year), first or last day, today |
| Dialogs | `Ctrl+Enter` | Submit the form |
| Dialogs | `Esc` | Cancel or close |
| Dialogs | `Ctrl+P` | Long-text editor and Quick Create: preview |
| Dialogs | `Ctrl+V` / `Shift+Insert` | Comments: attach the copied files or image |
| Dialogs | `Alt+M` / `Alt+T` | Merge-conflict resolver: Use Mine, Use Theirs |

### How some of them behave

In the command palette, `Up` and `Down` wrap from the last row to the first and back,
`PageUp` / `PageDown` move by a screenful of rows, and `Ctrl+Home` / `Ctrl+End` jump to
the first and last row; plain `Home` / `End` stay with the search box. The caret stays in
the search box throughout. `Enter` runs the highlighted command; a destructive one needs
`Shift+Enter` (a plain `Enter` says so). `Esc`, or a click outside the palette, closes it.
A command that needs arguments replaces the search box with a short form: a value from a
fixed set is picked from a list, `Enter` runs it once every required value is filled in,
and `Esc` goes back to the command list (with a list open, `Esc` closes the list first).

Diagnostics and test commands (`debug.*`, `scenario.*`, `perf.snapshot` and the like) are not
listed in the palette until you type the start of their id with its dot, such as `debug.`.

The command box in the menu bar is a launcher: a click on it (or `Ctrl+Shift+P`) opens the
palette, and the typing goes into the palette's own search box. The bar has no text field
of its own, so the query is only ever in one place.

**Switch to View...** (`view.switcher`; in the palette, and under **Windows**) opens the
palette on your saved views, listed and matched by name. `Enter` switches to the highlighted
one through `view.activate`, the command the CLI, MCP and Lua switch with by id. With edits
in the Views editor that you have not applied, it asks "Discard changes?" first, as a click
in the views sidebar does. It ships with no default key; bind one in Preferences.
`Ctrl+PageDown` / `Ctrl+PageUp` (`view.next` / `view.previous`) step through the views in
the same order, and the grid header's view picker has a search row of its own.

In the **Views** sidebar's search box, `Up` and `Down` pick a view (wrapping at the ends;
the caret stays in the box) and `Enter` opens it. With no view picked, `Enter` opens the
first view the search lists, and with nothing typed it does nothing. Typing drops the pick.

The **Preferences** window has fixed keys of its own, active only while it has
keyboard focus:

| Shortcut | Action |
|---|---|
| `Ctrl+S` | Save & Sync, and save any unsaved Assistant settings |
| `Enter` in a tracker connection field | Test connection |
| `Enter` in the settings search box | Put the caret on the first matching setting |
| `Esc` in the settings search box | Clear the search and leave the box |

The settings search is also a rebindable command, `preferences.search.focus`
(`Ctrl+Shift+,` by default): it opens Preferences, or raises it, with the caret in the
search box, and the box's placeholder names the key. Closing Preferences clears the search.

Opening Preferences puts the keyboard in the first blank connection field while the
tracker is still being set up, and in the settings search box afterwards.

The dialogs and panels you type into share fixed keys, active while they have keyboard
focus:

| Dialog | Shortcut | Action |
|---|---|---|
| Log work | `Enter` in **Time spent** | Save |
| Log work | `Ctrl+Enter` in any field | Save |
| Log work | `Esc` | Cancel. With the caret in a field and text typed, the first `Esc` only leaves the field. What you typed is kept and comes back when you open Log work on that issue again (**Clear** drops it) |
| Comments | `Ctrl+Enter` in the comment box | Post the comment |
| Comments | `Ctrl+V` / `Shift+Insert` in the comment box | With copied files or an image (and no text) on the clipboard, attach them to the comment |
| Comments | `Esc` | Leave the comment box, keeping the text; then close (asks before discarding a comment). In an empty box, close at once. A comment you did not discard is kept for that issue and comes back when you open Comments on it again |
| Long-text editor | `Ctrl+Enter` | Save |
| Long-text editor | `Esc` | Cancel, also with the caret in the text (asks before discarding unsaved changes). Unsaved changes are kept per issue and field, and come back when the editor opens on it again (**Use saved text** drops them) |
| Long-text editor | `Ctrl+P` | Cycle Edit / Split / Preview |
| New Issue row / Quick Create description | `Ctrl+P` | Show the rendered preview in place of the box, and back (caret and text kept) |
| New Issue row / Quick Create description | `@` and a name (Jira, GitHub, Linear) | List people to mention. `Up` / `Down` move, `Enter` or `Tab` insert the highlighted person, `Esc` closes the list only. With nobody listed, `Enter` types a new line; `Ctrl+Enter` always submits |
| Assistant | `Enter` while a reply is coming in | The message waits above the box and is sent when the reply has ended. One message can wait; **Cancel** next to it puts it back in the box |
| Assistant | `Up` / `Down` in the message box | In the empty box, bring back an earlier message of this conversation, and later ones again. Once you change the text they move the caret, as in any text |
| Assistant | `/clear` or `/model` in the message box | Clear the conversation (its notification has **Undo**), or pick the model. `Up` / `Down` move in the list, `Enter` or `Tab` pick, `Esc` closes it |
| Assistant | `Esc` while a dictated message is about to be sent | Do not send it. The text stays in the box. The wait stands still while another program is in front |
| Assistant | `Esc` while a reply is coming in | Stop the reply. The message box keeps the caret and what you typed, and a waiting message goes back into it |
| Assistant | `Esc` in the message box | Leave the box, keeping the text, and go back to where you were |
| Offline queue | `Enter` on a **Conflict** (or **Held**) row | Open the merge-conflict resolver |
| Merge-conflict resolver | `Enter` in the value field | Save the value |
| Merge-conflict resolver | `Ctrl+Enter` | Save (a text conflict: only once every `<<<<<<<` marker is gone) |
| Merge-conflict resolver | `Esc` | Leave the field, keeping the text. With nothing typed, close. `Esc` never discards a typed resolution: use **Cancel** |
| Merge-conflict resolver | `Alt+M` / `Alt+T` | **Use Mine** / **Use Theirs** |
| New issue row | `Enter` in **Summary**, or `Ctrl+Enter` in any field | Create the issue (needs a project; without one the row says so) |
| New issue row | `Esc` in a field | With nothing typed or attached, close the row; otherwise leave the field and ask before discarding. A field marked missing loses its mark as soon as it holds a value |
| Quick Create | `Enter` in **Summary**, or `Ctrl+Enter` | Create the issue. With no summary or no project, the popup says which is missing (so does the disabled **Create** button on hover). With **Create another** ticked, here and in the new issue row, the form stays open for the next issue, with the caret in **Summary** |
| Quick Create | `Esc` | Close at once when nothing is typed; otherwise ask before discarding |
| Report a bug | `Ctrl+Enter` | Submit |
| Views dashboard | `Up` / `Down`, then `Enter` in the views search box | `Up` / `Down` pick a view; `Enter` opens it, or with none picked the first view listed (the best match); with nothing typed and none picked, nothing happens. The tooltip over the box and the grid header's view selector name the `view.next` / `view.previous` keys |
| Annotate | `Ctrl+Enter` in the callstack box | Process |
| Scripts & Actions | `Ctrl+Enter` or `F5` | Run the open script (the row's **Run** / **Run on selected** button) |
| Scripts & Actions editor | Type two or more letters of a name, or `Ctrl+Space` | Open the suggestion list under the caret. It matches letters in order (`tstr` finds `tostring`) and lists names that contain what you typed first. While it is open: `Up` / `Down` move (and wrap), `Tab` inserts the highlighted name, `Enter` inserts it only after you moved with `Up` / `Down` (otherwise it starts a new line), `Esc` closes it until the next word. `Shift`+arrows, `Shift+Tab` and `Ctrl`+key chords stay the editor's own |
| Dictation overlay | `Esc` while recording | Cancel: the clip is dropped, nothing is transcribed or typed |
| Customize Toolbar | `Ctrl+Enter` | Save |
| Customize Toolbar | `Esc` | Cancel, when nothing is changed. With an edit made (a field, a move or a removal), the first `Esc` only leaves the field; with no field to leave, `Esc` (like **Cancel**) asks "Discard changes?", where `Esc` keeps the edits |
| Save view as new | `Enter` in the name, or `Ctrl+Enter` | Save |
| Save view as new | `Esc` | Cancel. With a name of your own typed and the caret in it, the first `Esc` only leaves the field |

Files attached to a comment or to the new-issue row show as chips. `Tab` and `Shift+Tab` reach a
chip's **x**; `Enter` or `Space` removes the file. In the new-issue row the same two keys press any
button you have moved to with `Tab`, such as **Create**. An arrow key goes back to the grid's
cells, where `Enter` edits the active cell again.

A submit button names its key at its right edge (**Post Comment** `Ctrl+Enter`, **Save**
`Ctrl+Enter`), the way a menu item names its shortcut, and a composer's placeholder sits
inside the empty box.

Typed text that has not been sent is saved as you type, off the UI thread, in
`smatchet_drafts.json` beside your settings (comments, long-text edits, Log work, the
Assistant message box and a typed merge resolution), so a restart or a crash does not
lose it. Sending, saving or choosing **Discard** erases it.

With several Smatchet windows open, each keeps its own unsent issue from the Create issue window. When a
window has closed with one, another window that has none shows it in its empty Create issue window.

Some actions can be taken back from their notification for a few seconds: clearing
the Assistant conversation, deleting a view, discarding queued changes in the
offline queue, resetting the window layout (**Reset Layout**, or moving the panel or the
primary side bar), or removing a shortcut's combos in Preferences (Clear, or a combo's "x"). The notification has an **Undo**
button, and `Ctrl+Z` does the same while no text field has the caret, no dialog, menu
or dropdown is open, no shortcut capture is listening (there `Ctrl+Z` is the combo being bound) and no grid pane has the keyboard
(a focused grid's `Ctrl+Z` undoes its own edits). Dismissing the notification, or letting it go, makes the action final. The Assistant's Clear is
unavailable while a reply is coming in.

Dragging a side bar or the bottom panel into the edge of the window shows "release to hide";
`Esc` while dragging cancels the hide.

A duration field lists its suggestions under it and narrows them as you type; the caret stays in
the field. `Down` / `Up` move in the list, `Enter` takes the highlighted row, and `Esc` closes the
list first (in a grid cell you have just opened and not typed in, it cancels the edit). Log work
also shows the durations and descriptions you used last as buttons; a description goes under what
you have typed.

Log work opens with the caret in **Time spent**, Comments opened from a cell with the
caret in the comment box, and the long-text editor with the caret in the text (when it
opens in Preview, the caret goes there once the editor pane is shown).
Asking for the Assistant (`Ctrl+Shift+A`, **Windows → Assistant**, or revealing its side bar)
puts the caret in the message box. A panel that was already open when the app started
leaves the keyboard where it is.

### Dialogs

Every confirm dialog (Discard changes, Delete local database, Reset keyboard
shortcuts, the discard questions of the long-text editor, Comments, Quick Create and
the New issue row, Unsaved changes in Preferences or the Lua console, and the
custom-endpoint and outbound-context consent prompts) uses the same keys:

| Shortcut | Action |
|---|---|
| `Enter` | Run the button that has the keyboard. `Ctrl+Enter` does not: it is the save key of the form under the confirm |
| `Esc` | Cancel: the same as the last button (**Cancel**, or **Keep editing** when the action would drop what you typed) |
| `Tab` / arrows | Move between the buttons |

When a confirm opens, the keyboard is on its safe button if the action deletes or
replaces something, or if it is a consent prompt. Otherwise it is on the action
(**Save & switch**, **Save & Sync**, **Save**). So pressing `Enter` straight away never
deletes anything. A destructive action button is red. The confirm of a bulk edit follows the same
rule: it opens on **Cancel** when it empties cells, and on **Apply** when it only sets values, which
`Enter` then writes.

The buttons name their keys in dim text: `Esc` on the last button, and `Enter` on the action when
`Enter` runs it. A red action never shows `Enter`.

The **Pick Icon** dialog opens with the caret in its search box. `Up` / `Down` highlight an icon in
the grid, and `Left` / `Right` move the highlight once one is up (or while nothing is typed). `Enter`
picks the highlighted icon, or the only match, and `Esc` closes it.

**About**, **Update Available**, the Annotate assignee and user profile windows, the
bulk-import project picker and the date-time picker close on `Esc`. About and the Annotate
windows open with the keyboard on **Close**. **Update Available** opens on **Later**: it can
appear while you type, so pressing `Enter` straight away installs nothing and skips nothing.
**Customize Toolbar** opens with the keyboard on its button list. **Add command** opens the
command list with the caret in its filter (type, `Up` / `Down`, `Enter`; `Esc` closes only the
list), and **Add Lua** puts the caret in the new button's first field. **Pick a command...**
opens the same list for a button that already exists, and **Add shortcut for a command...**
in Preferences works the same way.

When the last open dialog, or the command palette, closes, the caret goes back to the text
field that had it before, with the text and the cursor as you left them. That includes a
dialog that opened by itself while you were typing. Running a command from the palette, or
clicking into another field while it is open, leaves the keyboard where it is.

While any modal dialog is open, the shortcuts in **Default bindings** below do nothing, except the
zoom shortcuts, **Full Screen** and the list and divider keys below (`Alt+Up`, `Alt+Down`, `Delete`,
`Shift+Alt+arrows`), which act only on the list or divider that has the keyboard. A shortcut that ran behind a
confirm could change or remove what the confirm is asking about.

## Dialog key rules

The dialogs and composers follow one set of keys, so a key means the same thing in every
window. Where a dialog's row in the tables above differs, the row describes what it does today.

| Where | Enter | Ctrl+Enter | Esc | Tab |
|---|---|---|---|---|
| Single-line field | Commit | Same as Enter | Revert to the previous value | Commit, move to the next control |
| Multiline composer (comment, worklog description, callstack) | New line | Submit | Leave the field; a second `Esc` closes, and typed text is kept or asked about | Next control, never a tab character |
| Chat composer (Assistant) | Send | New line | Stop the reply in flight, else leave the field | Next control |
| Picker or filter popup | Pick the highlighted row; nothing on an empty list | — | Close, change nothing | Accept the highlighted row |
| Form dialog | Field-level commit | Save | Cancel, asking first when something is typed | Next field |
| Confirm dialog | Activate the focused button | — | Cancel | Move between buttons |
| Search box | Go to the first result | — | Clear the search and leave the box | Next control |

- A button that has a key names it, dim, at its right edge.
- A key that belongs to a window (the tables above) acts only while that window has keyboard
  focus, so it cannot fire a dialog hidden behind another one.
- A global shortcut (the table below) fires from anywhere, unless a text field has the caret
  and the combo is one typing can produce. While a modal dialog is open they do nothing, except
  the zoom shortcuts, **Full Screen** and the list and divider keys (see **Dialogs** above).

## App-wide action keys

The keys a browser or a spreadsheet trains you on. Each one is a command with a default binding, so it
shows in the menus, the palette and the editor, and you can rebind or clear it.

| Keys | Does | Acts when |
|---|---|---|
| `F5`, `Ctrl+R` | Refresh the view: re-run its query and download the tickets that changed | Anywhere, also while you type. Not `F5` alone while **Scripts & Actions** has the keyboard: it is that window's **Run** key. `Ctrl+R` refreshes there too |
| `Ctrl+Shift+R`, `Ctrl+F5` | Refresh the view and download every ticket again (the **Refresh** button's `Shift`+click) | Anywhere |
| `Ctrl+N` | New issue: the **+ New Issue** draft row in the focused grid pane | Anywhere. In read-only mode it says so and does nothing |
| `Ctrl+S` | Save the view's unsaved query change (the strip's **Save** button) | A grid pane has the keyboard and the "Query changed but not saved" strip shows |
| `Ctrl+Shift+S` | Open **Save view as new** for that change (the strip's **Save as new...** button) | Same |
| `Ctrl+Enter` | **Apply & Sync** in the Views dashboard | The Views dashboard has the keyboard |
| `Alt+N` | Create a new view in the Views dashboard | The Views dashboard has the keyboard and no text field has the caret |
| `Ctrl+K`, `Ctrl+Shift+P` | Open the command palette | Anywhere |
| `Ctrl+Shift+V` | Paste as plain text (the same as `Ctrl+V`: every Smatchet field is plain text) | In a text field. It is no longer a shortcut for **Open View...** |

None of them runs while a dialog is open. `Ctrl+S` does nothing in Preferences, whose own `Ctrl+S` keeps
saving there, and nothing in the Views dashboard, which saves with its own **Save** and **Apply & Sync**.
The same commands run from the menus (**File → New Issue / Save View / Save View as New...**, **View →
Refresh View / Refresh View (Full Download)**), the palette, the CLI, MCP and Lua (`issue.new_draft`,
`view.save_active`, `view.save_as_new`, `view.refresh_active` with `full`, `view.dashboard.new_view`,
`view.dashboard.apply`). The save and dashboard commands refuse, with a message, when there is nothing for
them to act on. Not bound on purpose: a bare `c` for a new issue (in the grid a typed letter starts editing
the cell) and `Ctrl+L` for the search box (`Ctrl+F` already does that).

## Default bindings

| Action | Default | Command id |
|---|---|---|
| Primary Side Bar | `Ctrl+B` | `view.sidebar.primary` |
| Secondary Side Bar | `Ctrl+Alt+B` | `view.sidebar.secondary` |
| Panel (bottom) | `Ctrl+J` | `view.panel.bottom` |
| Open Project View | `Ctrl+O` | `view.toggle.views_dashboard` with `via` |
| Views Dashboard | `Ctrl+Shift+E` | `view.toggle.views_dashboard` |
| Log | `Ctrl+Shift+U` | `view.toggle.log` |
| Backend audit | `Ctrl+Shift+M` | `view.toggle.backend_audit` |
| Annotate | `Ctrl+Shift+N` | `view.toggle.source_annotate` |
| Notifications | `Ctrl+Shift+Y` | `view.toggle.notifications` |
| Clear the grid selection | `Ctrl+Shift+G` | `grid.clear_selection` |
| Assistant | `Ctrl+Shift+A` | `view.assistant` |
| Performance | `Ctrl+Shift+F` | `view.toggle.performance` |
| Plan docs | `Ctrl+Shift+D` | `view.toggle.plan_doc_viewer` |
| Bulk Import | `Ctrl+Shift+I` | `view.toggle.bulk_import` |
| Bulk Export | `Ctrl+Shift+X` | `view.toggle.bulk_export` |
| MCP Server | `Ctrl+Shift+K` | `view.toggle.mcp_server` |
| Scripts & Actions | `Ctrl+Shift+L` | `view.toggle.scripts` |
| Preferences | `Ctrl+,` | `view.toggle.preferences` |
| Dock-debug overlay | `Ctrl+Alt+D` | `app.dock_debug.toggle` |
| Full Screen | `F11` | `app.fullscreen.toggle` |
| Command Palette | `Ctrl+Shift+P`, `Ctrl+K` | `ui.command_palette` |
| Keyboard shortcuts (this list) | `F1`, `Shift+/` (the `?` key on a US layout) | `app.shortcuts.open` |
| Report a bug | `Ctrl+Shift+B` | `app.bug_report.open` |
| Zoom In | `Ctrl+=`, `Ctrl+Shift+=` (i.e. `Ctrl++`), `Ctrl+NumAdd`, `Ctrl+MouseWheelUp` | `ui.zoom.in` |
| Zoom Out | `Ctrl+-`, `Ctrl+NumSubtract`, `Ctrl+MouseWheelDown` | `ui.zoom.out` |
| Reset Zoom | `Ctrl+0`, `Ctrl+Num0` | `ui.zoom.reset` |
| Move the selected row up (focused list) | `Alt+Up` | `ui.list.move_up` |
| Move the selected row down (focused list) | `Alt+Down` | `ui.list.move_down` |
| Remove the selected row (focused list) | `Delete` | `ui.list.remove` |
| Move the focused splitter down / right | `Shift+Alt+Down`, `Shift+Alt+Right` | `ui.splitter.grow` |
| Move the focused splitter up / left | `Shift+Alt+Up`, `Shift+Alt+Left` | `ui.splitter.shrink` |
| Make the focused table column wider | `Shift+Alt+=` | `ui.table.column_grow` |
| Make the focused table column narrower | `Shift+Alt+-` | `ui.table.column_shrink` |
| Make the focused panel bigger | `Ctrl+Alt+PageUp` | `view.panel.grow` |
| Make the focused panel smaller | `Ctrl+Alt+PageDown` | `view.panel.shrink` |
| Quick-create issue | `Ctrl+Shift+T` | `issue.quick_create.open` |
| Search settings | `Ctrl+Shift+,` | `preferences.search.focus` |
| Next view | `Ctrl+PageDown` | `view.next` |
| Previous view | `Ctrl+PageUp` | `view.previous` |
| Close the tab (focused grid pane) | `Ctrl+W`, `Ctrl+F4` | `pane.close` |
| New tab | `Ctrl+T` | `pane.new` |
| Next tab | `Ctrl+Tab` | `pane.next` |
| Previous tab | `Ctrl+Shift+Tab` | `pane.prev` |
| Go to tab 1 to 8 (in `pane.list` order: the order the tabs were opened, not where you dragged them) | `Ctrl+1` … `Ctrl+8` | `pane.focus` with `index` |
| Go to the last tab | `Ctrl+9` | `pane.focus` with `last` |
| Search issues (focused grid pane) | `Ctrl+F`, `/` | `grid.search.focus` |
| Move the grid column left | `Alt+Left` | `grid.column.move_left` |
| Move the grid column right | `Alt+Right` | `grid.column.move_right` |
| Make the grid column narrower | `Alt+-` | `grid.column.narrow` |
| Make the grid column wider | `Alt+=` | `grid.column.widen` |
| Edit sort rules (focused grid pane) | `Shift+Alt+S` | `grid.sort.edit` |
| Refresh the view | `F5`, `Ctrl+R` | `view.refresh_active` |
| Refresh the view, download everything | `Ctrl+Shift+R`, `Ctrl+F5` | `view.refresh_active` with `full` |
| New issue | `Ctrl+N` | `issue.new_draft` |
| Save the view's unsaved query | `Ctrl+S` | `view.save_active` |
| Save the unsaved query as a new view | `Ctrl+Shift+S` | `view.save_as_new` |
| New view (Views dashboard) | `Alt+N` | `view.dashboard.new_view` |
| Apply & Sync (Views dashboard) | `Ctrl+Enter` | `view.dashboard.apply` |

`/` and `?` on their own do nothing while you are typing in a field, so they never take a
typed character; `Ctrl+F` and `F1` work from anywhere.

While the search box has the caret it can show a list under it. An empty box lists
the recent queries applied from a search box on that tracker. On a Jira pane, text
that reads as a query lists field names, operators and values, as the Views editor's
query field does. Plain title words get no list, unless the text is one word that
starts a field name: `sta` offers `status`, and Enter still searches titles for it.
No row is highlighted until you press a key:

| Keys | Action |
|---|---|
| `Down` / `Up` | Highlight the next / previous row |
| `Enter` | With a row highlighted, take it (a recent query is applied at once); with none, run the box as typed (filter titles, open a key, or apply a query) |
| `Tab` | Take the highlighted row; with none, move on |
| Click | Take the row clicked, as `Enter` does on a highlighted one |
| `Esc` | Close the list and keep the text; with no list showing, clear the search and leave the box. A query this box applied and you have not saved goes too: the view runs its saved query again. **Clear** does the same |

The Views editor's query field lists the same recent queries while it is empty; picking
one fills the field without saving the view. In that field:

| Keys | Action |
|---|---|
| `Enter` | With a row highlighted, take it; with none, run the query as an unsaved edit, which the Save / Discard strip keeps or drops |
| `Ctrl+Enter` | Save the view and sync (**Apply & Sync**). A changed query that cannot be sent is not saved |

### Filter chips

Under a Jira, GitHub or Linear pane's toolbar, each condition of the pane's view
query (status, assignee, labels and a few more fields) is a chip. Changing a chip
changes the view's query as an unsaved edit, which the Save / Discard strip keeps or
drops, like a query typed in the search box. **+ Filter** adds a condition. It has no
default key; bind `grid.search.add_filter` in the keybindings editor, or run it from
the command palette.

| Keys | Action |
|---|---|
| `Enter` / `Space` on a chip | Open its value list |
| `Delete` on a chip | Remove the condition |
| `Enter` / `Space` on **+ Filter** | Open the field list |

In a value list, a field that takes several values shows tick boxes: tick them, then
close the list (`Esc` or a click outside) to apply. A single-value list applies the row
you pick. A Plane pane has no chips, because a Plane view query filters by issue key only.

## Grid cell cursor

The ticket grid keeps one **active cell**, drawn with a focus ring. Click a cell to make it the active one, or click a row's ID cell to select the row. With **Single-click to edit grid cells** on (the default) a click on an editable cell also opens its editor when you release over the same cell; with it off a double-click opens it. Dragging from one cell to another selects a range and opens no editor. With the grid focused and no text box in use:

| Keys | Action |
|---|---|
| `Up` `Down` `Left` `Right` | Move the active cell one cell. The selection becomes that cell, so `Ctrl+C` copies it. |
| `Home` / `End` | First / last cell of the row. |
| `Ctrl+Home` / `Ctrl+End` | First / last cell of the grid. |
| `Ctrl` + an arrow | Jump to the first / last row of the column, or the first / last cell of the row. |
| `Ctrl+Space` | Select the active cell's column over every shown row. |
| `PageUp` / `PageDown` | Move by a screenful of rows. |
| `Shift` + any of the above | Grow a cell range from where it started. The active cell stays put. |
| `Shift`+click, or drag between cells | Select a cell range. |
| `Esc` | Clear the selection; the active cell stays. |
| `F2` | Edit the active cell, the caret at the end of the value. |
| `Enter` | Edit the active cell with the value selected, so typing replaces it. |
| A letter, digit or symbol | Start editing the active cell with that text instead of its value (type-to-edit). On a dropdown cell the character goes into the dropdown's filter. |
| `Ctrl+Z` | Undo the newest edit made in this grid pane: a cell you saved, or a whole bulk write (each row gets its own old value back). One paste, fill or clear is one step, however many columns it wrote. |
| `Ctrl+Y` / `Ctrl+Shift+Z` | Redo the edit you undid last. A new edit in the pane ends what can be redone. |
| `Ctrl+V` | Paste. One copied value goes to the active cell, or to every cell of the selected range. A copied block of cells is laid out from the active cell, or from the top-left cell of the selected range, rightwards and downwards. |
| `Ctrl+D` | Fill down: copy the top row of the selected range into the rows below it, column by column. |
| `Delete` | Clear the selected cells (the range, every column of the selected rows, else the active cell). |
| `Ctrl+X` | Cut: copy the selection as `Ctrl+C` does, then clear it. |

**The Edit menu** has the same actions for the mouse: **Undo**, **Redo**, **Cut**, **Copy**, **Paste** and **Select All**, each with its key shown. They act on the focused grid pane and run exactly what the key runs. An item is greyed out when its key would do nothing: Undo and Redo with nothing to undo or redo in the pane, Cut and Copy and Paste with no selection or active cell (Copy needs a selection), and Undo, Redo, Cut and Paste in read-only mode. These keys are fixed, so the menu hints do not change when you rebind other shortcuts. **File > Exit** quits (`Alt+F4` does the same; the embedded Unreal overlay has no Exit, only its Close button). Select All lives in Edit only; the Selection menu keeps Clear Selection.

While a text cell is being edited:

| Keys | Action |
|---|---|
| `Enter` / `Shift+Enter` | Save and move the active cell down / up. |
| `Tab` / `Shift+Tab` | Save and move the active cell right / left, wrapping to the next / previous row. |
| `Ctrl+Enter` | Save the typed value to this column of every selected row (the rows of the cell range, or the rows selected by their ID cell), and stay on the cell. With no selection, or one that does not hold this row, it saves this cell only. |
| `Esc` | Drop the change; the cell is not written and stays the active cell. |

A cell you cannot edit shows the not-allowed cursor under the mouse and says why in its tooltip, and a column the tracker or the grid never lets you edit has a lock on its header. Moving after a save skips such cells and opens no editor: press `Enter`, `F2` or just type to edit the next cell. With nothing editable that way, the active cell stays. Saving an unchanged value writes nothing and still moves. On a duration cell `Tab` keeps its old behaviour (it leaves the cell and saves), and the picker of a date cell opens on `F2` / `Enter` / typing without taking the typed text.

Every saved grid edit also shows a toast with an **Undo** button (about 6 seconds). Edits you save while it is still up update that one toast: it counts them and names the edit its Undo takes back, which is always the last one. `Ctrl+Z` on the grid undoes this pane's newest edit and never undoes a toast from another pane or window; the 50 newest edits of the pane stay undoable after the toast is gone. An edit that has not finished saving answers "Still saving" and stays undoable, and so does the next one while your last undo or redo is being saved. An undo that finds the field changed meanwhile (by someone else, or by sync) reports a conflict instead of overwriting it. The cell's right-click menu has the same action as "Undo <field> on <issue> (Ctrl+Z)". Cascading fields and option lists the editors write as text are not recorded. A cell whose save the tracker rejected reopens with the value you typed and the tracker's message under it (`Esc` drops it); the text of a rejected description comes back when you open its editor again.

### Columns and sort rules

`Alt+Left` / `Alt+Right` move the active cell's column one place and `Alt+-` / `Alt+=` make it narrower or wider, while the grid has the keyboard and no text field is open. The first column stays where it is, as it does when the grid scrolls. The new order and width are saved with the view, as a header drag is. The commands also take a `column` argument (`id` or `field:<field id>`) that names a column without an active cell.

`Shift+Alt+S` (or the **Sort By** button) opens the sort rules with the keyboard on the first one. `Up` / `Down` choose a rule, `Alt+Up` / `Alt+Down` change which column sorts first, and `Delete` removes the rule; the keys act only while the cursor is on a rule. **+ Add Sort Rule** opens a list of the other columns: type to find one, then `Enter`. A click on a column header sorts by it, and `Shift`+click adds it to the sort.

The grid scrolls to keep the active cell in view, clear of the header row and the ID column. The active cell, a cell range and a row selection follow their issues: a sync or a re-sort does not drop them (only rows that left the view are dropped), and the active cell also follows its row through a search and comes back when the search is cleared. Typing in the search box still clears a range or row selection, as before. The arrow keys belong to the grid while it has the keyboard, so the generic focus cursor does not move with them.

**Paste, fill down and `Ctrl+Enter`** write through the same path as a bulk "Set ... for N rows": cells you cannot edit and cells that already hold the value are skipped and counted, a column of several rows is one bulk write with one summary toast and one `Ctrl+Z`, and a single cell is an ordinary edit. More than 10 cells ask "Apply ...?" first, and nothing is sent until you press Apply. Each pasted cell is read as its column's kind: a name in a dropdown column must be one of its options, a number column takes a number, a date and a duration are read the same tolerant way as when you type them, and text that does not fit is skipped, never written as raw text. One paste, fill, `Ctrl+Enter` or clear writes at most 2,000 cells; the rest are counted as skipped. Rich-text columns (Description) and the ID column take no paste. `Ctrl+C` in the grid and `Ctrl+V` back round-trip for text, numbers, durations, dropdown values and dates. Columns whose choices load on demand (people, for one) are skipped by a paste, and text that held a tab or a line break is copied flattened. A date copied from somewhere else must be a full date ("2026-03-04", "Mar 4"), because the grid's short form of an old date ("-2w") does not say which day it was. The cell's right-click menu has "Paste (Ctrl+V)" and "Fill down (Ctrl+D)"; Paste from the menu lands on the cell you clicked when it is outside the range. Design: `docs/plans/shipped/input-ux-w3-grid-spreadsheet.md`.

**`Delete` and `Ctrl+X`** empty cells through the same path: the offline queue, the per-cell Saving / Saved / Error mark, the confirm above 10 cells and `Ctrl+Z` all apply. A field that must have a value (Summary, Status, Type, Project, or a required field) keeps it and a toast names it; read-only and rich-text cells are skipped and counted. When `Ctrl+Z` could not write a value back (a person picked from a list that loads on demand, a cascading choice), the confirm says so before anything is cleared, even for one cell. A cleared date can be undone. With a facet chip focused, `Delete` removes the chip and leaves the cells alone.

### Pasting issue links

| Keys | Action |
|---|---|
| `Ctrl+V` / `Shift+Insert` | With no text field in use, no dialog open and, when a grid pane has the keyboard, no active cell, cell range or selected rows in that grid: the Jira issue links on the clipboard (or those of GitHub, Linear or Plane, see below), and bare issue keys such as `BLOOP-109` of a project one of your Jira sites is known to have, open as a saved `Links: …` view in a new grid pane. The keyboard may be in any window. Text without links or keys changes nothing; a clipboard of nothing but keys that no site is known to have shows one warning. |

In a text field, or in a grid with an active cell or a selection, the keys keep their usual meaning (text paste,
cell paste). A bare key never adds a site: it opens only on a site you already set up that is known to have the project (from its project list, its cached tickets or, for the active site online, its live project list). A link to a Jira site Smatchet is not set up for opens the **Open Jira links** dialog. It is a consent
prompt, so the keyboard starts on **Cancel**: `Enter` and `Esc` both cancel, and **Add site** or **Open Preferences**
is a `Tab` or a click away. **Add site** does nothing for the first quarter second after the dialog appears. Design:
`docs/work/closed/02-jira-link-drop-paste-view.md`.

**GitHub, Linear and Plane links** open the same way, from a paste or a drop: `https://github.com/<owner>/<repo>/issues/<n>` and `…/pull/<n>`, `https://linear.app/<workspace>/issue/<TEAM-n>`, and `https://app.plane.so/<workspace>/browse/<PROJ-n>`, or the same address on your own server. Smatchet opens only links of the repository, team or workspace that is set up in **Preferences > Tracker**; it counts the others in the message and asks no server about them. For Linear, the workspace is the one Linear itself names for your API key. One paste opens one tracker: that of the focused pane when it has a link that can be opened, else that of the first such link. A view holds up to 20 issues, archived Linear issues included, and it takes no filter. Bare keys always mean Jira.

## Keyboard versions of mouse gestures

Almost every drag has a command you can bind, so these do not need the mouse:

- **Lists and splitters** (`ui.list.*`, `ui.splitter.*`): they act only on the list or divider in the window that has the keyboard. With none focused, the key does nothing. They still run while a dialog is open, because the lists and dividers they serve sit inside dialogs. So far: the Customize Toolbar button list (select a row with `Space` or `Enter`, then `Alt+Up`, `Alt+Down` or `Delete`), the grid's sort rules, the rows of the Views dashboard's **Columns** and **Sort** tabs (`Alt+Up`, `Alt+Down`), and the divider in the long-text editor's Split view, the MCP panel and the Scripts window. The Up, Down and Delete buttons in the toolbar editor name the command in their tooltips, so a rebind never leaves a stale hint.
- **Table columns** (`ui.table.*`): in a read-only table (audit log, performance, offline queue, Annotate, import preview, left-view history), move the keyboard to a column's header or cell, then press the key. In a row, that is the first column in view. On the last column of a table that fills its width, the divider on its left moves. The new width is kept like a dragged one. Tables inside comments and descriptions have no keyboard resize. The ticket grid has its own keys (`grid.column.*`).
- **Panels** (`view.panel.grow`, `view.panel.shrink`): resize the bottom panel or a side bar by two text lines per press. They take a `panel` argument, `focused` (the default: the panel holding the focused window), `bottom`, `primary` or `secondary`, so a binding can name one. The size is clamped and saved like a splitter drag.
- **Date pickers**: the popup opens with the keyboard on the chosen day. `PageUp` / `PageDown` move a month (with `Shift`, a year), `Home` / `End` go to the first / last day, `T` goes to today, and the arrows move between days. `Enter` picks the focused day, and `Ctrl+Enter` applies in the full picker. The **Today**, **Tomorrow** and **In a week** buttons set the day at once.
- **Path remaps** (Preferences, Annotate): **Add path remap** puts the caret in the new rule's *from* field, and `Enter` in the last, filled *to* field adds the next rule.
- **Read-only text** (comments, descriptions): click the text or tab to it, then `Ctrl+A` selects all and `Ctrl+C` copies, with the mouse anywhere.

- **Grid columns** (`grid.column.*`) and **sort rules** (`grid.sort.edit`, then `ui.list.*`): see **Columns and sort rules** above.

## Upgrading from an older build

The standalone bug-report shortcut used to live in its own config field
(`bugreport_hotkey`). On first launch after upgrading, that value — including a
custom combo or a disabled state — is folded once into the keybinding registry as
`app.bug_report.open`, so your customisation carries over. After the one-time
fold the registry is authoritative; rebind it from the editor like any other
shortcut.

The zoom shortcuts gained their alternative combos the same way. On first launch
after upgrading, a zoom binding **still sitting on its shipped default** is widened
to the full set in the table above (including `Ctrl+MouseWheelUp` /
`Ctrl+MouseWheelDown`). A zoom binding you had already rebound — or deliberately
cleared — is left exactly as you set it; use **Reset all to defaults** if you want
the alias set instead.

The grid search shortcut (`grid.search.focus`) is added once to a config saved
before it existed. A binding you already gave that command is kept as it is.

The keyboard versions of the mouse gestures (`ui.list.move_up` / `ui.list.move_down` /
`ui.list.remove`, `ui.splitter.grow` / `ui.splitter.shrink`, `view.panel.grow` /
`view.panel.shrink`) are added the same way, once, to a config saved before they
existed (`migrated_gesture_keys_v1`). A command you had already bound keeps your
binding.

The grid column and sort shortcuts (`grid.column.move_left` / `move_right` / `narrow` / `widen`, `grid.sort.edit`)
are added the same way, once (`migrated_grid_column_keys_v1`), and so are the read-only tables' column keys
(`ui.table.column_grow` / `ui.table.column_shrink`, `migrated_table_column_keys_v1`).

The settings-search and view-stepping shortcuts (`preferences.search.focus`, `view.next`, `view.previous`)
are added the same way, once, to a config saved before they existed; a binding you already gave one of
those commands is kept as it is. So are the tab keys (`pane.close`, `pane.new`, `pane.next`, `pane.prev`
and the `pane.focus` rows, `migrated_tab_keys_v1`); a chord another of your bindings already holds is
left to that binding.

The app-wide action keys (`view.refresh_active` and its full-download row, `issue.new_draft`, `view.save_active`,
`view.save_as_new`, `view.dashboard.new_view`, `view.dashboard.apply`) are added once to a config saved before
they existed (`migrated_global_keys_v1`), under the same rules: a command you had already bound keeps your
binding, and a chord one of your other bindings holds is left to it. The same pass adds `Ctrl+K` to the
command palette only while its binding is still exactly the shipped `Ctrl+Shift+P`, and removes the shipped
`Ctrl+Shift+V` from **Open View...** (`ui.open_view`), now that the chord pastes as plain text. If you had
rebound, disabled or added to that row, it stays as you left it. The Views dashboard's `Ctrl+N` for a new view
is now `Alt+N`, because `Ctrl+N` is **New Issue** everywhere; it was also firing on `Ctrl+Shift+N` and
inside text fields, which it no longer does.

The shortcut-list keys (`F1`, `Shift+/` for `app.shortcuts.open`) are added once, too
(`migrated_shortcuts_help_v1`); a chord one of your bindings already holds is left to it.

**Tabs and views.** A tab is a grid pane; a view is a saved query. `Ctrl+W` closes the tab, not the
view: the saved view stays in the view list, and `pane.reopen` (palette, no default key, because
`Ctrl+Shift+T` is Quick Create) brings the last five closed tabs back. `Ctrl+W` does nothing while you are
typing in a field, while a dialog is open, or while another window such as Preferences has the keyboard,
and on the only tab it shows a short notice instead. `Ctrl+Tab` and `Ctrl+Shift+Tab` step through the tabs in
the order they were opened and replace Dear ImGui's window switcher. `Ctrl+PageDown` and `Ctrl+PageUp` still step through saved
views inside the current tab (`view.next` / `view.previous`), so the two pairs do different things.

Configs that already ran #2276's wheel migration (`migrated_multi_hotkey_zoom_v2`)
but still hold only a *partial* default set — the common case is just `Ctrl+=` /
`Ctrl+-`, which is not an exact match for V2's pre-wheel snapshot — also pick up
the missing aliases (including mouse-wheel) on the next launch. That retry only
runs on a row that holds just the original primary combo. A row you trimmed to
some of the defaults (for example, without the mouse-wheel combo), and a cleared
or customised row, are left alone.

If you run an older Smatchet build against the same config file, it reads the first
combo of each binding and ignores the rest, so shortcuts keep working there. Saving
from that older build drops the extra combos.
