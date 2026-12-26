#!/usr/bin/env bats
# tests/bats/bucket_lane_launch_smoke.bats
# ----------------------------------------------------------------------------
# Bats tests for the bucket-lane broken-lane guard in
# scripts/dev/test-screenshot-diff.sh (Gate 2(b) driver-side hard-exit).
#
# Stubs SMATCHET_EXE on PATH-free (via env) so the driver runs without a real
# build. A stub that emits NO valid capture envelope makes every scenario FAIL
# -> Passed:0 Failed:N -> the broken-lane guard must hard-exit 3 + write
# status=broken to the sentinel. A stub that emits a valid envelope + PNG, run
# in --bootstrap mode (which skips the DIFF, so nothing fails on pixels), must
# NOT trip the guard (status=ok). Bootstrap is not unconditionally green: the
# golden-independent assertions still run, and a failed one (the dock-gap pink
# scan) fails the run and reports `fail-assert` — see the mixed-outcome test.
#
# Also exercises the negative-test fixture (build-log-regex lesson): the broken
# case MUST exit nonzero, asserted explicitly so a regression to pass-through is
# caught at authoring time.
#
# Requires: bash, python (the driver's `extract` helper), bats.
# ----------------------------------------------------------------------------

bats_require_minimum_version 1.5.0

# Empty until set: teardown deletes it, also when setup skips or fails.
WORK=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    export DRIVER="$REPO_ROOT/scripts/dev/test-screenshot-diff.sh"
    WORK="$(mktemp -d)"
    export WORK
    export SMATCHET_LANE_STATUS_FILE="$WORK/lane-status"
    # Isolate goldens to a scratch dir so the --bootstrap (live) case never
    # clobbers the committed tests/golden/ PNGs.
    export SMATCHET_GOLDEN_DIR="$WORK/golden"
    mkdir -p "$SMATCHET_GOLDEN_DIR"
    # Skip g++ compile of the diff helper — point at a no-op prebuilt that always
    # reports "within tolerance" (rc 0). The broken case never reaches it (the
    # capture envelope is missing first); the ok case runs in --bootstrap (no diff).
    DIFFBIN="$WORK/diffbin"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$DIFFBIN"
    chmod +x "$DIFFBIN"
    export SCREENSHOT_DIFF_BIN="$DIFFBIN"
}

teardown() {
    rm -rf "$WORK"
}

# Write a stub Smatchet.exe. $1 = mode: "dead" (no envelope, scenarios FAIL) or
# "live" (valid envelope + flushes a PNG so the scenario captures).
write_stub_exe() {
    local mode="$1"
    local exe="$WORK/Smatchet.exe"
    if [ "$mode" = "dead" ]; then
        # Emits nothing useful — captureRequested is absent -> every scenario FAILs.
        printf '#!/usr/bin/env bash\necho "{}"\nexit 0\n' > "$exe"
    else
        # Emits a valid envelope AND writes the captured PNG the driver polls for.
        # The PNG must be a REAL decodable image (1x1 black), not placeholder
        # bytes: the dock-gap-sentinel pink-pixel scan stb_image-loads the
        # capture even in --bootstrap mode.
        cat > "$exe" <<'STUB'
#!/usr/bin/env bash
# Find --screenshotPath=<file> and write a tiny PNG there so the driver's
# non-empty-file poll succeeds; print an envelope with captureRequested:true.
out=""
for a in "$@"; do
    case "$a" in --screenshotPath=*) out="${a#--screenshotPath=}" ;; esac
done
[ -n "$out" ] && base64 -d > "$out" <<'PNG'
iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGNgYGAAAAAEAAH2FzhVAAAAAElFTkSuQmCC
PNG
echo '{"command":"scenario.run","data":{"captureRequested":true}}'
exit 0
STUB
    fi
    chmod +x "$exe"
    export SMATCHET_EXE="$exe"
}

