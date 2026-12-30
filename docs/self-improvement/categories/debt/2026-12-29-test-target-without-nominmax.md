# The test target does not define NOMINMAX

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

The product targets define `NOMINMAX` (`Source/Core/CMakeLists.txt`), `SmatchetTests` does not (`tests/CMakeLists.txt`). `std::min(` in two cache files therefore compiled in the product and failed in the Windows test build of #3487. The define inside such a file does not help when a header above it has included `windows.h` already. Linux builds cannot show it.

## Proposed change

Define `NOMINMAX` and `WIN32_LEAN_AND_MEAN` for `SmatchetTests` on Windows, as the product targets do.
