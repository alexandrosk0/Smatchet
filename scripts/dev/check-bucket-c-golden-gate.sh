#!/usr/bin/env bash
# check-bucket-c-golden-gate.sh — the BLOCKING verdict of the bucket-C golden diff.
#
# Bucket-C's diff step (scripts/dev/test-screenshot-diff.sh) is continue-on-error so
# the reporting steps after it always run. That mask used to be the whole story: the
# lane was advisory because llvmpipe captures were diffed against per-developer GPU
# goldens (#2099). Every golden is CI-native now (tests/golden/PROVENANCE.tsv) and the
# captures are deterministic (identical L_inf per scenario across every develop run of
# 2026-12-05..11), so a red diff is a real signal — and while it was masked, two
# intended UI changes (#2629, #2639) merged without regenerating and left 6/7 goldens
# stale (tooling 2026-08-06 bucket-c-golden-mask-hides-stale-goldens). This script is
# the gate that step now feeds: it runs as its own unmasked CI step and fails closed.
#
# It passes only when ALL of these hold:
#   1. the lane-status sentinel reads `status=ok`;
#   2. the verdict report holds exactly one row per scenario registered in the
#      driver's SCENARIOS=( ... ) array, and no row for an unregistered name;
#   3. every row's verdict is `pass` — NOT `bootstrap`: in diff mode the driver
#      auto-writes a missing golden and soft-passes it, which must not satisfy a
#      gate (a deleted golden would otherwise turn the lane green);
#   4. every committed golden is CI-native (check-golden-provenance.sh --strict):
#      a locally regenerated golden is diffed against a different rasterizer.
#
# Usage:
#   bash scripts/dev/check-bucket-c-golden-gate.sh <lane-status-file> <golden-report-tsv>
#
# Env (test seams):
#   SMATCHET_SCREENSHOT_DRIVER       driver whose SCENARIOS array is the registry
#                                    (default scripts/dev/test-screenshot-diff.sh)
#   SMATCHET_GOLDEN_PROVENANCE_CHECK provenance checker, run with --strict
#                                    (default scripts/dev/check-golden-provenance.sh)
#
# Exit codes:
#   0 — every scenario passed against a CI-native golden
#   1 — gate failed (a stale golden, a regression, a missing/extra/duplicate row,
#       a non-ok sentinel, or a non-CI-native golden)
#   2 — usage error, or an input file is missing/unreadable (fail-closed)
set -euo pipefail

usage() {
    echo "usage: $(basename "$0") <lane-status-file> <golden-report-tsv>" >&2
    exit 2
}
[ "$#" -eq 2 ] || usage

# Absolute path for a caller-relative argument, resolved BEFORE the cd below so a
# relative path means what the caller meant. A Windows drive path (CI passes
# `${{ github.workspace }}`, i.e. D:\a\...) or a UNC path is already absolute.
abspath() {
    case "$1" in
        /* | [A-Za-z]:[\\/]* | \\\\*) printf '%s\n' "$1" ;;
        *) printf '%s/%s\n' "$PWD" "$1" ;;
    esac
}
STATUS_FILE="$(abspath "$1")"
REPORT_FILE="$(abspath "$2")"
DRIVER="${SMATCHET_SCREENSHOT_DRIVER:+$(abspath "$SMATCHET_SCREENSHOT_DRIVER")}"
PROVENANCE="${SMATCHET_GOLDEN_PROVENANCE_CHECK:+$(abspath "$SMATCHET_GOLDEN_PROVENANCE_CHECK")}"

# The provenance checker reads tests/golden relative to the repo root.
cd "$(dirname "$0")/../.."
DRIVER="${DRIVER:-$PWD/scripts/dev/test-screenshot-diff.sh}"
PROVENANCE="${PROVENANCE:-$PWD/scripts/dev/check-golden-provenance.sh}"

err() { echo "::error::bucket-C golden gate — $*" >&2; }

for f in "$STATUS_FILE" "$REPORT_FILE" "$DRIVER" "$PROVENANCE"; do
    if [ ! -r "$f" ]; then
        err "missing or unreadable input: $f (fail-closed)"
        exit 2
    fi
done

# The registry: the driver's own SCENARIOS=( ... ) array, one quoted name per line.
# Read it from the driver rather than pinning a list here, so a new scenario is
# gated the moment it is registered. Tolerant of CRLF, indentation and trailing
# `# comments`; a malformed registry still fails closed (a name the report lacks).
mapfile -t SCENARIOS < <(awk '
    { sub(/\r$/, "") }
    /^SCENARIOS=\(/      { f = 1; next }
    f && /^[ \t]*\)/    { exit }
    f {
        sub(/#.*/, "")
        gsub(/["\047 \t]/, "")
        if (length($0)) print
    }
' "$DRIVER")
if [ "${#SCENARIOS[@]}" -eq 0 ]; then
    err "found no SCENARIOS=( ... ) registry in $DRIVER (fail-closed)"
    exit 2
fi

fail=0

status="$(sed -n 's/^status=\([a-z]*\).*/\1/p' "$STATUS_FILE")"
if [ "$status" != "ok" ]; then
    err "lane-status is '${status:-<empty>}' ($(head -c 200 "$STATUS_FILE")), expected 'ok'"
    fail=1
fi

declare -A seen=()
declare -A registered=()
for s in "${SCENARIOS[@]}"; do
    registered["$s"]=1
done

while IFS=$'\t' read -r scen verdict linf tol _rest || [ -n "${scen:-}" ]; do
    [ -n "$scen" ] || continue
    if [ -z "${registered[$scen]:-}" ]; then
        err "report row for unregistered scenario '$scen'"
        fail=1
        continue
    fi
    if [ -n "${seen[$scen]:-}" ]; then
        err "duplicate report row for '$scen' (a stale report was appended to?)"
        fail=1
        continue
    fi
    seen["$scen"]=1
    if [ "$verdict" != "pass" ]; then
        err "$scen: verdict '$verdict' (L_inf ${linf:--}, tolerance ${tol:--})"
        fail=1
    fi
done < "$REPORT_FILE"

for s in "${SCENARIOS[@]}"; do
    if [ -z "${seen[$s]:-}" ]; then
        err "no verdict row for registered scenario '$s'"
        fail=1
    fi
done

if ! bash "$PROVENANCE" --strict; then
    err "a committed golden is not CI-native (see the provenance report above)"
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    cat >&2 <<'EOF'
bucket-C golden gate FAILED. A `fail` row is a real pixel change: either a regression
(fix the code) or an intended UI change whose goldens were not regenerated. For the
latter, regenerate on CI per agent-layer/docs/agent-rules/golden-image-approval.md
(dispatch build-and-test.yml with bootstrap_goldens=true, get the PNGs approved by a
human, commit them with tests/golden/PROVENANCE.tsv) in the SAME PR as the UI change.
EOF
    exit 1
fi
echo "bucket-C golden gate: ${#SCENARIOS[@]}/${#SCENARIOS[@]} scenarios pass against CI-native goldens."
exit 0
