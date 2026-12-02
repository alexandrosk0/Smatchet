# Plan — Whisper download consent from the live config (no sync config I/O on the UI thread)

> **Slug**: `whisper-download-consent-live-config` (matches this file's basename without `.md`).
>
> **Status**: `active` — implementation in the PR that carries this plan (`Fixes #2577`).
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template.

## Context

GitHub Issue #2577 (bug, P2): the two "Download" buttons of the Whisper plugin (`WhisperSetupBanner.cpp` `DispatchDownload`, `WhisperPreferencesPage.cpp` Download button) call `ConfigManager::Save` on the UI thread inside a draw-frame click handler, and `ModelDownloader::Start` (also called on the UI thread) reads `ConfigManager::Load()`. Both are synchronous file I/O on the UI thread, a Pillar 2 violation. The Save exists only because `Start` decides consent from the disk copy. The plan that moved the page and banner into the plugin (`docs/plans/whisper-prefs-plugin-surface.md`) kept both Saves unchanged and recorded them as a known exception in `Source/Plugins/Whisper/AGENTS.md`.

After this lands: `ModelDownloader::Start` checks consent against a `TrackerConfig` the caller passes in, neither button performs config I/O, and the UI path of a download click does no `ConfigManager::Save` or `ConfigManager::Load`.

## Approach

Option A, chosen by the owner: give `ModelDownloader::Start` a `const TrackerConfig& cfg` parameter and run `CanDownloadModel(cfg, now, 30)` against it. The UI callers stamp `WhisperConsentTimestampSec` on their live config and pass it in; the host persists the stamp through the existing debounced async save (the banner returns `true` for "config changed"; the page calls `MarkPrefsDirty`). The CLI command `whisper.download-model` has no live config and runs off the UI thread, so it passes `ConfigManager::Load()` itself.

The consent check also moves ahead of `EnsureDirectoryExists`, so a refused call touches nothing on disk. Rejected alternatives: moving the Save onto a background task chained before `Start` (more async state and failure modes, and the `Load()` in `Start` stays on the UI thread); a plugin-held config snapshot for the CLI path (new shared mutable state for no UI benefit).

## Interface contracts

`bool ModelDownloader::Start(IAppThreading& app, const TrackerConfig& cfg, const std::string& modelId, const std::string& destDir, std::string& outError)` — one new parameter, read-only and used only during the call (nothing is retained). `ModelDownloader.h` forward-declares `struct TrackerConfig`. The consent contract, its error string (`consent required: ...`) and the 30 s freshness window are unchanged. Callers: banner `DispatchDownload`, Preferences Download button, CLI `whisper.download-model` (three direct callers; no other).

## Files to modify

### File-level changes

| File | Symbol | Change |
|---|---|---|
| `Source/Plugins/Whisper/ModelDownloader.h` | `ModelDownloader::Start` | add `const TrackerConfig&`; rewrite the consent-contract preamble |
| `Source/Plugins/Whisper/ModelDownloader.cpp` | `ModelDownloader::Start` | drop `ConfigManager::Load()`; gate on `cfg`; consent check before `EnsureDirectoryExists` |
| `Source/Plugins/Whisper/WhisperSetupBanner.cpp` | `DispatchDownload` | delete `ConfigManager::Save`; pass `cfg`; fix the comment |
| `Source/Plugins/Whisper/WhisperPreferencesPage.cpp` | `MarkPrefsDirty` | delete `ConfigManager::Save`; `MarkPrefsDirty(d)`; pass `d.cfg` |
| `Source/Plugins/Whisper/WhisperPlugin.cpp` | `BuildDownloadModelCommand` | `ConfigManager::Load()` in the handler, pass to `Start` |
| `Source/Plugins/Whisper/AGENTS.md` | `BannerOwnedDownloader` | remove the exception, name the new contract and the test |
| `tests/Plugins/Whisper/ModelDownloaderConsent.test.cpp` | `CanDownloadModel` | gate tests + source guard (bucket A) |
| `tests/CMakeLists.txt` | `SMATCHET_WITH_WHISPER` | add the test and `ModelDownloader.cpp`; link `bcrypt` on Windows (the downloader's SHA-256 uses BCrypt); `SMATCHET_WHISPER_SRC_DIR` define |

## Existing utilities reused

- `smatchet::whisper::consent::CanDownloadModel` / `NowEpochSec` (`WhisperConsentGate.cpp`) — the pure predicate, unchanged.
- `MarkPrefsDirty` (Preferences) and the banner's changed-config return — the existing debounced async persistence path.
- `IAppThreading` — faked in the test with a recording implementation.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact; a click now does less work.
- **Pillar 2 (UI never blocks)**: fixes the violation — the click path no longer does sync config Save or Load. `EnsureDirectoryExists` (a `create_directories` on the model dir) stays in `Start` and is out of scope here.
- **Pillar 3 (never crash)**: no impact; `cfg` is only read during the call, no lifetime or ownership change.
- **Pillar 4 (accessibility)**: no impact; no UI change.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff touches `Source/Plugins/Whisper/` and tests only, not `Source/Core/`. It removes sync I/O from a draw path rather than adding any.

## Risks / non-goals

- The banner's click used to save the whole config synchronously, so three values reached disk before the download started: the consent stamp, `WhisperEnabled = true` and the chosen `WhisperModel` (the Preferences button saved the stamp together with whatever the page had already changed). They now reach disk a debounce interval later, through the host's async save. A crash inside that window loses all of them: the user is back at the first-run banner (or the previous Preferences values) and clicks again. Recovery is that click, which re-stamps consent and re-applies `WhisperEnabled` and `WhisperModel`. The gate reads the in-memory value, so a download is never refused because of it, and `SetupCompleted` was never saved here (it flips only on a successful download). Accepted.
- The CLI `whisper.download-model` reads the on-disk stamp, so right after a UI click it can see a stamp the debounced save has not written yet and refuse with "consent required". The 30 s freshness window is far longer than the debounce; accepted, same user-visible message as before for stale consent.
- Non-goals: `EnsureDirectoryExists` on the UI thread; a Windows-only bucket-E click test (no seam for a real download, listed in the Whisper AGENTS.md); changing the consent window or error text.

## Implementation handoff

N/A — single slice, Whisper plugin (`Source/Plugins/Whisper/AGENTS.md`), written in one PR. Write set: the files in the table above. Inline inventory: `Start` callers are `WhisperSetupBanner.cpp` (`DispatchDownload`), `WhisperPreferencesPage.cpp` (Download button), `WhisperPlugin.cpp` (`BuildDownloadModelCommand`).

## Verification

- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: `tests/Plugins/Whisper/ModelDownloaderConsent.test.cpp` — fresh consent in the passed config is accepted (one background task recorded, never run); no timestamp, stale timestamp and `WhisperEnabled=false` are refused with "consent required", record no task and create no directory; later changes to the passed config do not matter; model-id and already-running checks still precede consent. A source guard asserts `WhisperSetupBanner.cpp` and `WhisperPreferencesPage.cpp` contain no `ConfigManager::Save` or `ConfigManager::Load`.
- **Bucket E**: N/A — a real download click needs network; the banner's existing bucket-E test (`whisper_setup_banner.test.cpp`) covers the banner draw path and is unchanged.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target; the Whisper subtree is Standalone only).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-test this plan against the domain model + sharpen terms before finalising; record the outcome.
- **Manual residue**: none.

## Open questions

None — the owner chose Option A for Issue #2577.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- `EnsureDirectoryExists` on the UI thread inside `Start` — no follow-up filed; one small `create_directories`, not part of Issue #2577.

## Implementation log
*(populated post-ship)*

## Deviations from plan
*(populated post-ship)*

## Verification (actual)
*(populated post-ship)*
