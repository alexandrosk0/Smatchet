# The unreadable-settings startup toasts have no on-screen test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-23
- **Last-reviewed**: 2026-12-23 (the French row for `config.unreadable` landed; the layout-file toasts of #2898 were added to the scope)
- **Observed on**: PR #2829 (Issue #2646), Issue #2898
- **Status**: open

## What happened

A settings file that exists but cannot be read raises a startup toast (`config.unreadable`). So does an unreadable or damaged `smatchet_views.json` or `smatchet_panes.json` (`layout.unreadable`, `layout.damaged`). The texts are in `Source/Core/include/Ui/StartupConfigWarningText.h`. Unit tests cover when each warning is raised and which text is chosen. Nothing covers the toasts on screen: the "unreadable" ones are longer than the damaged-settings text, and nobody has checked that they wrap and stay readable in their 12 s, or when two of them show together.

## What would close it

A bucket-E case that starts the app with a settings file and a views file over the 64 MiB read cap (unreadable on every platform) and asserts that both toasts are shown with their full text inside the window.