@test "broken lane: Passed==0 && Failed>0 -> exit 3 + status=broken sentinel" {
    write_stub_exe dead
    run bash "$DRIVER"
    [ "$status" -eq 3 ]
    [[ "$output" == *"Passed: 0"* ]]
    [[ "$output" == *"BROKEN"* ]]
    grep -q '^status=broken' "$SMATCHET_LANE_STATUS_FILE"
}

@test "negative-test: the broken lane does NOT silently exit 0" {
    write_stub_exe dead
    run bash "$DRIVER"
    [ "$status" -ne 0 ]
}

@test "healthy lane: Passed>0 (bootstrap) does NOT trip the broken guard" {
    write_stub_exe live
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: "* ]]
    grep -q '^status=ok' "$SMATCHET_LANE_STATUS_FILE"
}

# --- masked-step verdict reporting (tooling 2026-08-06 bucket-c-golden-mask) ---
# The CI step that runs this driver is continue-on-error, so a stale golden used
# to be indistinguishable from a clean run. The driver must therefore emit a
# per-scenario verdict row REGARDLESS of outcome — these pin that the rows exist
# on the failing path (the one the mask swallows) and carry the golden's age.

@test "golden report: a FAILING scenario still emits a verdict row" {
    write_stub_exe dead
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    run bash "$DRIVER"
    [ "$status" -eq 3 ]   # broken lane — the masked case
    [ -s "$SMATCHET_GOLDEN_REPORT_FILE" ]
    # One row per registered scenario, each a non-pass verdict.
    n="$(awk '/^SCENARIOS=\(/{f=1;next} f&&/^\)/{exit} f&&NF{c++} END{print c+0}' "$DRIVER")"
    [ "$(wc -l < "$SMATCHET_GOLDEN_REPORT_FILE")" -eq "$n" ]
    # 6 tab-separated columns: scenario, verdict, linf, tol, mtime, age.
    while IFS=$'\t' read -r scen verdict linf tol mtime age; do
        [ -n "$scen" ]
        [ "$verdict" != "pass" ]
        [ -n "$tol" ]
        [ -n "$age" ]
    done < "$SMATCHET_GOLDEN_REPORT_FILE"
}

@test "golden report: rows date the golden from git, not the filesystem mtime" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    # First --bootstrap run writes the goldens; the second diffs against them
    # (SCREENSHOT_DIFF_BIN is the always-rc0 stub), so rows land as `pass`.
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]

    # Commit the goldens at a KNOWN old date. mtime is "just now" either way, so
    # a row reporting that old date proves the date came from git — the whole
    # point: on a CI runner every file's mtime is the checkout time, which would
    # report a months-old golden as 0 days old.
    git -C "$SMATCHET_GOLDEN_DIR" init -q
    git -C "$SMATCHET_GOLDEN_DIR" config user.email t@example.com
    git -C "$SMATCHET_GOLDEN_DIR" config user.name t
    git -C "$SMATCHET_GOLDEN_DIR" add -A
    GIT_AUTHOR_DATE="2026-01-02T00:00:00Z" GIT_COMMITTER_DATE="2026-01-02T00:00:00Z" \
        git -C "$SMATCHET_GOLDEN_DIR" commit -q -m goldens

    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    [ "$status" -eq 0 ]
    # grep -P is not portable (BSD/busybox); match the literal tab-delimited field.
    grep -q "$(printf '\tpass\t')" "$SMATCHET_GOLDEN_REPORT_FILE"
    while IFS=$'\t' read -r scen verdict linf tol gdate age; do
        [ "$verdict" = "pass" ] || continue
        [ "$gdate" = "2026-01-02" ]   # git's commit date, NOT today's mtime
        [[ "$age" =~ ^[0-9]+$ ]]
        [ "$age" -gt 0 ]
    done < "$SMATCHET_GOLDEN_REPORT_FILE"
}

