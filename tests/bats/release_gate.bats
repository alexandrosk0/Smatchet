#!/usr/bin/env bats
#
# release_gate.bats — release gate R1: release only a proven commit.
#
# System under test: scripts/publish/release-gate.py with the real manifest
# scripts/publish/release-gate.json. The decision is exercised on recorded GitHub
# API data: tests/fixtures/release-gate/develop-6d471bd.json is a develop commit
# whose after-merge run passed in full, develop-ed50607-cancelled.json one whose
# runs were cancelled by the next merge (audit finding 11). Each case below edits
# a copy with jq, so the one thing it changes is visible in the test.
#
# selftest: asserts-failure — most cases assert a refusal; a gate that stopped
# refusing fails them.
#
# Bucket A (CLI). Requires: bash, python3, jq, bats.

SHA=6d471bd9da3f803b969308d8735f41657b63d194
CANCELLED_SHA=ed506076399bc4dd4429f175b16144e24ff29782
NIGHTLIES="sanitizer-nightly monkey-nightly ui-monkey-nightly perf-full fresh-clone-configure-nightly tsan-linux-nightly linear-live-smoke fuzz-smoke"

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    GATE="$REPO_ROOT/scripts/publish/release-gate.py"
    MANIFEST="$REPO_ROOT/scripts/publish/release-gate.json"
    FIX="$REPO_ROOT/tests/fixtures/release-gate"
    W="$BATS_TEST_TMPDIR"
    _with_nightlies "$FIX/develop-6d471bd.json" > "$W/green.json"
    # The fake gh, for the cases that go through `run`.
    mkdir -p "$W/bin" "$W/state"
    printf '#!/usr/bin/env bash\nexec python3 "%s/fake-gh.py" "$@"\n' "$FIX" > "$W/bin/gh"
    chmod +x "$W/bin/gh"
    export FAKE_GH_STATE="$W/state"
    export RELEASE_GATE_GH="$W/bin/gh"
    export RELEASE_GATE_POLL_SECONDS=0 RELEASE_GATE_API_RETRY_SECONDS=0
    unset GITHUB_STEP_SUMMARY GITHUB_ACTOR
}

