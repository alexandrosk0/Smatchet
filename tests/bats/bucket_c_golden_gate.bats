#!/usr/bin/env bats
# tests/bats/bucket_c_golden_gate.bats
# ----------------------------------------------------------------------------
# Bats tests for scripts/dev/check-bucket-c-golden-gate.sh — the blocking verdict
# of the bucket-C golden diff (graduated from advisory 2026-12-11).
#
# The gate's value is that it fails CLOSED: it must pass only on a clean run with
# one `pass` row per registered scenario against CI-native goldens, and fail on
# every way a red or a hole could look green — a `fail` row, a soft-passed
# auto-`bootstrap` of a missing golden, a missing / duplicate / unknown row, a
# non-ok sentinel, absent inputs, a non-CI-native golden.
#
# The driver and provenance checker are stubbed through the script's env seams so
# the tests never depend on the committed goldens or the real scenario list.
#
# Requires: bash, bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips or fails.
WORK=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    export GATE="$REPO_ROOT/scripts/dev/check-bucket-c-golden-gate.sh"
    WORK="$(mktemp -d)"
    export WORK

    # A three-scenario registry in the driver's real SCENARIOS=( ... ) shape.
    export SMATCHET_SCREENSHOT_DRIVER="$WORK/driver.sh"
    cat > "$SMATCHET_SCREENSHOT_DRIVER" <<'EOF'
#!/usr/bin/env bash
SCENARIOS=(
    "alpha"
    "beta-two"
    "gamma"
)
EOF
    # Provenance stub: passes unless PROVENANCE_RC says otherwise, and records
    # that it was called with --strict.
    export SMATCHET_GOLDEN_PROVENANCE_CHECK="$WORK/provenance.sh"
    cat > "$SMATCHET_GOLDEN_PROVENANCE_CHECK" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$*" > "$WORK/provenance-args"
exit "${PROVENANCE_RC:-0}"
EOF
    export PROVENANCE_RC=0

    STATUS="$WORK/lane-status"
    REPORT="$WORK/report.tsv"
    export STATUS REPORT
    printf 'status=ok passed=6 failed=0\n' > "$STATUS"
    row alpha pass 0 >  "$REPORT"
    row beta-two pass 1 >> "$REPORT"
    row gamma pass 0 >> "$REPORT"
}

teardown() {
    rm -rf "$WORK"
}

# One report row in the driver's exact column layout.
row() {
    printf '%s\t%s\t%s\t4\t2026-12-11\t0\n' "$1" "$2" "$3"
}

@test "clean run: every registered scenario passes -> exit 0" {
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"3/3 scenarios pass"* ]]
    grep -qx -- '--strict' "$WORK/provenance-args"
}

@test "a fail row blocks and names the scenario and its L_inf" {
    printf 'status=fail passed=5 failed=1\n' > "$STATUS"
    { row alpha pass 0; row beta-two fail 240; row gamma pass 0; } > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"beta-two: verdict 'fail' (L_inf 240, tolerance 4)"* ]]
    [[ "$output" == *"golden-image-approval.md"* ]]
}

@test "a fail row blocks even if the sentinel claims ok" {
    { row alpha pass 0; row beta-two fail 95; row gamma pass 0; } > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"beta-two: verdict 'fail'"* ]]
}

@test "an auto-bootstrapped (missing) golden does not satisfy the gate" {
    { row alpha pass 0; row beta-two bootstrap -; row gamma pass 0; } > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"beta-two: verdict 'bootstrap'"* ]]
}

@test "every non-pass verdict token blocks" {
    for v in fail-assert fail-dimension missing-capture spawn-failed; do
        { row alpha "$v" -; row beta-two pass 0; row gamma pass 0; } > "$REPORT"
        run bash "$GATE" "$STATUS" "$REPORT"
        [ "$status" -eq 1 ] || { echo "verdict $v did not block"; return 1; }
        [[ "$output" == *"alpha: verdict '$v'"* ]]
    done
}

@test "a non-ok sentinel blocks even with all rows passing" {
    printf 'status=broken passed=0 failed=3\n' > "$STATUS"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"lane-status is 'broken'"* ]]
}

@test "an empty sentinel blocks" {
    : > "$STATUS"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"lane-status is '<empty>'"* ]]
}

