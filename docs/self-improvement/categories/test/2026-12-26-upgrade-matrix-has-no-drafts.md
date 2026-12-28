# The upgrade matrix cannot put a draft in the data it upgrades

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: open
- **Last-reviewed**: 2026-12-26

## What happened

Release gate R3 ([plan](../../../plans/shipped/release-gate-r3-upgrade-matrix.md)) installs each published release, has that build create data through its command endpoint, installs the new build over it and checks the data. The audit's data set names drafts. No published build (v0.6.9, v0.7.0) has a drafts store, and no build, the current one included, has a command that writes `smatchet_drafts.json`: a draft is written only from the create and edit windows. So the matrix creates settings, a view, a layout, cached tickets, queued ticket creations and an edited Lua hook, and no draft. A release that loses or corrupts drafts on upgrade is not caught by it.

The matrix does not write a drafts file by hand (that would test the test's idea of the format, not a build's). It reads each build's command list and fails a row when a build offers a `draft.*` command, with "this build can create drafts; add them to the data set", so the gap cannot stay open unnoticed once the command exists.

Queued comments and transitions have the same limit. A queued field edit may be reachable (`ticket.set_field` exists in 0.6.9 and 0.7.0, but there it sends the edit straight to the tracker (`app.SubmitFieldEdit`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp:60` at both tags) and fails when the tracker is out of reach. In those builds only the grid queues an edit (`SmatchetGridFieldEditPipeline.cpp:50`), so `ticket.set_field` cannot put one in an old build's queue. `debug.grid.edit-burst` (`BuiltinCommands_Perf.cpp`, registered at both tags) goes through the grid path and may queue one with `count=1` once the Jira stand-in serves a field catalog and edit metadata; read in the source, not tried.)

## Concrete next action

1. Add a command that saves a draft the way the create window does (for example `draft.save` with the draft's fields, and `draft.list`), in `Source/Core/src/Commands/`, with its unit test.
2. In `scripts/publish/upgrade-matrix.py`: replace the tripwire in `setup_session` with a step in `create_data` that saves a draft when the build has the command, read it back in `read_state`, and compare it in `check_intact` (present and equal after the upgrade; file untouched by the uninstaller). Add the matching fault to `tests/support/upgrade_matrix_stub.py` and a case to `tests/bats/release_upgrade_matrix.bats`.
3. The first release that has the command is the first row that carries a draft; older rows keep running without one.