# Adds a passed nightly run (and its jobs, from the manifest) for every nightly lane. A lane with a
# soak entry gets a release soak: the marker on its title and its proof job among the jobs.
_with_nightlies() {
    jq --arg sha "$SHA" --arg lanes "$NIGHTLIES" --slurpfile m "$MANIFEST" '
      reduce ($lanes | split(" ") | to_entries[]) as $e (.;
        (900000 + $e.key) as $id
        | ($m[0].workflows.required[$e.value + ".yml"].soak.marker // "") as $marker
        | .runs += [{id: $id, path: (".github/workflows/" + $e.value + ".yml"), event: "workflow_dispatch",
                     status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha, html_url: "u",
                     display_title: ($e.value + " " + $marker)}]
        | .jobs[($id | tostring)] = [ $m[0].workflows.required[$e.value + ".yml"].required_jobs[]
                                      | {name: ., status: "completed", conclusion: "success"} ])' "$1"
}

_eval() { run python3 "$GATE" evaluate --manifest "$MANIFEST" --ref v9.9.9 --snapshot "$1"; }
_edit() { jq "$@" "$W/green.json" > "$W/case.json"; }
_ci_run_id() { jq -r '.runs[] | select(.path | endswith("/build-and-test.yml")) | .id' "$W/green.json"; }
_gate_run() { run python3 "$GATE" run --manifest "$MANIFEST" --repo o/r --sha "${GATE_SHA:-$SHA}" --ref v9.9.9 "$@"; }
_posts() { cat "$W/state/posts.log" 2>/dev/null || true; }

# ---------------------------------------------------------------- the decision

@test "a commit whose after-merge run and nightly lanes all passed is proven" {
    _eval "$W/green.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"is proven"* ]]
}

@test "the same commit without its nightly lanes is refused, naming each lane and its command" {
    _eval "$FIX/develop-6d471bd.json"
    [ "$status" -eq 1 ]
    for lane in $NIGHTLIES; do
        [[ "$output" == *"gh workflow run $lane.yml --ref v9.9.9"* ]] || { echo "no hint for $lane"; echo "$output"; false; }
    done
}

@test "a commit whose runs were cancelled by the next merge is refused (finding 11)" {
    _eval "$FIX/develop-ed50607-cancelled.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"build-and-test.yml"*"was cancelled"* ]]
}

@test "a required job skipped by a path filter is refused, with the full_run command" {
    _edit '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Sanitizer (ASAN via MSVC)"*"was skipped"* ]]
    [[ "$output" == *"gh workflow run build-and-test.yml --ref v9.9.9 -f full_run=true"* ]]
}

@test "a required job that is absent from the run is refused" {
    _edit 'del(.jobs[][] | select(.name == "Windows x64 installer smoke"))'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Windows x64 installer smoke"*"did not run"* ]]
}

@test "an optional job may be skipped" {
    _edit '(.jobs[][] | select(.name | startswith("Windows-on-ARM")) | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "a failed job in a run reported as passed is refused" {
    _edit '(.jobs[][] | select(.name == "Bucket-E UI tests (Mesa headless GL)") | .conclusion) = "failure"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"Bucket-E UI tests"* ]]
}

@test "a failed nightly lane is refused" {
    _edit '(.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .conclusion) = "failure"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"monkey-nightly.yml"* ]]
}

@test "a failed workflow that is only checked-if-present is refused" {
    _edit '(.runs[] | select(.path | endswith("/shell-lint.yml")) | .conclusion) = "failure"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"shell-lint.yml"* ]]
}

@test "a checked workflow with no run on the commit does not block" {
    _edit 'del(.runs[] | select(.path | endswith("/lua-mirror-smoke.yml")))'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "a run that has not finished is refused" {
    for state in queued in_progress waiting requested pending; do
        _edit --arg s "$state" '(.runs[] | select(.path | endswith("/perf-full.yml"))) |= (.status = $s | .conclusion = null)'
        _eval "$W/case.json"
        [ "$status" -eq 1 ] || { echo "$state passed"; false; }
        [[ "$output" == *"pending"*"perf-full.yml"* ]]
    done
}

@test "every conclusion other than success is refused" {
    for conclusion in neutral timed_out action_required stale startup_failure failure something_new; do
        _edit --arg c "$conclusion" '(.runs[] | select(.path | endswith("/fuzz-smoke.yml")) | .conclusion) = $c'
        _eval "$W/case.json"
        [ "$status" -eq 1 ] || { echo "$conclusion passed"; false; }
    done
}

@test "a skipped run of a required workflow is not proof" {
    _edit '(.runs[] | select(.path | endswith("/tsan-linux-nightly.yml")) | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"missing"*"tsan-linux-nightly.yml"* ]]
}

@test "a newer run decides: a later pass repairs a cancelled run, a later failure overrides a pass" {
    local id; id="$(_ci_run_id)"
    # Older cancelled push run, newer passed run: proven.
    _edit --arg sha "$SHA" '.runs += [{id: 1, path: ".github/workflows/build-and-test.yml", event: "push",
        status: "completed", conclusion: "cancelled", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # Newer failed dispatch after the passed push run: refused.
    _edit --arg sha "$SHA" --argjson id "$((id + 1))" '.runs += [{id: $id, path: ".github/workflows/build-and-test.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "failure", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    # Newer skipped run: the older pass still stands.
    _edit --arg sha "$SHA" --argjson id "$((id + 1))" '.runs += [{id: $id, path: ".github/workflows/build-and-test.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "skipped", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "a run from an ignored event does not count, in either direction" {
    _edit --arg sha "$SHA" '.runs += [{id: 999999999999, path: ".github/workflows/build-and-test.yml", event: "workflow_run",
        status: "completed", conclusion: "failure", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "a run from an event the manifest does not classify is refused" {
    _edit --arg sha "$SHA" '.runs += [{id: 7, path: ".github/workflows/shell-lint.yml", event: "repository_dispatch",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"unclassified"*"repository_dispatch"* ]]
}

@test "a workflow the manifest does not classify is refused" {
    _edit --arg sha "$SHA" '.runs += [{id: 7, path: ".github/workflows/brand-new.yml", event: "push",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"unclassified"*"brand-new.yml"* ]]
}

@test "an ignored workflow never blocks" {
    _edit --arg sha "$SHA" '.runs += [{id: 7, path: ".github/workflows/release.yml", event: "push",
        status: "in_progress", conclusion: null, run_attempt: 1, head_sha: $sha}]'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "a check from another app or a commit status must have passed" {
    _edit '.check_runs = [{name: "scan", app_slug: "some-app", status: "completed", conclusion: "failure"}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    _edit '.check_runs = [{name: "scan", app_slug: "some-app", status: "in_progress", conclusion: null}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    _edit '.check_runs = [{name: "scan", app_slug: "some-app", status: "completed", conclusion: "neutral"}]'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _edit '.statuses = [{context: "ci/other", state: "failure"}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    _edit '.statuses = [{context: "ci/other", state: "pending"}]'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
}

@test "data the gate cannot read is an error, never a pass" {
    _edit '.runs[0].head_sha = "0000000000000000000000000000000000000000"'
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
    _edit '.runs[0].status = "brand_new_status"'
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
    _edit 'del(.jobs)'
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
    _edit --arg id "$(_ci_run_id)" 'del(.jobs[$id])'
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
    printf 'not json' > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
}

@test "a manifest that would weaken the gate is rejected" {
    local m="$W/manifest.json"
    jq '.workflows.required = {}' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    jq '.workflows.ignored["x.yml"] = {}' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    jq '.workflows.ignored["build-and-test.yml"] = {reason: "no"}' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    jq '.workflows.required["perf-full.yml"].required_jobs = []' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    jq '.counted_events = []' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    jq '.ignored_events += ["push"]' "$MANIFEST" > "$m"
    run python3 "$GATE" evaluate --manifest "$m" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
    run python3 "$GATE" evaluate --manifest "$W/absent.json" --snapshot "$W/green.json"; [ "$status" -eq 3 ]
}

# ---------------------------------------------------------------- reading GitHub

@test "run: a proven commit passes through the API path and starts nothing" {
    export FAKE_GH_PHASES="$W/green.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ -z "$(_posts)" ]
}

@test "run: the listing is read to its last page" {
    jq --arg sha "$SHA" '.runs = ([range(0; 230) | {id: (10 + .), path: ".github/workflows/all-checks-green.yml",
        event: "schedule", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}] + .runs)' \
        "$W/green.json" > "$W/many.json"
    # The same snapshot with one failure, placed after 230 other runs.
    jq '(.runs[] | select(.path | endswith("/perf-full.yml")) | .conclusion) = "failure"' "$W/many.json" > "$W/many-bad.json"
    export FAKE_GH_PHASES="$W/many-bad.json"
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"perf-full.yml"* ]]
}

@test "run: an API failure refuses, and so does a reply that is not JSON" {
    export FAKE_GH_PHASES="$W/green.json"
    FAKE_GH_FAIL_ON="check-runs" _gate_run
    [ "$status" -eq 3 ]
    [[ "$output" == *"refusing"* ]]
    FAKE_GH_GARBAGE_ON="actions/runs" _gate_run
    [ "$status" -eq 3 ]
    RELEASE_GATE_GH="$W/bin/no-such-gh" _gate_run
    [ "$status" -eq 3 ]
}

