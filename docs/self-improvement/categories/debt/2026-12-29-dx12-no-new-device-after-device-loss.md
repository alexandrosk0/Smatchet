# The standalone app does not create a new DX12 device after a device loss

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

A driver update or reset removes the device. `Dx12Bootstrap` then logs it once and skips every frame: the picture freezes, input still reaches the UI, and only a restart brings the picture back. The app still closes.

Found in the review of #3504.

## Proposed change

Rebuild the device, swap chain, ImGui backend and textures after a loss, with a limit on attempts; until then show the user a native message that a restart is needed.