@test "golden report: a golden rewritten since HEAD reports '-', not the old commit date" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    PINKBIN="$WORK/pinkbin"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$PINKBIN"
    chmod +x "$PINKBIN"
    export PINK_PIXEL_COUNT_BIN="$PINKBIN"
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]

    git -C "$SMATCHET_GOLDEN_DIR" init -q
    git -C "$SMATCHET_GOLDEN_DIR" config user.email t@example.com
    git -C "$SMATCHET_GOLDEN_DIR" config user.name t
    git -C "$SMATCHET_GOLDEN_DIR" add -A
    GIT_AUTHOR_DATE="2026-01-02T00:00:00Z" GIT_COMMITTER_DATE="2026-01-02T00:00:00Z" \
        git -C "$SMATCHET_GOLDEN_DIR" commit -q -m goldens

    # Rewrite one golden so its content no longer matches HEAD. `git log` would
    # still hand back the 2026-01-02 commit — a stale date for bytes that just
    # changed. The row must say '-' instead (CodeRabbit, PR #2023 round 7).
    printf 'rewritten-since-HEAD' >> "$SMATCHET_GOLDEN_DIR/command-palette-fuzzy.png"

    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    rewritten="$(awk -F'\t' '$1=="command-palette-fuzzy"{print $5"|"$6}' "$SMATCHET_GOLDEN_REPORT_FILE")"
    [ "$rewritten" = "-|-" ]
    # An untouched golden still dates normally, so the guard is not over-broad.
    intact="$(awk -F'\t' '$1=="code-syntax-coloring"{print $5}' "$SMATCHET_GOLDEN_REPORT_FILE")"
    [ "$intact" = "2026-01-02" ]
}

@test "golden report: an undatable golden reports '-', never a fresh-looking 0" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    # Goldens exist but live in no git repo — the date is unknowable. It must
    # read '-' rather than falling back to the mtime (which is "now" on every CI
    # checkout and would report every stale golden as brand new).
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]
    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    [ "$status" -eq 0 ]
    while IFS=$'\t' read -r scen verdict linf tol gdate age; do
        [ "$verdict" = "pass" ] || continue
        [ "$gdate" = "-" ]
        [ "$age" = "-" ]
    done < "$SMATCHET_GOLDEN_REPORT_FILE"
}

@test "golden report: unset SMATCHET_GOLDEN_REPORT_FILE writes nothing (opt-in)" {
    write_stub_exe dead
    unset SMATCHET_GOLDEN_REPORT_FILE
    run bash "$DRIVER"
    [ "$status" -eq 3 ]
    [ ! -e "$WORK/golden-report.tsv" ]
}

@test "golden report: a failed NON-diff assertion never reports as pass" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    # Bootstrap the goldens with a PASSING pink stub so the diff run has something
    # to compare against.
    PINKBIN="$WORK/pinkbin"
    printf '#!/usr/bin/env bash\nexit 0\n' > "$PINKBIN"
    chmod +x "$PINKBIN"
    export PINK_PIXEL_COUNT_BIN="$PINKBIN"
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]

    # Now fail ONLY the dock-gap pink scan. The image diff still passes (the diff
    # stub always returns 0), so without propagation the row would read `pass`
    # while the driver counted the scenario failed — the report contradicting the
    # run, which is the failure mode this report exists to prevent.
    printf '#!/usr/bin/env bash\necho "pink pixels: 42"\nexit 1\n' > "$PINKBIN"
    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    [ "$status" -ne 0 ]   # the driver itself must still fail

    verdict="$(awk -F'\t' '$1=="dock-gap-sentinel"{print $2}' "$SMATCHET_GOLDEN_REPORT_FILE")"
    [ -n "$verdict" ]
    [ "$verdict" != "pass" ]
    [ "$verdict" = "fail-assert" ]
    # Scenarios with no failing assertion are unaffected.
    other="$(awk -F'\t' '$1=="command-palette-fuzzy"{print $2}' "$SMATCHET_GOLDEN_REPORT_FILE")"
    [ "$other" = "pass" ]
}