@test "run: a brief API outage is retried, not turned into a refusal" {
    export FAKE_GH_PHASES="$W/green.json"
    FAKE_GH_FAIL_FIRST=2 _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "run: lanes that never ran are dispatched once against the tag, waited for, and then the commit passes" {
    # Phase 1: no nightly has run and ASAN was skipped. Phase 2: everything is running. Phase 3: all passed.
    jq '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"' "$FIX/develop-6d471bd.json" > "$W/p1.json"
    jq --arg sha "$SHA" '(.runs[] | select(.event == "workflow_dispatch")) |= (.status = "in_progress" | .conclusion = null)
        | .runs += [{id: 999999999999, path: ".github/workflows/build-and-test.yml", event: "workflow_dispatch",
                     status: "queued", conclusion: null, run_attempt: 1, head_sha: $sha}]
        | .jobs["999999999999"] = []' "$W/green.json" > "$W/p2.json"
    jq --arg id "$(_ci_run_id)" --arg sha "$SHA" '.runs += [{id: 999999999999, path: ".github/workflows/build-and-test.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}]
        | .jobs["999999999999"] = .jobs[$id]' "$W/green.json" > "$W/p3.json"
    export FAKE_GH_PHASES="$W/p1.json $W/p2.json $W/p3.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; _posts; false; }
    [ "$(_posts | wc -l)" -eq 9 ] || { _posts; false; }
    [ "$(_posts | grep -c 'ref=v9.9.9')" -eq 9 ]
    _posts | grep -q 'inputs\[full_run\]=true repos/o/r/actions/workflows/build-and-test.yml/dispatches'
    _posts | grep -q 'repos/o/r/actions/workflows/sanitizer-nightly.yml/dispatches'
}

@test "run: a dispatch whose answer was an error is not sent again, and the lane is waited for" {
    # GitHub can accept a request and still answer 502. Sending it again would start a second
    # full run; the gate sends each request once and looks for the run instead.
    jq '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"' "$FIX/develop-6d471bd.json" > "$W/p1.json"
    jq --arg id "$(_ci_run_id)" --arg sha "$SHA" '.runs += [{id: 999999999999, path: ".github/workflows/build-and-test.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}]
        | .jobs["999999999999"] = .jobs[$id]' "$W/green.json" > "$W/p2.json"
    export FAKE_GH_PHASES="$W/p1.json $W/p2.json"
    FAKE_GH_POST_ERRORS=1 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; _posts; false; }
    [ "$(_posts | wc -l)" -eq 9 ] || { _posts; false; }
    [[ "$output" == *"could not confirm that build-and-test.yml was started"* ]]
}

@test "run: a dispatch that failed and started nothing is refused after the grace period" {
    jq '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"' "$FIX/develop-6d471bd.json" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    FAKE_GH_POST_ERRORS=1 RELEASE_GATE_START_GRACE_SECONDS=0 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ "$(_posts | wc -l)" -eq 9 ] || { _posts; false; }
}

@test "run: a lane that could not be started refuses at once, even while another lane is still running" {
    jq '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"
        | (.runs[] | select(.path == ".github/workflows/shell-lint.yml")) |= (.status = "in_progress" | .conclusion = null)' \
        "$FIX/develop-6d471bd.json" > "$W/p1.json"
    grep -q '"in_progress"' "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    FAKE_GH_POST_ERRORS=1 RELEASE_GATE_START_GRACE_SECONDS=0 RELEASE_GATE_POLL_SECONDS=1 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" != *"still waiting after"* ]]
}

@test "run: without --dispatch nothing is started and the commit is refused" {
    export FAKE_GH_PHASES="$FIX/develop-6d471bd.json"
    _gate_run --wait-minutes 5
    [ "$status" -eq 1 ]
    [ -z "$(_posts)" ]
}

@test "run: nothing is started when a check has failed" {
    jq '(.runs[] | select(.path | endswith("/shell-lint.yml")) | .conclusion) = "failure"' "$FIX/develop-6d471bd.json" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ]
    [ -z "$(_posts)" ]
    [[ "$output" == *"Nothing was built, signed or published"* ]]
}

@test "run: a cancelled run is re-run, not dispatched" {
    SHA="$CANCELLED_SHA" _with_nightlies "$FIX/develop-ed50607-cancelled.json" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json" GATE_SHA="$CANCELLED_SHA"
    RELEASE_GATE_START_GRACE_SECONDS=0 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ]
    _posts | grep -q 'repos/o/r/actions/runs/51832403570/rerun'
    [ "$(_posts | grep -c dispatches || true)" -eq 0 ] || { _posts; false; }
    [[ "$output" == *"never appeared"* ]]
}

@test "run: a dispatched lane that leaves the same gap is not dispatched twice" {
    jq '(.jobs[][] | select(.name == "Sanitizer (ASAN via MSVC)") | .conclusion) = "skipped"' "$W/green.json" > "$W/p1.json"
    jq --arg id "$(_ci_run_id)" --arg sha "$SHA" '.runs += [{id: 999999999999, path: ".github/workflows/build-and-test.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha}]
        | .jobs["999999999999"] = .jobs[$id]' "$W/p1.json" > "$W/p2.json"
    export FAKE_GH_PHASES="$W/p1.json $W/p2.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ]
    [ "$(_posts | wc -l)" -eq 1 ] || { _posts; false; }
    [[ "$output" == *"the gap is still there"* ]]
}

@test "run: a lane still running at the deadline is refused" {
    jq '(.runs[] | select(.path | endswith("/perf-full.yml"))) |= (.status = "in_progress" | .conclusion = null)' "$W/green.json" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --dispatch --wait-minutes 0
    [ "$status" -eq 1 ]
    [[ "$output" == *"still waiting"* ]]
}

@test "run: report mode never refuses and never starts anything" {
    export FAKE_GH_PHASES="$FIX/develop-ed50607-cancelled.json" GATE_SHA="$CANCELLED_SHA"
    _gate_run --mode report --dispatch
    [ "$status" -eq 0 ]
    [[ "$output" == *"NOT proven"* ]]
    [ -z "$(_posts)" ]
    FAKE_GH_FAIL_ON="actions/runs" _gate_run --mode report
    [ "$status" -eq 0 ]
    [[ "$output" == *"could not decide"* ]]
}

