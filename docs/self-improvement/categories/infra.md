# Agent self-improvement — infra

> Format / categories / workflow / priority / triage: see
> [`../AGENT_SELF_IMPROVEMENT.md`](../../../agent-layer/docs/self-improvement/AGENT_SELF_IMPROVEMENT.md) (index + spec).
> Sibling categories: bug · process · tooling · infra · test · security · external-blockers · applied.
> Live entries only. `applied` entries archive immediately to `applied.md`.

<!-- Latest first. Append new entries at the top. -->

- 2026-05-17 · code-review · [infra] · P3 — `ImGuiListClipper` in `DrawHistoryArea` for long assistant histories
  Details: originally `SmatchetAiAssistantUi.cpp` rendered every `AiMessage` via `TextWrapped` per frame. The tree has since grown an off-screen cull (`TryCullHistoryTurn` — `IsRectVisible` against the measured-height cache emits a `Dummy` for off-screen finalised turns), which delivers most of the ListClipper win. 2026-07-08 partial slice (cpp-cleanups campaign): an index-keyed body-hash cache (`s_messageHashCache`, reset on history-size change) removed the remaining O(body bytes) re-hash per culled turn per frame, and `GetOrBuildPlanForMessage` now takes the caller's precomputed key. Remaining: the per-turn loop still iterates all N turns each frame (Y-cache write + map lookup + `IsRectVisible` per turn); a true `ImGuiListClipper`/cumulative-offset skip would remove even that, but variable-height rows + the scroll-to-pinned latch + first-render height measurement make it a render-verified change (CI Mesa lanes / AiChatHistoryRenderScenario only).
  Concrete next action: if the `ai_chat.history.draw` scope ever shows the residual per-turn iteration cost at large seeds, convert the loop to a cumulative-offset skip using the existing height + Y caches (clipper-equivalent); verify via `ai-chat-history-render` with `seed` >= 1000 on the perf lanes.
  Status: open (partial — hash-cache slice landed 2026-07-08; loop-skip conversion remains)
  Last-reviewed: 2026-12-22 (not re-measured; the trigger is a visible cost in `ai_chat.history.draw` at a large seed, and the loop change then needs a human look at the rendered history)

- 2026-05-16 · unreal-bridge · [infra] · P2 — DX12 backbuffer readback for screenshot diff (Phase 7 bucket C)
  Details: Phase 7 (`test-phase-7-screenshot-diff`) ships PNG capture (`boot_detail::WriteCapturePng`, `stbi_write_png`) fed by `glReadPixels(GL_FRONT, GL_RGBA, ...)` in `Source/Standalone/main.cpp`. The `debug.window.screenshot` flag pair (`UiDrawSession::requestScreenshot{,Path}`) flips on both Standalone and DX12 builds but DX12 never consumes it — Unreal owns the swap chain and has no equivalent backbuffer-readback path wired in `SmatchetCore_DX12`. Bucket-C verification therefore covers Standalone-only.
  Concrete next action: add a DX12-side equivalent in `Source/UnrealPlugins/SmatchetImGuiPlugin/` (or wherever the swap-chain present hook lives) — `ID3D12GraphicsCommandList::CopyResource` from the backbuffer to a readback heap, then hand the rows to the same PNG writer Standalone uses. Estimated cost ~4-6 h (DX12 resource-state transitions are fiddly). Until then, Phase 7 gates only run on Standalone — Unreal-shipped builds skip bucket-C without notice.
  Re-scoped 2026-10-04 (backlog-sweep-2026-10): Standalone DX12 readback has landed (Source/Standalone/Dx12Bootstrap.cpp: D3D12_HEAP_TYPE_READBACK heap + CopyTextureRegion). Only the Unreal-plugin path remains (no readback under Source/UnrealPlugins); Windows + Unreal only.
  Status: open
  Last-reviewed: 2026-12-22 (needs a human: a Windows machine with Unreal; no cloud session can build or run the plugin)

- 2026-06-07 · orchestrator · [infra] · P2 — `strict-off residual`: with strict=false and no merge queue, the concurrent-PR gate-vs-violation class has NO structural mitigation (accepted risk, watch entry)
  Details: #920/#950 turned off require-branches-up-to-date (merge on own-head green; post-merge CI as backstop). The 2026-06-03 postmortem proved post-merge CI does NOT close the concurrent-PR class — a red post-merge develop run blocks nothing. So gate-in-PR-A + violation-in-concurrent-PR-B (both green alone) can dirty develop again. Accepted because solo-dev cadence keeps the window small and the class recurred once in ~3 weeks; the alternatives (strict rebase-everything, merge queue) cost more than the class burns. (CR sweep CR-950-2.)
  Concrete next action: none now — WATCH. Revisit triggers: (a) a second occurrence of the class (then prefer a develop-cron that runs the full doc-validation + delta-lint suite on every merge commit and auto-opens a heal PR on red), (b) repo moves under an org → enable the GitHub merge queue (the 4 hosting workflows already carry `merge_group` triggers).
  Status: open
  Last-reviewed: 2026-12-22 (watch entry: no second occurrence is recorded in `postmortems.md`)
