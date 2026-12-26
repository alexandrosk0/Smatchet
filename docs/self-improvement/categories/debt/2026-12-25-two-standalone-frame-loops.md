# The standalone app has two hand-kept frame loops

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-25
- **Status**: open

## What happened

`RenderOneFrame` (`Source/Standalone/main.cpp`) draws the normal app, and `RunRenderLoop` (`Source/Standalone/StandaloneAppBootstrap.cpp`) draws the `--spawn` and scenario runs. Both list the same per-frame steps by hand. The font reload was only in the first one, so a font change did nothing in every UI-test run, and the test for the Chinese, Japanese and Korean glyphs could not pass until the step was added to the second loop too.

## Concrete next action

Move the steps both loops share (tooltip wheel routing, font reload, backend frame start, dockspace, render) into one function in `StandaloneAppBootstrap.cpp` and call it from both.