@test "run: the override passes, starts nothing, and is written to the summary with what it overrode" {
    export FAKE_GH_PHASES="$FIX/develop-ed50607-cancelled.json" GATE_SHA="$CANCELLED_SHA"
    _gate_run --mode override --dispatch --actor some-owner --summary-file "$W/summary.md" \
        --reason $'runner image `windows-2022` is broken;\nsee the incident'
    [ "$status" -eq 0 ]
    [ -z "$(_posts)" ]
    grep -q 'OVERRIDDEN by `allow_unproven_commit`' "$W/summary.md"
    grep -q 'some-owner' "$W/summary.md"
    grep -q 'build-and-test.yml' "$W/summary.md"
    # One line, and a backtick in the reason cannot close the code span it is written in.
    grep -qF "Reason given: \`runner image 'windows-2022' is broken; see the incident\`" "$W/summary.md"
}

@test "run: an override with no reason, a blank one or an overlong one is a usage error and reads nothing" {
    export FAKE_GH_PHASES="$FIX/develop-ed50607-cancelled.json" GATE_SHA="$CANCELLED_SHA"
    _gate_run --mode override --actor some-owner --summary-file "$W/summary.md"
    [ "$status" -eq 2 ]
    [[ "$output" == *"needs --reason"* ]]
    _gate_run --mode override --actor some-owner --summary-file "$W/summary.md" --reason $' \t\n '
    [ "$status" -eq 2 ]
    _gate_run --mode override --actor some-owner --summary-file "$W/summary.md" --reason "$(printf 'x %.0s' $(seq 1 251))"
    [ "$status" -eq 2 ]
    # Words typed into the input by habit are not a reason, and must not switch the gate off.
    for word in true yes no n/a "a reason" unproven-commit-is-fine; do
        _gate_run --mode override --actor some-owner --summary-file "$W/summary.md" "--reason=$word"
        [ "$status" -eq 2 ] || { echo "accepted: $word"; false; }
    done
    # A reason that begins with a dash is still read as the reason.
    _gate_run --mode override --actor some-owner --summary-file "$W/dash.md" "--reason=--broken lane on the runner image"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ ! -s "$W/summary.md" ]
}

@test "run: a short commit id or a malformed repository is a usage error" {
    run python3 "$GATE" run --repo o/r --sha 6d471bd --ref v1
    [ "$status" -eq 2 ]
    run python3 "$GATE" run --repo nope --sha "$SHA" --ref v1
    [ "$status" -eq 2 ]
}

# ---------------------------------------------------------------- tested bits

_assets_case() {
    mkdir -p "$W/a"
    printf 'exe' > "$W/a/Smatchet-setup.exe"; printf 'zip' > "$W/a/Smatchet-portable.zip"
    (cd "$W/a" && sha256sum --binary -- Smatchet-portable.zip Smatchet-setup.exe > SHA256SUMS.txt)
    (cd "$W/a" && for f in Smatchet-portable.zip Smatchet-setup.exe SHA256SUMS.txt; do
        printf '{"name":"%s","digest":"sha256:%s"}\n' "$f" "$(sha256sum "$f" | cut -d' ' -f1)"; done) | jq -s . > "$W/assets.json"
}

@test "assets-match: the draft holds exactly the tested files" {
    _assets_case
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/assets.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "assets-match: a replaced, extra, missing or digest-less asset is refused" {
    _assets_case
    jq '.[1].digest = "sha256:" + ("0" * 64)' "$W/assets.json" > "$W/bad.json"
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/bad.json"
    [ "$status" -eq 1 ]; [[ "$output" == *"differs from the tested file"* ]]
    jq '. + [{name: "extra.zip", digest: "sha256:00"}]' "$W/assets.json" > "$W/bad.json"
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/bad.json"
    [ "$status" -eq 1 ]; [[ "$output" == *"extra.zip"* ]]
    jq 'del(.[0])' "$W/assets.json" > "$W/bad.json"
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/bad.json"
    [ "$status" -eq 1 ]; [[ "$output" == *"is not on the release"* ]]
    jq '.[0].digest = null' "$W/assets.json" > "$W/bad.json"
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/bad.json"
    [ "$status" -eq 1 ]; [[ "$output" == *"no sha256 digest"* ]]
    jq '.[2].digest = "sha256:" + ("1" * 64)' "$W/assets.json" > "$W/bad.json"
    run python3 "$GATE" assets-match --sums "$W/a/SHA256SUMS.txt" --assets "$W/bad.json"
    [ "$status" -eq 1 ]
}

# ---------------------------------------------------------------- proof events, cut-short listings

@test "a pull_request run of the fuzz lane is not proof: its fuzz step cannot fail the job" {
    _edit '(.runs[] | select(.path | endswith("/fuzz-smoke.yml")) | .event) = "pull_request"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"fuzz-smoke.yml"*"no run of this workflow"* ]]
    [[ "$output" == *"gh workflow run fuzz-smoke.yml --ref v9.9.9"* ]]
}

@test "a green pull_request fuzz run does not hide the dispatched run that failed" {
    _edit --arg sha "$SHA" '.runs += [{id: 990001, path: ".github/workflows/fuzz-smoke.yml", event: "pull_request",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha, html_url: "u"}]
      | .jobs["990001"] = [{name: "Fuzz smoke (Linux libFuzzer)", status: "completed", conclusion: "success"}]
      | (.runs[] | select((.path | endswith("/fuzz-smoke.yml")) and .event == "workflow_dispatch") | .conclusion) = "failure"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"fuzz-smoke.yml"* ]]
}

@test "a pull_request run still proves a lane that names no proof events" {
    _edit '(.runs[] | select(.path | endswith("/tsan-linux-nightly.yml")) | .event) = "pull_request"'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "manifest: proof_events must be counted events and carry a reason" {
    jq '.workflows.required["fuzz-smoke.yml"].proof_events = ["workflow_run"]' "$MANIFEST" > "$W/m.json"
    run python3 "$GATE" evaluate --manifest "$W/m.json" --ref v9.9.9 --snapshot "$W/green.json"
    [ "$status" -ne 0 ]
    [[ "$output" == *"not counted"* ]]
    jq 'del(.workflows.required["fuzz-smoke.yml"].proof_events_reason)' "$MANIFEST" > "$W/m.json"
    run python3 "$GATE" evaluate --manifest "$W/m.json" --ref v9.9.9 --snapshot "$W/green.json"
    [ "$status" -ne 0 ]
    [[ "$output" == *"proof_events_reason"* ]]
}

@test "run: a newer pull_request fuzz run does not hide the dispatched run or its jobs" {
    _edit --arg sha "$SHA" '.runs += [{id: 990001, path: ".github/workflows/fuzz-smoke.yml", event: "pull_request",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha, html_url: "u"}]
      | .jobs["990001"] = [{name: "Fuzz smoke (Linux libFuzzer)", status: "completed", conclusion: "success"}]'
    FAKE_GH_PHASES="$W/case.json" _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"is proven"* ]]
}

