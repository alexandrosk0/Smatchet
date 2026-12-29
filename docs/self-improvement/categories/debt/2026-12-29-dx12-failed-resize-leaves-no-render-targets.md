# A failed `ResizeBuffers` leaves the DX12 renderer without render targets

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`Dx12Bootstrap::Resize` (`Source/Standalone/Dx12Bootstrap.cpp`) releases the back buffers before `ResizeBuffers`. When that call fails, the render targets stay null and the next frame uses them.

Found in the review of #3504.

## Proposed change

On failure recreate the targets of the old size, or skip frames until a later resize succeeds, and log the result once. Put the decision in `Dx12GpuWaitPure.h` and test it there.
