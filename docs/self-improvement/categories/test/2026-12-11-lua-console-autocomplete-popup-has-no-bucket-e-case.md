# The Lua console autocomplete popup has no bucket-E case

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-11
- **Status**: open

## What happened

Input UX audit #105 (PR #2688) made the Lua console's autocomplete open as you type and take Up/Down/Tab/Enter/Esc. The decisions are covered in bucket A (`tests/Plugins/LuaConsole/LuaAutocompletePure.test.cpp` for the prefix, ranking, open/close and key rules; `tests/Core/TextEditorReplaceBeforeCaret.test.cpp` for the one-step undo of an accept). The ImGui wiring in `LuaConsolePlugin::DrawAutocompletePopup` / `HandleAutocompleteKeys` is not covered: drawing the popup under the caret, key ownership (`SetKeyOwner`) so the editor does not also act on Up/Down/Tab/Enter, and clicking a row. An independent review of that PR found a regression only this layer would show: a click on a row moved focus to the popup's child window, the editor read as unfocused the next frame, and the popup closed before the release could insert the row. It is fixed with `ImGuiItemFlags_NoFocus` on the rows, but that fix has only been checked by reading the code against the pinned Dear ImGui source, not by running it. The PR's manual check (type `to`, then Up/Down/Tab/Esc, click a row, Ctrl+Space on an empty word) is still undone.

## Concrete next action

Add a bucket-E case under `tests/ui/` (ImGui Test Engine; see the `test-authoring` skill). It opens the Lua console, types `to` into `##lua_text_editor`, and waits past `kAutoOpenDebounceSeconds`. It then asserts the popup lists `tostring`, presses Down then Tab and checks the text is `tostring`, presses Ctrl+Z and checks it is `to` again, clicks a row and checks it was inserted with the editor still focused, and presses Esc and checks the popup stays shut while the user keeps typing.
