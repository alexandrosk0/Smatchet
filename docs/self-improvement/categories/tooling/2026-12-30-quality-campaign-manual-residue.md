# Three checks in the first-party quality campaign have no automated lane

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-30
- **Observed on**: writing `docs/plans/active/first-party-quality-campaign.md` (§ Verification, Manual residue)
- **Status**: open

## What happened

The campaign plan names three verification steps that no CI lane can run today:

1. The Unreal editor run of the C-boundary exception guard and the staged host unwinder (slices 1-D and 1-M). The plugin has no test target (`TST-21` in `docs/audits/FIRST_PARTY_AUDIT_2026-12.md`).
2. The findings marked VERIFY-ON-TARGET for Android and for the crash handler (`PLT-02`, `PLT-05`, `PLT-11`, `PLT-12`, `PLT-13`). They need a device or an out-of-process crash test before any fix.
3. The visual check of the font pickers (slice 1-Q) and of the DPI setting in the new application manifest (slice 1-A). In autonomous mode this is a captured screenshot listed as not checked by a human.

## Concrete next action

Slice 4-C of the plan removes items 1 and 2: extract the Unreal input mapping and command bridge to plain C++ tested on Linux, add an out-of-process crash-handler test and a JNI bridge test on the emulator lane. For item 3, add a bucket-E scenario that opens both font pickers and asserts every offered font resolves. Close this entry when each of the three has a lane, or name the lane that cannot exist and why.
