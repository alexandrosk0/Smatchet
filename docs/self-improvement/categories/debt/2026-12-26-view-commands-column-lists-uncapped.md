# The view commands cap name and query, but not the column lists

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-26
- **Status**: open

## What happened

`view.create` and `view.update` (`Source/Core/src/Commands/ViewCommands.cpp`) refuse a name or a query longer than the Views editor holds. Their `fields` and `columns` arrays take any number of entries of any length, as they did before that change. A script that passes a very long list by mistake saves a view that is slow to draw.

## Concrete next action

Give both arrays a limit on the number of entries and on the length of a key, beside the two limits that exist, with a case in the `view.create` / `view.update` command tests.
