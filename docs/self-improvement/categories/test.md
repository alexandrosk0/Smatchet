# Agent self-improvement — test

> Format / categories / workflow / priority / triage: see
> [`../AGENT_SELF_IMPROVEMENT.md`](../../../agent-layer/docs/self-improvement/AGENT_SELF_IMPROVEMENT.md) (index + spec).
> Sibling categories: bug · process · tooling · infra · test · security · external-blockers · applied.
> Live entries only. `applied` entries archive immediately to `applied.md`.

<!-- Latest first. Append new entries at the top. -->

- 2026-06-11 · code-review · [test] · P2 — no bucket-E coverage for the Views-editor field-selection lifecycle (the #views-field-uncheck bug class)
  Details: The #1143 fix is pinned by a pure serialize round-trip test, but the lifecycle that CARRIED the bug — seed-on-activate, reseed-on-view-switch, toggle-a-field-in-a->1023-byte-catalog → switch view → switch back → checkbox still checked, and clear-all → Apply persists empty Fields — has no automated coverage (it needed a live interactive repro to find). A bucket-E ImGui Test Engine flow (or a scenario asserting `view.Fields` membership after a toggle+frame advance) would make this class auto-reproducible and guard the set-authority invariant.
  Concrete next action: wire a bucket-E case (`test-authoring` skill): open Views dashboard, mock a near-full field catalog, toggle a late-sorting field, advance frames, assert the checkbox + the persisted set retain it; plus a view-switch non-leak assertion.
  Update 2026-07-12 (bucket-E authored locally): `tests/ui/views_field_selection.test.cpp` covers the reseed/set-authority half via `g_ui` alone — `ReseedDropsStaleAndRestoresViewFields` renders the mobile Views drawer (`drawMobileDrawerViews`, the reseed render path reachable through a single `mobileDrawerOpen` flag, same `d.editingViewId != activeView->Id` guard the desktop dashboard uses), captures the seeded `selectedFieldSet`, then pollutes it with a stale marker + forces a reseed (`editingViewId` off the active id) and asserts `LoadBuffersFromView` CLEARS the marker and restores `selectedFieldSet` to EXACTLY the view's Fields (the #views-field-uncheck locus — the buffer is re-derived from the authoritative view, never a leaked stale entry). Verified locally: `ui_test.run --name=ViewsFieldSelection --spawn` → 1/1. RESIDUAL: the full toggle → **Apply-persist** (`ViewState.UpdateActive` via the "Apply & Sync" button) → switch → switch-back round-trip is NOT driven — it needs the editor's Apply UI flow + distinct-Fields seeding (no ViewState write accessor from a test); the reseed/clear invariant that carried the bug is now guarded.
  Status: open (residual: toggle→Apply-persist→round-trip needs the Apply UI flow; the reseed/set-authority clear invariant is now covered)
  Last-reviewed: 2026-06-11
