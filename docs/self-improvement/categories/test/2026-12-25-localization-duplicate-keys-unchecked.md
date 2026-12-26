# Nothing fails when the text table holds the same key twice

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-25
- **Status**: open

## What happened

A second `views.delete` row was added to `kEntries` in `SmatchetLocalization.cpp` with a different English text. It compiled, and the lookup quietly used one of the two. `test-localization-drift.sh` compares a call with its row but does not look for a repeated key. A reader found it.

## Concrete next action

Add a unit test that walks the table and fails on a repeated key. The table has none today (checked 2026-12-25).
