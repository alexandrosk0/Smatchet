# Plan — External link scheme guard

> **Slug**: `external-link-scheme-guard`
>
> **Status**: `active`

## Context

The Markdown preview passed every clicked link straight to `ShellExecuteA` with no check. Ticket text is written by other people on the tracker, so a link such as `file:///C:/Windows/System32/calc.exe`, `\\attacker\share\x.lnk`, `C:\x.bat`, `ms-msdt:…`, `search-ms:…` or `javascript:…` could open a local file or start a protocol handler on one click. `AppController::OpenUrl` and the Unreal `SmatchetOpenUrlCallback` had allowlists of their own, but they were loose (a prefix or text-before-the-first-colon test that accepted `https:\\host`, `https:/x`, a leading control character, and similar inputs) and they were not the same check.

After this lands, every link or URL that can come from ticket or Markdown content reaches the OS only through one pure, tested validator that allows `http`, `https` and `mailto`. Anything else is refused with a `LOG_WARN` and a toast.

## Approach

One header-only pure validator, `smatchet::urlpolicy::CheckExternalUrl` in `Source/Core/include/ExternalUrlPolicyPure.h`, parses the scheme strictly (RFC 3986 scheme grammar from byte 0, case-insensitive, no leading whitespace or control characters, no backslash or control character anywhere, `//` + a non-empty host required for http(s), a non-empty address for mailto, a length cap). One small Ui TU, `ExternalUrlOpen`, owns refusal reporting (`LOG_WARN` + toast) and the per-platform launch (`ShellExecuteW` on the UTF-8 → UTF-16 converted URL; `open` / `xdg-open` without a shell elsewhere). The preview's click handler, `AppController::OpenUrl`, and the Unreal host callback all route through it. The header is copied into the Unreal plugin's curated include set so the plugin uses the same check as a second line of defence.

## Interface contracts

- New `smatchet::urlpolicy::CheckExternalUrl(const std::string&) -> ExternalUrlCheck { verdict, scheme }` and `ExternalUrlVerdictName(verdict)` (pure, header-only).
- New `ExternalUrlOpen::CheckOrNotify(url, caller) -> bool` and `ExternalUrlOpen::Open(url, caller) -> bool` (Ui TU). No existing signature changes; `AppController::OpenUrl` keeps its signature and host-callback behaviour.

## Files to modify

1. `Source/Core/include/ExternalUrlPolicyPure.h` (new) — the validator.
2. `Source/Core/include/Ui/ExternalUrlOpen.h`, `Source/Core/src/Ui/ExternalUrlOpen.cpp` (new) — refusal toast + OS launch, moved out of `AppController_HostIntegration.cpp`.
3. `Source/Core/src/AppController_HostIntegration.cpp` — `OpenUrl` delegates to `ExternalUrlOpen`.
4. `Source/Core/src/Ui/MarkdownPreviewRender.cpp` — click handler calls `ExternalUrlOpen::Open` (minimal diff; the @-mention guard is a sibling change in the same function).
5. `Source/Core/src/SmatchetLocalization.cpp` — one new refusal string.
6. `Source/UnrealPlugins/.../SmatchetImGuiPluginModule.cpp`, `Source/UnrealPlugins/CMakeLists.txt`, `Source/UnrealPlugins/SmatchetImGuiPlugin/ThirdParty/Smatchet/include/ExternalUrlPolicyPure.h` — plugin callback uses the shared check; packaging copies the header.
7. `tests/Core/ExternalUrlPolicyPure.test.cpp` (new) + `tests/CMakeLists.txt` — doctest table of hostile and valid inputs.

## Existing utilities reused

- `smatchet::fileio::Utf8ToWide` (`Source/Core/include/FileIo.h`) for the wide conversion.
- `SmatchetToastManager`, `SmatchetLocalization`, `UiThreadAffinity::IsOnUiThread` — the refusal toast that `OpenUrl` already used.

## Extraction sizing

N/A — no over-cap file is split.

## UX Pillar callouts

- **Pillar 1**: no impact — a linear scan of the URL on click only.
- **Pillar 2**: no impact — no new blocking work on the UI thread.
- **Pillar 3**: no impact — the validator does not throw beyond `std::string` allocation; invalid UTF-8 is refused before the wide call.
- **Pillar 4**: no impact.

## Perf-review-system gates

1. PR-fast CI — no scenario exercises a link click; N/A.
2. Pillar 2 static scanner — no new sync I/O.
3. Dispatcher drain — untouched.
4. Visible-cue harness — no new stall.
5. Marker inventory — no markers.

## Risks / non-goals

- Links that used to open and are now refused: `https:\\host` and other malformed forms, URLs with spaces or control characters. These are not valid web addresses; the toast says why.
- Non-goal: the file-type policy for "open attachment in system viewer" (a downloaded file with an attacker-chosen name). Flagged for follow-up.

## Verification

- `SmatchetTests` doctest table for the validator.
- Linux build of `SmatchetStandalone` + tests; Windows / DX12 build via CI.

## Implementation log

See the PR.