# --- lane-shape invariant: lane-integrity + the golden gate are the teeth -------
# The bucket-C lane has exactly two blocking steps after its diff: lane-integrity
# (dead harness) and the golden diff gate (per-scenario verdicts, graduated from
# advisory 2026-12-11). The diff step itself stays continue-on-error so its
# outcome is read by those two steps rather than ending the job before the
# reports run. Every step after the gate is pure reporting/observability: each
# must be `if: always()` (so the verdict table still renders when the gate reds)
# AND continue-on-error — the Actions bash wrapper runs with -e (a body's
# `set -uo pipefail` does not clear it) and `if-no-files-found: ignore` covers only
# an ABSENT file, so an unmasked mkdir/cp/cat or a transient upload error would red
# the lane after the teeth already passed. Asserted here so the property is
# enforced rather than re-argued in review (CodeRabbit flagged three such steps
# across two rounds on PR #2023).
@test "bucket-C workflow: blocking steps are the widening, lane-integrity and the golden gate" {
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    run python3 - "$REPO_ROOT/.github/workflows/build-and-test.yml" <<'PY'
import sys, yaml
jobs = yaml.safe_load(open(sys.argv[1]))["jobs"]
job = next(j for j in jobs.values() if "Bucket-C screenshot diff" in str(j.get("name", "")))
steps = job["steps"]
names = [str(s.get("name", "")) for s in steps]
teeth = [i for i, n in enumerate(names) if "Lane-integrity" in n]
assert len(teeth) == 1, "expected exactly one lane-integrity step, got %d" % len(teeth)
gates = [i for i, n in enumerate(names) if "Golden diff gate" in n]
assert len(gates) == 1, "expected exactly one golden diff gate step, got %d" % len(gates)
i, g = teeth[0], gates[0]
assert g == i + 1, "the golden gate must directly follow lane-integrity"
for k in (i, g):
    assert not steps[k].get("continue-on-error", False), "%s must keep its teeth" % names[k]
    assert "if" not in steps[k], "%s must not be conditional" % names[k]
assert "check-bucket-c-golden-gate.sh" in str(steps[g].get("run", "")), \
    "the golden gate step must run scripts/dev/check-bucket-c-golden-gate.sh"
bad = [names[k] for k in range(g + 1, len(steps))
       if not steps[k].get("continue-on-error", False) or steps[k].get("if") != "always()"]
assert not bad, "steps after the golden gate must be if: always() + continue-on-error: %s" % bad
# The diff step must stay masked: unmasked, its exit 1 would end the job before
# lane-integrity and the gate read the sentinel and before the reports ran.
diff_step = next(s for s in steps if "Run bucket-C screenshot diff" in str(s.get("name", "")))
assert diff_step.get("continue-on-error", False), \
    "the screenshot-diff step must stay continue-on-error (the gate step carries its verdict)"
assert names.index(str(diff_step.get("name"))) < i, "the diff step must run before lane-integrity"
# Widening must fail closed: a desktop too small for the golden geometry would
# otherwise red every scenario as fail-dimension without naming the cause.
widen = next(s for s in steps if "Widen virtual desktop" in str(s.get("name", "")))
assert not widen.get("continue-on-error", False), "the desktop widening must fail closed"
assert "if" not in widen, "the desktop widening must not be conditional"
body = str(widen.get("run", ""))
for needle in ("-lt 1920", "-lt 1080", "exit 1"):
    assert needle in body, "the widening must check the achieved resolution and fail (%s)" % needle
assert names.index(str(widen.get("name"))) < names.index(str(diff_step.get("name"))), \
    "the widening must run before the screenshot diff"
# The report's own history requirement: dating a golden needs real history.
checkout = next(s for s in steps if "checkout" in str(s.get("uses", "")))
assert checkout.get("with", {}).get("fetch-depth") == 0, "golden dating needs fetch-depth: 0"
print("OK")
PY
    [ "$status" -eq 0 ] || { echo "$output"; return 1; }
    [[ "$output" == *"OK"* ]]
}

