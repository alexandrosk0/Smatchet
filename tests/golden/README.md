# Golden screenshots — Phase 7 bucket-C verification

Per-channel L∞ ≤ 4 reference PNGs consumed by
[`scripts/dev/test-screenshot-diff.sh`](../../scripts/dev/test-screenshot-diff.sh).

**Format migrated PPM → PNG on 2026-05-17** to cut repo bloat (~40× smaller
post-compression). Bootstrap regenerates as `.png`; any leftover `.ppm` from a
prior clone should be deleted and rebootstrapped.

## File map

| File | Scenario | Captures |
|---|---|---|
| `dock-gap-sentinel.png` | `dock-gap-sentinel` | Standalone main window after dock-builder settle. Regression on any dock-gap leak, shell-chrome shift, theme retune. |
| `command-palette-fuzzy.png` | `command-palette-fuzzy` | Command palette modal opened with the `scenario.` substring filter pre-applied. Regression on palette placement, fuzzy-match highlight, modal chrome. |
| `code-syntax-coloring.png` | `code-syntax-coloring` | Multi-language code blocks (C++ / Python / Lua / Bash / JSON / Plain) rendered via `CodeColorView::DrawColoredCodeBlock`. Regression on per-language keyword/string/comment/number/identifier colouring, the theme syntax palette, or the language-badge layout. |
| `user-info-desktop-unified.png` | `user-info-desktop-unified` | Dockable User Info window at a desktop (1920px) framebuffer with `cfg.VcsFeedLayout="unified"`. Deterministic empty-feed steady state (empty email → instant p4 fail; GitHub config cleared → instant git fail; activity/groups compiled out under the headless spawn). Regression on the wide single-line VCS-row layout, the identity block, or the unified-feed header + radios. |
| `user-info-desktop-separate.png` | `user-info-desktop-separate` | As above at desktop width but `cfg.VcsFeedLayout="separate"` — the Perforce / Git feeds render as two independent collapsible sub-headers. Regression on the separate-layout sub-header split. |
| `user-info-narrow-unified.png` | `user-info-narrow-unified` | User Info window at a narrow (480px) framebuffer so the docked bottom-panel content region drops below `kNarrowLayoutWidthPx` (600) → the stacked two-line narrow-row path. `unified` layout. Regression on the responsive narrow-layout branch. |
| `user-info-narrow-separate.png` | `user-info-narrow-separate` | Narrow framebuffer + `separate` layout — narrow stacked rows under the split Perforce / Git sub-headers. Regression on the narrow × separate combination. |

## Bootstrap protocol

Goldens are GPU-specific (font hinting + driver-noise). Each developer
captures their own goldens on first run; the L∞ ≤ 4 tolerance absorbs the
remaining per-vendor variance.

```bash
# First-time setup OR after intentional UI change:
bash scripts/dev/test-screenshot-diff.sh --bootstrap

# Inspect the captured PNGs (any image viewer works):
explorer tests/golden/        # Windows
xdg-open tests/golden/        # Linux
open tests/golden/            # macOS

# Commit the new goldens so future runs gate against them:
git add tests/golden/*.png
git commit -m "test(phase-7): refresh bucket-C goldens after <reason>"
```

Subsequent runs (no `--bootstrap`) gate against the committed goldens:

```bash
bash scripts/dev/test-screenshot-diff.sh   # Passes when L∞ <= 4 on every scenario.
```

## Tolerance

Per-channel L∞ ≤ 4 (max absolute R/G/B byte delta). Tunable via
`SCREENSHOT_TOLERANCE=<N>` env var. Tighter tolerance catches subtler
regressions but raises false-positive risk on driver-version bumps.

## CI status

**Blocking** (since 2026-12-11). The `Bucket-C screenshot diff (Mesa headless GL)`
job in `.github/workflows/build-and-test.yml` runs the diff under llvmpipe, and
its `Golden diff gate` step (`scripts/dev/check-bucket-c-golden-gate.sh`) reds
the check unless every registered scenario reports `pass` against a CI-native
golden. The diff step itself stays `continue-on-error` only so the verdict table
and capture uploads still run when the gate fails.

It graduated once all 7 goldens were CI-native (`PROVENANCE.tsv`) and the
captures proved deterministic: identical L_inf per scenario on every develop run
from 2026-12-05 to 2026-12-11. While it was advisory, #2629 (search-box
placeholder) and #2639 (facet-chip row) merged intended UI changes without
regenerating and left 6/7 goldens stale until #2711.

## Regenerating after an intentional UI change

A PR that changes pixels a golden covers must regenerate that golden **in the
same PR**, or the gate blocks it. Do not regenerate locally: bucket-C diffs
llvmpipe captures, so the bytes must come from CI.

1. Make the UI change and push the branch.
2. Dispatch `build-and-test.yml` on that branch with `bootstrap_goldens: true`.
   The `Bucket-C golden bootstrap (CI-native, manual)` job uploads
   `ci-native-goldens-<run-id>`.
3. Get a human to review the affected PNGs and approve them
   (`agent-layer/docs/agent-rules/golden-image-approval.md`).
4. Commit only the approved PNGs plus their `PROVENANCE.tsv` rows.

## Adding a new scenario

1. New `Source/Core/{include,src}/Commands/Scenarios/<Name>Scenario.{h,cpp}`
   following the `DockGapSentinelScenario` template.
2. `extern std::unique_ptr<smatchet::cmd::IScenario> Make<Name>Scenario();`
   factory registration in `AppController.cpp::Initialize`.
3. Append the scenario name to the `SCENARIOS` array in
   `scripts/dev/test-screenshot-diff.sh`.
4. Iterate locally with `--bootstrap` if useful, but commit the golden from a CI
   bootstrap run (with its `PROVENANCE.tsv` row): the gate rejects a missing
   golden and a non-CI-native one.
