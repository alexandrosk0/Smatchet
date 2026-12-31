# A CHECK that reads what its own call changes passes on Clang and fails on MSVC

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-30
- **Observed on**: #3531, `tests/Core/PaneRowRule.test.cpp`
- **Status**: open

## What happened

`CHECK(rule.Filter(rows, key) == (rows.size() != ids.size()))` passed every Linux run and the reviews, then failed the Windows coverage job. The order of the two sides is unspecified, and MSVC reads the size first. The fix was one line, but it cost a second full CI run.

## What would close it

A warning when one side of a comparison in `CHECK` or `REQUIRE` passes a variable to a non-const reference and the other side reads it. A plain text search gave about 50 false hits on one branch, so the check needs the parameter types (clang-query or clang-tidy).
