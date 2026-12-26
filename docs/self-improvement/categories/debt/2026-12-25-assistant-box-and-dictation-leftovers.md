# Assistant box and dictation: leftovers of the input UX review

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-25
- **Status**: open

## What happened

Reviewers of the assistant and dictation work ([plan](../../../plans/active/input-ux-leftover-30.md)) reported these. Each was checked against the code by reading it; none was reproduced.

1. **Dictated text is cut without a word at the box's 8 KB.** `DictationInsertionRouter::InsertIntoFocusedInputText` and `AiComposerSetText` (from `RegisterUnclaimedDictation`) keep what fits, and nothing tells the user about the rest. A paste that is too long shows a notice.
2. **A reply can stay "in progress" for good.** `AiAssistantController::WorkerLoop` skips a turn that was cancelled before it began, and `RunRequest` returns when `RefreshProviderForTurn` fails. Neither tells the UI thread, so `assistantInFlight` stays set and a waiting message keeps waiting.
3. **One Esc does two things.** While a tap keeps recording, the overlay reads Esc for the whole app. With the keyboard in the Assistant panel, the same press also stops a reply that is coming in.
4. **Dictated text that reached no field is stored.** It goes into the message box, and so into the unsent-text file `smatchet_drafts.json`, like typed text. That is intended, but the documentation does not say it.
5. **`docs/security/attack-surface.md` does not list dictation** (the global hotkey, the microphone, the cloud transcription endpoint and its response).
6. **A clip recorded while the key is held has no longest length.** Only a clip that a tap keeps recording is watched (`WatchLatchedClip_Worker`). When the key-up is lost (a lock screen, a window of an elevated program), the clip goes on until the next press.
7. **Switching dictation off counts once the settings are saved.** The checks read `ConfigManager::Load()`, normally about 100 ms later. When the file cannot be written they keep the old answer.
8. **`whisper.transcribe-once` and the end-to-end test in Preferences check consent before they record**, not again before they transcribe. Push-to-talk does both.

## Concrete next action

1. Show the paste notice for dictated text too. 2. Post the same completion that a cancelled or failed stream posts, with a test for each exit. 3. Let the overlay take the Esc (`ImGui::SetKeyOwner`), with a bucket-E case. 4. and 5. Add the two paragraphs. 6. Start the watch at the press, for every clip. 7. Tell the plugin directly when the setting is switched off. 8. Read the settings again after the recording.
