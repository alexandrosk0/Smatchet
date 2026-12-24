# The unreadable views and panes toasts have no on-screen test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: Issue #2898 (PR #3165)
- **Status**: open

## What happened

An unreadable or damaged `smatchet_views.json` or `smatchet_panes.json` raises a startup toast (`layout.unreadable`, `layout.damaged`; text in `Source/Core/include/Ui/StartupConfigWarningText.h`). Unit tests cover when each is raised and which text is chosen. `StartupConfigToast` covers only the settings-file toast on screen.

## What would close it

Extend `tests/ui/startup_config_toast.test.cpp` and its driver script with a views file and a panes file over the 64 MiB read cap, and check that each toast shows its whole text in English and in French.
