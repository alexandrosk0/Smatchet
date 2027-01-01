# The first save freezes the default limits of that version

- **Category**: debt
- **Priority**: P2
- **Date**: 2027-01-01
- **Status**: open
- **Last-reviewed**: 2027-01-01

## What happened

Every save writes the whole `"limits"` object to `config.json`, also the values nobody changed (`ConfigManager_Save.cpp`, since #2341, so that each key can be found by opening the file). From then on a new default never reaches that user. Builds of `develop` before 0.8.0 froze the 500-issue cap this way. v0.7.0 wrote no limits, so released users start from the defaults of 0.8.0, and those freeze at their first save.

A value equal to the default of its version cannot be told apart from a deliberate choice, so an old file cannot be repaired afterwards without guessing.

## Proposed change

Decide it before the next change of a default. One way: write a limit only when it differs from its default, and keep the keys findable through `docs/reference/limits.md`. It changes stored data, so it needs an architect pass: an older build reading such a file, `config.get`, and the `config-keys.snap` contract.
