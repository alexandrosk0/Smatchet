# The Assistant message box does not grow with its text yet

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-24
- **Status**: open

## What happened

Finding #102 of the input UX audit asks for a message box that grows to about 10 lines and shows a size counter near the limit. The decisions are in `Source/Core/include/Ui/AiComposerSizePure.h` with unit tests, but nothing calls them: the paste fixes for #3187 and #3226 change the same box and its resize callback, so the wiring waits for them.

## Concrete next action

After those fixes land, use the helper for the height in `DrawInputAndButtons` (`SmatchetAiAssistantUi.cpp`), take the extra height from the history area through `AiComposerBeginFrame`, draw the counter, and add a bucket-E case that types past one line and checks the height.