@test "a registered scenario with no row blocks" {
    { row alpha pass 0; row gamma pass 0; } > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"no verdict row for registered scenario 'beta-two'"* ]]
}

@test "an empty report blocks (every scenario is missing)" {
    : > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"no verdict row for registered scenario 'alpha'"* ]]
    [[ "$output" == *"no verdict row for registered scenario 'gamma'"* ]]
}

@test "a duplicate row blocks" {
    row gamma pass 0 >> "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"duplicate report row for 'gamma'"* ]]
}

@test "a row for an unregistered scenario blocks" {
    row delta pass 0 >> "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"unregistered scenario 'delta'"* ]]
}

@test "a last row with no trailing newline is still read" {
    { row alpha pass 0; row beta-two pass 0; printf 'gamma\tfail\t240\t4\t-\t-'; } > "$REPORT"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"gamma: verdict 'fail'"* ]]
}

@test "a non-CI-native golden blocks via provenance --strict" {
    export PROVENANCE_RC=1
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"not CI-native"* ]]
}

@test "missing inputs fail closed with exit 2" {
    run bash "$GATE" "$WORK/nope" "$REPORT"
    [ "$status" -eq 2 ]
    run bash "$GATE" "$STATUS" "$WORK/nope"
    [ "$status" -eq 2 ]
    run bash "$GATE" "$STATUS"
    [ "$status" -eq 2 ]
}

@test "a driver with no SCENARIOS registry fails closed" {
    printf '#!/usr/bin/env bash\necho hi\n' > "$SMATCHET_SCREENSHOT_DRIVER"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 2 ]
    [[ "$output" == *"no SCENARIOS"* ]]
}

@test "the real driver's registry parses to exactly the registered scenarios" {
    unset SMATCHET_SCREENSHOT_DRIVER
    # An independent list, not re-derived with the gate's own parser: a parse bug
    # would otherwise be copied into the expectation and the test would still pass.
    # Update this list together with SCENARIOS in scripts/dev/test-screenshot-diff.sh.
    expected=(dock-gap-sentinel command-palette-fuzzy code-syntax-coloring
              user-info-desktop-unified user-info-desktop-separate
              user-info-narrow-unified user-info-narrow-separate)
    : > "$REPORT"
    for s in "${expected[@]}"; do row "$s" pass 0 >> "$REPORT"; done
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 0 ] || { echo "$output"; return 1; }
    [[ "$output" == *"${#expected[@]}/${#expected[@]} scenarios pass"* ]]
}

@test "registry parse tolerates CRLF, indentation and trailing comments" {
    printf 'SCENARIOS=(\r\n    "alpha" # first\r\n\t"beta-two"\r\n    # a whole comment line\r\n    "gamma"\r\n  )\r\nSCENARIOS_NOT=("zeta")\r\n' \
        > "$SMATCHET_SCREENSHOT_DRIVER"
    run bash "$GATE" "$STATUS" "$REPORT"
    [ "$status" -eq 0 ] || { echo "$output"; return 1; }
    [[ "$output" == *"3/3 scenarios pass"* ]]
}

@test "relative paths resolve against the caller's directory" {
    mkdir -p "$WORK/sub"
    cd "$WORK/sub"
    export SMATCHET_SCREENSHOT_DRIVER="../driver.sh"
    export SMATCHET_GOLDEN_PROVENANCE_CHECK="../provenance.sh"
    run bash "$GATE" ../lane-status ../report.tsv
    [ "$status" -eq 0 ] || { echo "$output"; return 1; }
}

@test "a Windows drive path is treated as absolute, not prefixed with PWD" {
    run bash "$GATE" 'D:\a\Smatchet\Smatchet/build/tmp/bucket-c-lane-status' "$REPORT"
    [ "$status" -eq 2 ]
    [[ "$output" == *'missing or unreadable input: D:\a\Smatchet\Smatchet/build/tmp/bucket-c-lane-status'* ]]
    [[ "$output" != *"$PWD/D:"* ]]
}

@test "the real provenance checker runs from the repo root" {
    unset SMATCHET_GOLDEN_PROVENANCE_CHECK
    cd "$WORK"
    run bash "$GATE" "$STATUS" "$REPORT"
    # The committed goldens are all CI-native, so only a wrong working directory
    # (tests/golden not found) could make the real checker fail here.
    [ "$status" -eq 0 ] || { echo "$output"; return 1; }
}
