# The ImGui DX12 backend waits without a limit for a texture upload

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`ImGui_ImplDX12_UpdateTexture` (vendored `backends/imgui_impl_dx12.cpp`, pinned commit) signals its own fence and waits `INFINITE` for it. Since #3504 the standalone app does texture work only on an idle GPU, but a GPU that stops during the upload itself still blocks the UI thread for good. The Unreal host uses the same backend.

Found in the review of #3504.

## Proposed change

Carry a patch that bounds the wait and keeps the upload buffer until the fence value is reached, and offer it upstream.