@test "sentinel records exact passed/failed counts" {
    write_stub_exe dead
    run bash "$DRIVER"
    # Every registered scenario FAILs on the missing envelope, so the sentinel
    # must record passed=0 and failed==<scenario count>. Derive the expected
    # count from the driver's own SCENARIOS=( ... ) registry rather than pinning
    # a literal (the count grew 3 -> 7 as scenarios were added and the old
    # literal silently rotted); this asserts the exact-count contract drift-proof.
    n="$(awk '/^SCENARIOS=\(/{f=1;next} f&&/^\)/{exit} f&&NF{c++} END{print c+0}' "$DRIVER")"
    [ "$n" -gt 0 ]
    grep -q "^status=broken passed=0 failed=${n}\$" "$SMATCHET_LANE_STATUS_FILE"
}

# --- dimension-mismatch verdict (#2092) -------------------------------------
# A capture that never reached the golden's geometry compares NO pixels — the diff
# helper reports its `linf=-1` dimension-mismatch sentinel. Rolling that into the
# generic `fail` verdict reads as a stale golden and sends the next reader off to
# regenerate goldens, which would pin them to whatever size the runner produced.
# The row must name the distinct defect instead.

@test "golden report: a dimension mismatch reports fail-dimension, not fail" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    # Bootstrap the goldens with the always-clean stub, then swap in a helper that
    # emits the real dimension-mismatch shape: linf=-1 on stdout, non-zero exit.
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]

    printf '#!/usr/bin/env bash\necho "linf=-1 w=1028 h=749"\nexit 1\n' > "$WORK/dimbin"
    chmod +x "$WORK/dimbin"
    export SCREENSHOT_DIFF_BIN="$WORK/dimbin"

    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    [ "$status" -ne 0 ]
    [ -s "$SMATCHET_GOLDEN_REPORT_FILE" ]
    grep -q "$(printf '\tfail-dimension\t')" "$SMATCHET_GOLDEN_REPORT_FILE"
    # No row may claim the generic pixel-regression verdict on this run.
    run ! grep -q "$(printf '\tfail\t')" "$SMATCHET_GOLDEN_REPORT_FILE"
    # The sentinel L_inf rides along so the summary can show why nothing compared.
    while IFS=$'\t' read -r scen verdict linf tol mtime age; do
        [ "$verdict" = "fail-dimension" ] || continue
        [ "$linf" = "-1" ]
    done < "$SMATCHET_GOLDEN_REPORT_FILE"
}

@test "golden report: a real pixel regression still reports plain fail" {
    write_stub_exe live
    export SMATCHET_GOLDEN_REPORT_FILE="$WORK/golden-report.tsv"
    run bash "$DRIVER" --bootstrap
    [ "$status" -eq 0 ]

    # Over-tolerance pixel delta: a real L_inf, non-zero exit. Must NOT be
    # reclassified as a dimension mismatch — the two verdicts route to opposite
    # remedies (regenerate the golden vs fix the capture geometry).
    printf '#!/usr/bin/env bash\necho "linf=81 w=1920 h=1009"\nexit 1\n' > "$WORK/pixbin"
    chmod +x "$WORK/pixbin"
    export SCREENSHOT_DIFF_BIN="$WORK/pixbin"

    : > "$SMATCHET_GOLDEN_REPORT_FILE"
    run bash "$DRIVER"
    [ "$status" -ne 0 ]
    grep -q "$(printf '\tfail\t')" "$SMATCHET_GOLDEN_REPORT_FILE"
    ! grep -q "fail-dimension" "$SMATCHET_GOLDEN_REPORT_FILE"
}