@test "run: a listing that says there are more results than it served is refused" {
    FAKE_GH_PHASES="$W/green.json" FAKE_GH_TOTAL_COUNT_EXTRA=1 _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"cut short"* ]] || { echo "$output"; false; }
    [[ "$output" != *"is proven"* ]]
}

@test "run: a commit with more runs than GitHub lists is read per counted event" {
    FAKE_GH_PHASES="$W/green.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"is proven"* ]]
}

@test "run: a red lane beyond the cut of the run listing still refuses" {
    # The fake serves the first 15 runs; the nightly lanes are appended, so the last one is past the cut.
    jq '(.runs[-1].conclusion) = "failure"' "$W/green.json" > "$W/case.json"
    FAKE_GH_PHASES="$W/case.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 _gate_run
    [ "$status" -ne 0 ] || { echo "$output"; false; }
    [[ "$output" != *"is proven"* ]]
}

@test "run: an unclassified event beyond the cut of the run listing still refuses" {
    # Appended, so it is past the 15 runs the fake serves: only the counts can show it.
    jq --arg sha "$SHA" '.runs += [{id: 5, path: ".github/workflows/build-and-test.yml", event: "deployment",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha, html_url: "u"}]' "$W/green.json" > "$W/case.json"
    FAKE_GH_PHASES="$W/case.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"are from events the manifest classifies"* ]] || { echo "$output"; false; }
    [[ "$output" != *"is proven"* ]]
}

@test "run: ignored-event runs beyond the cut are counted, not mistaken for unclassified ones" {
    jq --arg sha "$SHA" '.runs += [range(0; 30) | {id: (700 + .), path: ".github/workflows/cr-finding-gate.yml", event: "pull_request_review",
        status: "completed", conclusion: "failure", run_attempt: 1, head_sha: $sha, html_url: "u"}]' "$W/green.json" > "$W/case.json"
    FAKE_GH_PHASES="$W/case.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"is proven"* ]]
}

@test "run: a run of the fuzz lane from an unclassified event refuses, it is not dropped as non-proof" {
    _edit --arg sha "$SHA" '.runs += [{id: 990002, path: ".github/workflows/fuzz-smoke.yml", event: "deployment",
        status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha, html_url: "u"}]'
    FAKE_GH_PHASES="$W/case.json" _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"deployment"* ]] || { echo "$output"; false; }
}

@test "run: a per-event listing that is itself cut short is refused" {
    FAKE_GH_PHASES="$W/green.json" FAKE_GH_RUNS_CAP=5 RELEASE_GATE_LISTING_CAP=5 _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"cut short"* ]] || { echo "$output"; false; }
}

@test "run: a run count that moves while a cut listing is read is never taken as complete" {
    FAKE_GH_PHASES="$W/green.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 FAKE_GH_TOTAL_DRIFT=99 _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"changed during each of 3 readings"* ]] || { echo "$output"; false; }
    [[ "$output" != *"is proven"* ]]
}

@test "run: a run count that settles after one moved reading is read again and decides" {
    FAKE_GH_PHASES="$W/green.json" FAKE_GH_RUNS_CAP=15 RELEASE_GATE_LISTING_CAP=15 FAKE_GH_TOTAL_DRIFT=1 _gate_run
    [ "$status" -ne 0 ]
    [[ "$output" == *"are from events the manifest classifies"* ]] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- R7: the soak

# A second, newer run of a soak lane at nightly size: no marker, proof job skipped.
_nightly_size_run() { # <lane> <id> <conclusion>
    jq --arg sha "$SHA" --arg lane "$1" --argjson id "$2" --arg conclusion "$3" --slurpfile m "$MANIFEST" '
        $m[0].workflows.required[$lane + ".yml"] as $entry
        | .runs += [{id: $id, path: (".github/workflows/" + $lane + ".yml"), event: "schedule", status: "completed",
                     conclusion: $conclusion, run_attempt: 1, head_sha: $sha, html_url: "u", display_title: $lane}]
        | .jobs[($id | tostring)] = [ $entry.required_jobs[]
            | {name: ., status: "completed",
               conclusion: (if . == $entry.soak.proof_job then "skipped" else $conclusion end)} ]'
}

@test "soak: a lane that ran only at nightly size is refused, naming the lane and the release-size command" {
    _edit '(.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .display_title) = "Monkey nightly"
           | (.jobs[][] | select(.name == "Release soak proof (command monkey)") | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"missing"*"monkey-nightly.yml"*"no release soak"* ]] || { echo "$output"; false; }
    [[ "$output" == *"gh workflow run monkey-nightly.yml --ref v9.9.9 -f soak=release"* ]]
    # The other soak lanes are proven and are not named as a problem.
    [[ "$output" != *"| fuzz-smoke.yml"* ]]
}

@test "soak: each soak lane is refused the same way when its run has no marker" {
    for lane in monkey-nightly ui-monkey-nightly fuzz-smoke perf-full; do
        _edit --arg lane "$lane" '(.runs[] | select(.path | endswith("/" + $lane + ".yml")) | .display_title) = "a nightly"'
        _eval "$W/case.json"
        [ "$status" -eq 1 ] || { echo "$lane"; echo "$output"; false; }
        [[ "$output" == *"$lane.yml"*"no release soak"* ]] || { echo "$lane"; echo "$output"; false; }
    done
}

