# clang-tidy 18 rejects the project config and silently uses its default checks

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: gate review of the combined cloud PR, on Linux with clang-tidy 18.1.3
- **Status**: open

## What happened

`.clang-tidy` has the key `ExcludeHeaderFilterRegex`. clang-tidy 18 does not know it: it prints "Error parsing", falls back to its default checks and still exits 0. The project's `misc-unused-*` checks then never run, and the result looks clean.

## What would close it

The lint wrapper fails when the output holds "Error parsing", or the key moves to the command line for the versions that know it.
