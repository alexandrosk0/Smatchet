# The Backend Audit window test cannot pass while the icon font is loaded

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-25
- **Status**: open

## What happened

`FuncSizeWindowRender/AuditWindow_RendersAndShowsRefreshButton` (`tests/ui/funcsize_window_render_smoke.test.cpp`) looks for the item `Refresh`. `SmatchetIconButton` names that button `<glyph>##Refresh` when the icon font is loaded, and `##` does not restart the ImGui id, so the test finds nothing. The build copies the font next to the program, so the test fails on every machine with a real graphics driver, alone and in a full run. CI skips it because of its software renderer; the comment at that skip says it passes on real GL, which is no longer true.

## Concrete next action

Build the name with `SmatchetIconButtonImGuiLabel(SmatchetAreFaIconsLoaded(), ICON_FA_ARROWS_ROTATE, "Refresh")` in the test, then try it in CI without the skip: the wrong name may be the reason it was skipped there.