@test "soak: the marker alone is not proof: a marked run whose proof job was skipped is refused" {
    _edit '(.jobs[][] | select(.name == "Release soak proof (UI monkey)") | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"ui-monkey-nightly.yml"*"Release soak proof (UI monkey)"*"was skipped"* ]] || { echo "$output"; false; }
}

@test "soak: a marked run without its proof job in the job list is refused" {
    _edit 'del(.jobs[][] | select(.name == "Release soak proof (fuzz)"))'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"fuzz-smoke.yml"*"Release soak proof (fuzz)"*"did not run"* ]] || { echo "$output"; false; }
}

@test "soak: the proof job alone is not proof: a run without the marker does not count although the job passed" {
    _edit '(.runs[] | select(.path | endswith("/perf-full.yml")) | .display_title) = "Perf full-suite"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"perf-full.yml"*"no release soak"* ]]
}

@test "soak: a run that fell short of the size fails its proof job and is refused as failed" {
    _edit '(.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .conclusion) = "failure"
           | (.jobs[][] | select(.name == "Release soak proof (command monkey)") | .conclusion) = "failure"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"monkey-nightly.yml"* ]]
}

@test "soak: a soak with a finding is refused: the lane job failed, so the proof job never ran" {
    _edit '(.runs[] | select(.path | endswith("/ui-monkey-nightly.yml")) | .conclusion) = "failure"
           | (.jobs[][] | select(.name | startswith("UI monkey nightly")) | .conclusion) = "failure"
           | (.jobs[][] | select(.name == "Release soak proof (UI monkey)") | .conclusion) = "skipped"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"ui-monkey-nightly.yml"* ]]
}

@test "soak: a newer nightly-size run that passed does not replace the soak, and the commit stays proven" {
    _nightly_size_run monkey-nightly 990001 success < "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "soak: a newer nightly-size run that failed is not hidden by the older soak" {
    _nightly_size_run monkey-nightly 990001 failure < "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"monkey-nightly.yml"*"990001"* ]] || { echo "$output"; false; }
}

@test "soak: a failed soak is not repaired by a newer nightly-size pass" {
    _edit '(.runs[] | select(.path | endswith("/fuzz-smoke.yml")) | .conclusion) = "failure"'
    _nightly_size_run fuzz-smoke 990002 success < "$W/case.json" > "$W/case2.json"
    _eval "$W/case2.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"failed"*"fuzz-smoke.yml"*"release soak"* ]] || { echo "$output"; false; }
}

@test "soak: a newer soak decides: it repairs a failed one, and a later failed one overrides a pass" {
    soak_id="$(jq -r '.runs[] | select(.path | endswith("/perf-full.yml")) | .id' "$W/green.json")"
    jq --arg id "$soak_id" --arg sha "$SHA" '.runs += [{id: 990003, path: ".github/workflows/perf-full.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha,
        html_url: "u", display_title: "perf-full [release soak]"}] | .jobs["990003"] = .jobs[$id]' "$W/green.json" > "$W/two.json"
    jq --arg id "$soak_id" '(.runs[] | select(.id == ($id | tonumber)) | .conclusion) = "failure"' "$W/two.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    jq '(.runs[] | select(.id == 990003) | .conclusion) = "failure"' "$W/two.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
}

@test "soak: a soak that is still running is waited for, not judged" {
    _edit '(.runs[] | select(.path | endswith("/fuzz-smoke.yml"))) |= (.status = "in_progress" | .conclusion = null)
           | (.jobs[][] | select(.name == "Release soak proof (fuzz)")) |= (.status = "queued" | .conclusion = null)'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"pending"*"fuzz-smoke.yml"* ]]
    [[ "$output" != *"no release soak"* ]]
}

@test "soak: a pull_request fuzz run with the marker in its title is still not proof" {
    _edit '(.runs[] | select(.path | endswith("/fuzz-smoke.yml")) | .event) = "pull_request"'
    _eval "$W/case.json"
    [ "$status" -eq 1 ]
    [[ "$output" == *"fuzz-smoke.yml"*"no release soak"* ]]
}

@test "soak: a lane without a soak entry is proven by a run of any size" {
    _edit '(.runs[] | select(.path | endswith("/tsan-linux-nightly.yml")) | .display_title) = "anything"'
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "soak manifest: an entry that would let a small run count is rejected" {
    bad() { jq "$1" "$MANIFEST" > "$W/m.json"; run python3 "$GATE" evaluate --manifest "$W/m.json" --snapshot "$W/green.json"; [ "$status" -eq 3 ] || { echo "$1"; echo "$output"; false; }; }
    bad '.workflows.required["monkey-nightly.yml"].soak.minimum = {}'
    bad '.workflows.required["monkey-nightly.yml"].soak.minimum.seeds = 0'
    bad '.workflows.required["monkey-nightly.yml"].soak.minimum.seeds = "3"'
    bad '.workflows.required["monkey-nightly.yml"].soak.minimum.seeds = true'
    bad '.workflows.required["monkey-nightly.yml"].soak.marker = " "'
    bad '.workflows.required["monkey-nightly.yml"].soak.proof_job = "Some other job"'
    bad 'del(.workflows.required["monkey-nightly.yml"].soak.proof_job)'
    bad '.workflows.required["monkey-nightly.yml"].dispatch.inputs = {}'
    bad '.workflows.required["monkey-nightly.yml"].dispatch.inputs.soak = "nightly"'
    bad 'del(.workflows.required["monkey-nightly.yml"].dispatch)'
    bad '.workflows.required["monkey-nightly.yml"].soak.request = {}'
    bad '.workflows.required["monkey-nightly.yml"].soak = "release"'
}

@test "run: a lane with no release soak is dispatched with soak=release, waited for, and then the commit passes" {
    _edit '(.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .display_title) = "Monkey nightly"
           | (.jobs[][] | select(.name == "Release soak proof (command monkey)") | .conclusion) = "skipped"'
    cp "$W/case.json" "$W/p1.json"
    soak_jobs="$(jq -c '[.workflows.required["monkey-nightly.yml"].required_jobs[] | {name: ., status: "completed", conclusion: "success"}]' "$MANIFEST")"
    # Phase 2: the dispatched soak is running, and its proof job is not listed yet.
    jq --arg sha "$SHA" '.runs += [{id: 990010, path: ".github/workflows/monkey-nightly.yml", event: "workflow_dispatch",
        status: "in_progress", conclusion: null, run_attempt: 1, head_sha: $sha, html_url: "u",
        display_title: "Monkey nightly [release soak]"}]
        | .jobs["990010"] = [{name: "Monkey nightly (Linux Clang ASan+UBSan)", status: "in_progress", conclusion: null}]' \
        "$W/p1.json" > "$W/p2.json"
    jq --argjson jobs "$soak_jobs" '(.runs[] | select(.id == 990010)) |= (.status = "completed" | .conclusion = "success")
        | .jobs["990010"] = $jobs' "$W/p2.json" > "$W/p3.json"
    export FAKE_GH_PHASES="$W/p1.json $W/p2.json $W/p3.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; _posts; false; }
    [ "$(_posts | wc -l)" -eq 1 ] || { _posts; false; }
    _posts | grep -q 'inputs\[soak\]=release repos/o/r/actions/workflows/monkey-nightly.yml/dispatches'
}

