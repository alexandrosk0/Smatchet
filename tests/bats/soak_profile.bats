#!/usr/bin/env bats
#
# soak_profile.bats — the release soak's size comes from the manifest, and a run below it fails.
#
# System under test: scripts/publish/soak-profile.py, the proof job of every soak lane
# (release gate R7). release-gate.py accepts a release soak only when that job passed, so a
# `verify` that passes a short run would let an unsoaked commit be released.
#
# selftest: asserts-failure — every short, unmeasured or malformed case asserts a non-zero exit.
#
# Bucket A (CLI). Requires: bash, python3, bats.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    PROFILE="$REPO_ROOT/scripts/publish/soak-profile.py"
    M="$BATS_TEST_TMPDIR/manifest.json"
    cat > "$M" <<'JSON'
{"workflows": {"required": {
  "lane.yml": {"required_jobs": ["Lane"], "soak": {
    "request": {"walks": 12, "steps_per_walk": 999999},
    "minimum": {"walks": 12, "steps": 30000}}},
  "plain.yml": {"required_jobs": ["Plain"]}}}}
JSON
}

_verify() { run python3 "$PROFILE" verify --manifest "$M" --workflow lane.yml "$@"; }

@test "request prints the manifest's sizes as name=value lines" {
    run python3 "$PROFILE" request --manifest "$M" --workflow lane.yml
    [ "$status" -eq 0 ]
    [ "$output" = "steps_per_walk=999999
walks=12" ]
}

@test "the committed manifest serves a request for every soak lane" {
    for lane in monkey-nightly.yml ui-monkey-nightly.yml fuzz-smoke.yml perf-full.yml; do
        run python3 "$PROFILE" request --workflow "$lane"
        [ "$status" -eq 0 ]
        [[ "$output" =~ ^[a-z_]+=[0-9]+ ]]
    done
}

@test "verify passes a run at or above every minimum" {
    _verify --measured walks=12 --measured steps=30000
    [ "$status" -eq 0 ]
    [[ "$output" == *"reached release size"* ]]
    _verify --measured walks=14 --measured steps=99999 --measured extra=1
    [ "$status" -eq 0 ]
}

@test "verify fails a run one below a minimum and names it" {
    _verify --measured walks=11 --measured steps=30000
    [ "$status" -eq 1 ]
    [[ "$output" == *"walks: measured 11, minimum 12"* ]]
    [[ "$output" != *"reached release size"* ]]
}

@test "verify fails when a minimum was not measured at all" {
    _verify --measured walks=12
    [ "$status" -eq 1 ]
    [[ "$output" == *"steps: not measured (minimum 30000)"* ]]
    _verify
    [ "$status" -eq 1 ]
}

@test "verify fails an empty, negative, fractional or non-numeric measurement" {
    for value in "" "-5" "30000.5" "3e9" "many" " 30000" "0x7530"; do
        _verify --measured walks=12 --measured "steps=$value"
        [ "$status" -eq 1 ]
        [[ "$output" == *"steps: the run reported no whole number"* ]]
    done
}

@test "a malformed --measured, or one name given twice, is a usage error" {
    _verify --measured walks
    [ "$status" -eq 2 ]
    _verify --measured walks=12 --measured walks=99 --measured steps=30000
    [ "$status" -eq 2 ]
    [[ "$output" == *"twice"* ]]
}

@test "a workflow with no soak entry, an unknown workflow or an unreadable manifest is exit 2" {
    run python3 "$PROFILE" verify --manifest "$M" --workflow plain.yml --measured walks=12
    [ "$status" -eq 2 ]
    [[ "$output" == *"no soak entry"* ]]
    run python3 "$PROFILE" request --manifest "$M" --workflow nope.yml
    [ "$status" -eq 2 ]
    run python3 "$PROFILE" request --manifest "$BATS_TEST_TMPDIR/absent.json" --workflow lane.yml
    [ "$status" -eq 2 ]
    printf '{broken' > "$M"
    run python3 "$PROFILE" verify --manifest "$M" --workflow lane.yml --measured walks=12
    [ "$status" -eq 2 ]
}

@test "a manifest whose minimum is zero, negative, a string or empty is refused, never passed" {
    for minimum in '{"walks": 0}' '{"walks": -1}' '{"walks": "12"}' '{}' '{"walks": true}' '[]'; do
        printf '{"workflows":{"required":{"lane.yml":{"soak":{"request":{"walks":1},"minimum":%s}}}}}' "$minimum" > "$M"
        run python3 "$PROFILE" verify --manifest "$M" --workflow lane.yml --measured walks=99
        [ "$status" -eq 2 ]
    done
}
