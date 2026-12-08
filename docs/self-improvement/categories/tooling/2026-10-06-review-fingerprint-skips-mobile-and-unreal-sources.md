# The review fingerprint and the pre-ship clang-format pass skip `Source/Mobile/` and `Source/UnrealPlugins/`

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-06
- **Observed on**: the historical-review Batch 26 PR. Its `Source/Mobile/Android/android_main.cpp` change (the host `EndFrame()` call) is not in the review fingerprint, so a later edit there would not re-arm the review gate. Reported by the code-review agent's self-improvement note.
- **Status**: open (partly fixed 2026-12-07: the review fingerprint now covers the Unreal plugin; `Source/Mobile/` and the pre-ship format pass remain)

## What happened

`RA_CPP_GLOBS` in `agent-layer/agents/scripts/core/lib/review-ack.sh` decides which diff content the `.review-ack` / `.review-findings.json` fingerprint covers:

- `Source/Core`
- `Source/Plugins`
- `Source/Standalone`
- `tests`

The clang-format target globs in `scripts/dev/pre-ship.sh` have the same list; the two are kept in sync by comment. First-party C++ under `Source/Mobile/` and `Source/UnrealPlugins/` was in neither (as of 2026-10-06; see Progress). An acked review therefore stays valid after an unreviewed edit to those trees, and pre-ship never formats them.

## Progress

the-unwilling-agentic-bunch#32 (layer 9364ee5, pinned in Smatchet by the agent-layer bump to 9364ee5) added `Source/UnrealPlugins/*/Source/*.cpp` and `*.h` to `RA_CPP_GLOBS`, so the review fingerprint now covers the Unreal plugin's first-party C++. Still open:

- `Source/Mobile/` is still outside the fingerprint.
- The C++ path list in `scripts/dev/pre-ship.sh` (around lines 507-517) still lists only the original four trees, so pre-ship formats neither `Source/Mobile/` nor `Source/UnrealPlugins/`. The fingerprint and the format pass now cover different trees; the layer's comment says to keep the two in sync until pre-ship reuses `RA_CPP_GLOBS`.

## Concrete next action

Add `Source/Mobile/` to `RA_CPP_GLOBS` (excluding any `ThirdParty/` beneath it, using positive pathspecs as the Unreal entries do), and have `scripts/dev/pre-ship.sh` reuse `RA_CPP_GLOBS` for its format targets instead of its own list, which picks up `Source/UnrealPlugins/` and `Source/Mobile/` together. That is one layer PR plus the host `pre-ship.sh` change. Longer term the layer should not hard-code host paths: read the list from `project.config.json`.

Every open branch's fingerprint changes when this lands, so land it between batches and re-record acks on in-flight branches.

Bats coverage: an edit to `Source/Mobile/**.cpp` after a recorded ack re-arms the gate, and an edit under a `ThirdParty/` directory does not.