@test "run: a nightly-size run that lands while the dispatched soak is awaited does not end the wait" {
    # The schedule fires on the same commit right after the gate dispatched the soak: a newer run
    # of the lane exists and it is not the soak. The gate must keep waiting for the marked run.
    _edit '(.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .display_title) = "Monkey nightly"
           | (.jobs[][] | select(.name == "Release soak proof (command monkey)") | .conclusion) = "skipped"'
    cp "$W/case.json" "$W/p1.json"
    _nightly_size_run monkey-nightly 990020 success < "$W/p1.json" > "$W/p2.json"
    soak_jobs="$(jq -c '[.workflows.required["monkey-nightly.yml"].required_jobs[] | {name: ., status: "completed", conclusion: "success"}]' "$MANIFEST")"
    jq --arg sha "$SHA" --argjson jobs "$soak_jobs" '.runs += [{id: 990021, path: ".github/workflows/monkey-nightly.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha,
        html_url: "u", display_title: "Monkey nightly [release soak]"}] | .jobs["990021"] = $jobs' "$W/p2.json" > "$W/p3.json"
    export FAKE_GH_PHASES="$W/p1.json $W/p2.json $W/p3.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; _posts; false; }
    [ "$(_posts | wc -l)" -eq 1 ] || { _posts; false; }
}

@test "run: a dispatched soak that never appears is refused after the grace period, and is not sent twice" {
    _edit '(.runs[] | select(.path | endswith("/perf-full.yml")) | .display_title) = "Perf full-suite"'
    export FAKE_GH_PHASES="$W/case.json"
    RELEASE_GATE_START_GRACE_SECONDS=0 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ "$(_posts | wc -l)" -eq 1 ] || { _posts; false; }
    [[ "$output" == *"never appeared"* ]]
}

# ---------------------------------------------------------------- R7: open findings

_with_issue() { # <title> [author]
    jq --arg title "$1" --arg author "${2:-github-actions[bot]}" '.open_issues += [{number: 3400, title: $title,
        author: $author, updated_at: "2026-12-28T13:22:26Z", html_url: "https://example.invalid/issues/3400"}]' "$W/green.json"
}

@test "findings: an open issue filed by a lane refuses the commit, naming the issue and the two ways out" {
    _with_issue "Sanitizer nightly HARNESS BREAK (the doctest rig reached no verdict, not a sanitizer finding)" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"finding"*"#3400"*"Sanitizer nightly HARNESS BREAK"* ]] || { echo "$output"; false; }
    [[ "$output" == *"gh issue close 3400"* ]]
    [[ "$output" == *"allow_open_findings"* ]]
}

@test "findings: every title prefix the manifest lists blocks" {
    while IFS= read -r prefix; do
        _with_issue "${prefix}something" > "$W/case.json"
        _eval "$W/case.json"
        [ "$status" -eq 1 ] || { echo "$prefix"; echo "$output"; false; }
    done < <(jq -r '.finding_issues.title_prefixes[]' "$MANIFEST")
}

@test "findings: an issue by a person, or by the bot under another title, does not block" {
    _with_issue "Sanitizer nightly failed (MSVC ASan report)" "some-user" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _with_issue "chore: weekly dependency report" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # A prefix in the middle of a title is not a lane's title.
    _with_issue "Re: Sanitizer nightly failed" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "findings: an issue list the gate cannot read is an error, never a pass" {
    jq '.open_issues = "none"' "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
    jq '.open_issues = [{"title": "Monkey nightly found a defect"}]' "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
}

@test "findings manifest: no author or no prefixes is rejected" {
    bad() { jq "$1" "$MANIFEST" > "$W/m.json"; run python3 "$GATE" evaluate --manifest "$W/m.json" --snapshot "$W/green.json"; [ "$status" -eq 3 ] || { echo "$1"; echo "$output"; false; }; }
    bad 'del(.finding_issues)'
    bad '.finding_issues.title_prefixes = []'
    bad '.finding_issues.title_prefixes = [""]'
    bad '.finding_issues.title_prefixes = ["   "]'
    bad '.finding_issues.author = ""'
    bad '.finding_issues.title_prefixes = "Monkey nightly "'
}

@test "run: open issues are read from the API, pull requests and other authors left out, and one refuses at once" {
    _with_issue "Monkey nightly found a defect (ASan+UBSan / command-registry)" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"#3400"* ]]
    [ -z "$(_posts)" ]
    # The same title on a pull request, and on an issue by someone else, is not a lane's finding.
    jq '.open_issues = [{number: 7, title: "Monkey nightly found a defect", author: "github-actions[bot]", pull_request: true},
                        {number: 8, title: "Monkey nightly found a defect", author: "mallory"}]' "$W/green.json" > "$W/p1.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "run: a failed issue listing refuses" {
    export FAKE_GH_PHASES="$W/green.json"
    FAKE_GH_FAIL_ON="/issues" _gate_run
    [ "$status" -eq 3 ]
    FAKE_GH_GARBAGE_ON="/issues" _gate_run
    [ "$status" -eq 3 ]
}

