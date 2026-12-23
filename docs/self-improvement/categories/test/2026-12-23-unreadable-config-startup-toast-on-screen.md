# The unreadable-settings startup toast has no on-screen test and no French row

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: PR #2829 (Issue #2646)
- **Status**: open

## What happened

A settings file that exists but cannot be read now raises a startup toast (`config.unreadable`, text in `Source/Core/include/Ui/StartupConfigWarningText.h`). Unit tests cover when the warning is raised and which text is chosen. Nothing covers the toast on screen: it is longer than the damaged-file text and nobody has checked that it wraps and stays readable in its 12 s.

`config.unreadable` also has no row in `SmatchetLocalization.cpp`, so French users see it in English. That file was under the `att-w3-s7b-comments` plan-lock when #2829 was written.

## What would close it

1. A bucket-E case that starts the app with a settings file over the 64 MiB read cap (unreadable on every platform) and asserts that the toast is shown with its full text inside the window.
2. A French row for `config.unreadable` once the lock is released.