@test "run: allow_open_findings waives the open issue only, and writes who, why and which issue to the summary" {
    _with_issue "TSan Linux nightly failed (race, test or build break on develop)" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --dispatch --wait-minutes 5 --actor some-owner --summary-file "$W/summary.md" \
        --allow-open-findings 'fixed in #3500; the issue is kept open to watch one more `nightly`'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -q 'allow_open_findings' "$W/summary.md"
    grep -q 'some-owner' "$W/summary.md"
    grep -q '#3400' "$W/summary.md"
    grep -qF "the issue is kept open to watch one more 'nightly'" "$W/summary.md"
    # Everything else is still enforced.
    jq '(.runs[] | select(.path | endswith("/perf-full.yml")) | .conclusion) = "failure"' "$W/p1.json" > "$W/p2.json"
    export FAKE_GH_PHASES="$W/p2.json"
    _gate_run --dispatch --wait-minutes 5 --allow-open-findings 'fixed in #3500, the issue stays open for a week'
    [ "$status" -eq 1 ]
    [[ "$output" == *"perf-full.yml"* ]]
}

@test "run: allow_open_findings needs a sentence, like the other override" {
    export FAKE_GH_PHASES="$W/green.json"
    for reason in "true" "yes" "n/a" "x" "$(printf 'x %.0s' $(seq 1 251))"; do
        _gate_run --allow-open-findings "$reason"
        [ "$status" -eq 2 ] || { echo "reason: $reason"; echo "$output"; false; }
    done
    # An empty value is the input left blank: the check stays on.
    _with_issue "Fuzz smoke nightly failed (parser crash on develop)" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --allow-open-findings ""
    [ "$status" -eq 1 ]
}

# ---------------------------------------------------------------- R7: review round 1

@test "soak: a failed soak repaired by a newer one is named in the report, not passed over in silence" {
    soak_id="$(jq -r '.runs[] | select(.path | endswith("/perf-full.yml")) | .id' "$W/green.json")"
    jq --arg id "$soak_id" --arg sha "$SHA" '.runs += [{id: 990003, path: ".github/workflows/perf-full.yml",
        event: "workflow_dispatch", status: "completed", conclusion: "success", run_attempt: 1, head_sha: $sha,
        html_url: "u", display_title: "perf-full [release soak]"}] | .jobs["990003"] = .jobs[$id]
        | (.runs[] | select(.id == ($id | tonumber)) | .conclusion) = "failure"' "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"an earlier release soak of perf-full.yml failed on this commit (run $soak_id)"* ]] || { echo "$output"; false; }
    # No such note on the commit whose soaks all passed first time.
    _eval "$W/green.json"
    [[ "$output" != *"an earlier release soak"* ]]
}

@test "run: a lane whose newest run and newest soak were both cancelled has each re-run, once" {
    soak_id="$(jq -r '.runs[] | select(.path | endswith("/monkey-nightly.yml")) | .id' "$W/green.json")"
    _nightly_size_run monkey-nightly 990500 cancelled < "$W/green.json" \
        | jq --arg id "$soak_id" '(.runs[] | select(.id == ($id | tonumber)) | .conclusion) = "cancelled"' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    RELEASE_GATE_START_GRACE_SECONDS=0 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ]
    [ "$(_posts | grep -c "repos/o/r/actions/runs/990500/rerun")" -eq 1 ] || { _posts; false; }
    [ "$(_posts | grep -c "repos/o/r/actions/runs/$soak_id/rerun")" -eq 1 ] || { _posts; false; }
    [ "$(_posts | wc -l)" -eq 2 ] || { _posts; false; }
    [[ "$output" != *"the gap is still there"* ]] || { echo "$output"; false; }
}

@test "run: a gh call that never answers is cut off and counted as a failed attempt" {
    grep -q 'timeout=API_CALL_SECONDS' "$GATE"
    run python3 - "$GATE" <<'PY'
import importlib.util, subprocess, sys
spec = importlib.util.spec_from_file_location("gate", sys.argv[1])
gate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gate)
def never(*args, **kwargs):
    assert kwargs.get("timeout") == gate.API_CALL_SECONDS
    raise subprocess.TimeoutExpired(args[0], kwargs["timeout"])
gate.subprocess.run = never
gate.time.sleep = lambda seconds: None
try:
    gate.gh_api(["repos/o/r/x"], attempts=2)
except gate.GateError as error:
    print("GateError: %s" % error)
PY
    [ "$status" -eq 0 ]
    [[ "$output" == *"GateError:"*"failed 2 times (no answer within"* ]] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- pinned before R9 (release escapes)

@test "a snapshot key the gate does not know changes no decision" {
    jq '.something_new = [{"number": 1}]' "$W/green.json" > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _with_issue "Monkey nightly found a defect" | jq '.something_new = "x"' > "$W/case.json"
    _eval "$W/case.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
}

@test "findings: a title that carries a workflow command is never printed as one" {
    _with_issue 'Monkey nightly ##[error]stop ##[set-env name=A]b' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --summary-file "$W/summary.md"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"#3400"* ]]
    if grep -nF '##[' <<<"$output"; then false; fi
    if grep -nF '##[' "$W/summary.md"; then false; fi
}

@test "run: an open finding refuses at once: no lane is started and nothing is waited for" {
    # The nightly lanes are missing too; alone they would be dispatched.
    jq --arg t "Fuzz smoke nightly crash" '.open_issues += [{number: 3400, title: $t, author: "github-actions[bot]"}]' \
        "$FIX/develop-6d471bd.json" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"#3400"* ]]
    [ -z "$(_posts)" ]
}

@test "run: report and override modes read the findings waiver and still never refuse" {
    _with_issue "TSan Linux nightly failed" > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --mode report --allow-open-findings 'the finding is fixed and the issue stays open'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"waived"*"#3400"* ]] || { echo "$output"; false; }
    _gate_run --mode override --reason 'the release cannot wait for the proof today'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"finding"*"#3400"* ]] || { echo "$output"; false; }
}
