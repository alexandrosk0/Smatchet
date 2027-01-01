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
    # R9: a tree whose ledger of release escapes is empty, so that the cases about lanes and
    # findings do not depend on what the real ledger holds. The escape cases fill it.
    TREE="$W/tree"
    mkdir -p "$TREE/tests/release-escapes"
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

_eval() { run python3 "$GATE" evaluate --manifest "$MANIFEST" --tree "$TREE" --ref v9.9.9 --snapshot "$1"; }
_edit() { jq "$@" "$W/green.json" > "$W/case.json"; }
_ci_run_id() { jq -r '.runs[] | select(.path | endswith("/build-and-test.yml")) | .id' "$W/green.json"; }
_gate_run() { run python3 "$GATE" run --manifest "$MANIFEST" --tree "$TREE" --repo o/r --sha "${GATE_SHA:-$SHA}" --ref v9.9.9 "$@"; }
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
    jq 'del(.open_issues)' "$W/green.json" > "$W/case.json" # not the same as "none open"
    _eval "$W/case.json"
    [ "$status" -eq 3 ]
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
        --allow-open-findings 'fixed in #3500; #3400 is kept open to watch one more `nightly`'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -q 'allow_open_findings' "$W/summary.md"
    grep -q 'some-owner' "$W/summary.md"
    grep -q '#3400' "$W/summary.md"
    grep -qF "#3400 is kept open to watch one more 'nightly'" "$W/summary.md"
    # Everything else is still enforced.
    jq '(.runs[] | select(.path | endswith("/perf-full.yml")) | .conclusion) = "failure"' "$W/p1.json" > "$W/p2.json"
    export FAKE_GH_PHASES="$W/p2.json"
    _gate_run --dispatch --wait-minutes 5 --allow-open-findings 'fixed in #3500, #3400 stays open for a week'
    [ "$status" -eq 1 ]
    [[ "$output" == *"perf-full.yml"* ]]
}

@test "run: allow_open_findings waives only the issues its reason names" {
    _with_issue "Monkey nightly found a defect" | jq '.open_issues += [.open_issues[0] + {number: 34000}]' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    # Neither: `#340` and `#34000` are other issues than #3400.
    _gate_run --allow-open-findings 'the crash is in the test harness, see #340'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" != *"WAIVED"* ]]
    [[ "$output" == *"names the issue as #3400"* ]] || { echo "$output"; false; }
    # One of the two: the other still refuses.
    _gate_run --allow-open-findings 'the crash of #3400 is in the test harness'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"WAIVED"* ]]
    [[ "$output" == *"names the issue as #34000"* ]]
    [[ "$output" != *"names the issue as #3400"[!0]* ]]
    _gate_run --allow-open-findings 'the crash of #3400 and #34000 is in the test harness'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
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
    _gate_run --mode report --allow-open-findings 'the finding #3400 is fixed and the issue stays open'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"waived"*"#3400"* ]] || { echo "$output"; false; }
    _gate_run --mode override --reason 'the release cannot wait for the proof today'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"finding"*"#3400"* ]] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- R9: release escapes

# The green snapshot with two public releases (and a draft), one open issue and one closed issue.
# Arguments: jq filters applied on top.
_escapes() {
    jq '.releases = [{tag_name: "v1.3.0", draft: false, prerelease: true}, {tag_name: "v1.2.3", draft: false},
                     {tag_name: "v2.0.0", draft: true}, {tag_name: "nightly", draft: false}]
        | .open_issues += [{number: 41, title: "Crash on start in 1.2.3", body: "", labels: ["bug"], author: "a-user",
                            html_url: "https://example.invalid/o/r/issues/41"}]
        | .closed_issues = [{number: 42, title: "Layout lost", body: "Seen with v1.3.0 on Windows.", labels: [],
                             author: "a-user", state_reason: "completed", closed_at: "2026-12-01T00:00:00Z",
                             html_url: "https://example.invalid/o/r/issues/42"}]' "$W/green.json" | jq "${1:-.}"
}
# Writes a record into the stand-in tree. <issue> <state> [jq filter]
_ledger() {
    jq -n --argjson issue "$1" --arg state "$2" '{schema: 1, issue: $issue, versions: ["1.2.3"], state: $state,
        what_escaped: "The build crashes on start.", root_cause: "not established", gate: "R2", gate_existed: true}
        | if $state == "open" then .reason = "The fix is not merged yet."
          elif $state == "closed" then .tests = [{kind: "bats", path: "tests/bats/pkg.bats", name: "starts"}]
          else .reason = "It cannot be driven from a test." | .owner = "some-owner" | .decided = "2026-12-30" end' \
        | jq "${3:-.}" > "$TREE/tests/release-escapes/$1.json"
}
# What a closed record's bats test needs in the tree to be proven.
_tree_test() {
    mkdir -p "$TREE/tests/bats" "$TREE/scripts/dev" "$TREE/scripts/publish" "$TREE/.github/workflows"
    cp "$MANIFEST" "$TREE/scripts/publish/release-gate.json"
    printf "CI_SKIP_RE='(test-docs)'\n" > "$TREE/scripts/dev/test-all.sh"
    printf 'BATS_FILE="tests/bats/pkg.bats"\n' > "$TREE/scripts/dev/test-pkg-bats.sh"
    printf '%s "starts" {\n    true\n}\n' '@test' > "$TREE/tests/bats/pkg.bats"
    printf 'jobs:\n  a:\n    name: Agentic self-tests (bats)\n    steps:\n      - name: all\n        run: bash scripts/dev/run-selftests-parallel.sh\n' \
        > "$TREE/.github/workflows/agentic-selftests.yml"
}

@test "escapes: an issue that names a released version and has no record refuses at once, open or closed" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    # The nightly lanes of this snapshot passed; take them away so that something could be dispatched.
    _escapes | jq '.runs |= map(select(.id < 900000))' > "$W/p1.json"
    _gate_run --dispatch --wait-minutes 5 --summary-file "$W/summary.md"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ -z "$(_posts)" ]
    [[ "$output" == *"| escape | issue #41 |"*"names the released version 1.2.3, is open, and has no record tests/release-escapes/41.json"* ]] || { echo "$output"; false; }
    [[ "$output" == *"| escape | issue #42 |"*"names the released version 1.3.0, is closed as completed, and has no record tests/release-escapes/42.json"* ]] || { echo "$output"; false; }
    [[ "$output" == *"allow_owed_escapes"* ]]
    [[ "$output" == *'- issue #41: `Crash on start in 1.2.3`'* ]] || { echo "$output"; false; }
    grep -qF 'SIGNING.md, "Release escapes"' "$W/summary.md"
}

@test "escapes: a record settles the issue, and an open record refuses whatever GitHub says" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _ledger 41 no-test-possible
    _ledger 42 not-an-escape
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # Both decisions are a person's and are shown each time.
    [[ "$output" == *"Records without a proven test or an established cause (2)"*"#41 (1.2.3): no-test-possible"*"Decided by some-owner on 2026-12-30"* ]] || { echo "$output"; false; }
    _ledger 42 open
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"| escape | issue #42 |  | the record tests/release-escapes/42.json is open"* ]] || { echo "$output"; false; }
    [[ "$output" == *'- issue #42: `The fix is not merged yet.`'* ]] || { echo "$output"; false; }
    # Without the network: the saved snapshot holds no report, the open record still refuses.
    _eval "$W/green.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"42.json is open"* ]]
}

@test "escapes: what does not count: a pull request, an excluded label, a draft's version, the tag under release, an old or unplanned close" {
    _escapes '.open_issues = [{number: 51, title: "Crash in 1.2.3", body: "", labels: [], author: "u", pull_request: true},
                              {number: 52, title: "Please add export in 1.2.3", body: "", labels: ["enhancement"], author: "u"},
                              {number: 53, title: "Crash in 2.0.0", body: "", labels: [], author: "u"},
                              {number: 54, title: "Crash in 9.9.9", body: "v9.9.9", labels: [], author: "u"},
                              {number: 55, title: "Crash in 11.2.3 and 1.2.30 and 1.2", body: "", labels: [], author: "u"}]
              | .closed_issues = [{number: 56, title: "Crash in 1.2.3", body: "", labels: [], author: "u", state_reason: "not_planned", closed_at: "2026-12-01T00:00:00Z"},
                                  {number: 57, title: "Crash in 1.2.3", body: "", labels: [], author: "u", state_reason: "duplicate", closed_at: "2026-12-01T00:00:00Z"},
                                  {number: 58, title: "Crash in 1.2.3", body: "", labels: [], author: "u", state_reason: "completed", closed_at: "2026-08-01T00:00:00Z"}]' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"Closed as not planned or as a duplicate, so not counted (2): #56, #57."* ]] || { echo "$output"; false; }
    # Each of them counts once the one thing is changed. A close without a reason is a close as completed.
    one() { _escapes "$1" > "$W/p1.json"; _gate_run; [ "$status" -eq 1 ] || { echo "$1"; echo "$output"; false; }; [[ "$output" == *"issue #$2 "* ]] || { echo "$output"; false; }; }
    one '.open_issues = [{number: 52, title: "Please add export in 1.2.3", body: "", labels: ["bug"], author: "u"}] | .closed_issues = []' 52
    one '.open_issues = [{number: 54, title: "x", body: "since v1.3.0", labels: [], author: "u"}] | .closed_issues = []' 54
    one '.open_issues = [] | .closed_issues = [{number: 56, title: "Crash in 1.2.3", body: "", labels: [], author: "u", closed_at: "2026-12-01T00:00:00Z"}]' 56
    one '.open_issues = [] | .closed_issues = [{number: 58, title: "Crash in 1.2.3", body: "", labels: [], author: "u", state_reason: "completed", closed_at: "2026-08-05T18:34:23Z"}]' 58
    one '.open_issues = [] | .closed_issues = [{number: 59, title: "Crash in 1.2.3", body: "", labels: [], author: "u", state_reason: "reopened"}]' 59
}

@test "escapes: a version that left a fixture set still counts when its release is gone from the list" {
    _escapes '.releases = [] | .closed_issues = []' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    mkdir -p "$TREE/tests/fixtures/releases/v1.2.3" "$TREE/tests/fixtures/releases/_capture-input"
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"issue #41 "* ]]
}

@test "escapes: allow_owed_escapes waives what it names, writes who and why, and nothing else" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _ledger 43 open
    _gate_run --actor some-owner --summary-file "$W/summary.md" \
        --allow-owed-escapes 'The fix release cannot wait: #41 and #42 are fixed, #43 gets its test next week.'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -qF 'Owed release escapes WAIVED by `allow_owed_escapes`' "$W/summary.md"
    grep -q 'some-owner' "$W/summary.md"
    grep -qF 'Release escapes that were waived and did not block:' "$W/summary.md"
    grep -qF -- '- issue #43: the record tests/release-escapes/43.json is open' "$W/summary.md"
    # A reason that leaves one out covers none: #4 inside #41 is not a name, and #43 is missing.
    _gate_run --allow-owed-escapes 'The fix release cannot wait for #41 and #42 and #4.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"allow_owed_escapes does not name every owed issue: #43 is missing"* ]] || { echo "$output"; false; }
    # Nothing was waived, so the run does not say that anything was.
    if grep -F 'Owed release escapes WAIVED' <<<"$output"; then false; fi
    [[ "$output" == *"| escape | issue #41 |"* ]]
    # It waives the escapes only.
    _escapes '(.runs[] | select(.path | endswith("/perf-full.yml")) | .conclusion) = "failure"' > "$W/p1.json"
    _gate_run --allow-owed-escapes 'The fix release cannot wait: #41, #42 and #43 are known.'
    [ "$status" -eq 1 ]
    [[ "$output" == *"perf-full.yml"* ]]
    # Not a sentence: a usage error before anything is read.
    rm -f "$W/state/calls"
    for reason in true 'n/a' '#41' "$(printf 'x %.0s' {1..300})"; do
        _gate_run --allow-owed-escapes "$reason"
        [ "$status" -eq 2 ] || { echo "$reason"; echo "$output"; false; }
    done
    [ ! -e "$W/state/calls" ]
}

@test "escapes: a closed record is proven in the tree under release, and a test that is gone refuses beyond any waiver" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _tree_test
    _ledger 41 closed
    _ledger 42 closed
    # The issue of a closed record is open again: the test did not hold, or a person must say why.
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"| escape | issue #41 |  | is open again and names the released version 1.2.3, while its record tests/release-escapes/41.json is closed"* ]] || { echo "$output"; false; }
    if grep -F 'issue #42' <<<"$output"; then false; fi
    _gate_run --allow-owed-escapes 'The reopened #41 is a question about the fix, not the defect.'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _escapes '.closed_issues += [.open_issues[-1] + {state_reason: "completed", closed_at: "2026-12-02T00:00:00Z"}] | .open_issues |= .[:-1]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    printf '%s "starts at all" {\n    true\n}\n' '@test' > "$TREE/tests/bats/pkg.bats"
    _gate_run --allow-owed-escapes 'The release cannot wait and #41 and #42 are known to me.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'| escape | release escapes |  | tests/release-escapes/41.json: tests/bats/pkg.bats has no case named "starts"'* ]] || { echo "$output"; false; }
    [[ "$output" == *"allow_owed_escapes does not cover this"* ]]
    # What the problem quotes from the record cannot end the table cell or start markup.
    _tree_test
    jq '.tests[0].name = "starts | <b>x</b> [a](https://evil.invalid) ##[error]y"' "$TREE/tests/release-escapes/41.json" > "$W/r.json"
    cp "$W/r.json" "$TREE/tests/release-escapes/41.json"
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'has no case named "starts / (b)x(/b) [a] (https: //evil.invalid) ## [error]y"'* ]] || { echo "$output"; false; }
    _ledger 41 closed
    # A record that cannot be read refuses the same way, and so does a tree without a ledger.
    _tree_test
    printf '{"schema": 1}\n' > "$TREE/tests/release-escapes/42.json"
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"42.json:"* ]]
    rm -r "$TREE/tests/release-escapes"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"the ledger directory tests/release-escapes is missing"* ]]
}

@test "escapes: a private record is owed while it is open, by its name and reference only" {
    _escapes '.open_issues |= .[:-1] | .closed_issues = []' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    jq -n '{schema: 1, visibility: "private", reference: "GHSA-abcd-1234-efgh", state: "open"}' > "$TREE/tests/release-escapes/private-1.json"
    _gate_run
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"| escape | record private-1 |  | the private record tests/release-escapes/private-1.json (GHSA-abcd-1234-efgh) is open: its test is owed"* ]] || { echo "$output"; false; }
    _gate_run --allow-owed-escapes 'The advisory private-11 is not this one, so this does not name it.'
    [ "$status" -eq 1 ]
    [[ "$output" == *"does not name every owed issue: private-1 is missing"* ]] || { echo "$output"; false; }
    _gate_run --allow-owed-escapes 'The fix of private-1 ships in this release and its test follows.'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    jq '.state = "closed" | .owner = "some-owner" | .decided = "2026-12-30"' "$TREE/tests/release-escapes/private-1.json" > "$W/r.json"
    mv "$W/r.json" "$TREE/tests/release-escapes/private-1.json"
    _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"private-1: private (GHSA-abcd-1234-efgh), closed. some-owner vouched for its test on 2026-12-30"* ]] || { echo "$output"; false; }
}

@test "escapes: the findings waiver and the escapes waiver each cover their own, and neither stands in for the other" {
    # Two owed escapes (#41, #42) and two open findings of the lanes (#3400, #3401).
    _escapes '.open_issues += [{number: 3400, title: "Sanitizer nightly failed (ASan)", body: "", labels: [], author: "github-actions[bot]"},
                               {number: 3401, title: "Sanitizer nightly failed (UBSan)", body: "", labels: [], author: "github-actions[bot]"}]' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    local findings='Both sanitizer findings #3400 and #3401 are fixed on this commit.'
    local escapes='The fix release cannot wait: #41 and #42 are fixed in it.'
    _gate_run --allow-open-findings "$findings" --allow-owed-escapes "$escapes"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # The findings waiver leaves one out, the escapes waiver is whole: refused for that finding only.
    _gate_run --allow-open-findings 'The sanitizer finding #3400 is fixed on this commit.' --allow-owed-escapes "$escapes"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"| finding | issue #3401 |"* ]] || { echo "$output"; false; }
    if grep -E '^\| (finding \| issue #3400|escape) ' <<<"$output"; then false; fi
    # The other way round: every finding named, one escape left out.
    _gate_run --allow-open-findings "$findings" --allow-owed-escapes 'The fix release cannot wait: #41 is fixed in it.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"allow_owed_escapes does not name every owed issue: #42 is missing"* ]] || { echo "$output"; false; }
    if grep -E '^\| finding ' <<<"$output"; then false; fi
    # A number named in the other reason does not count.
    _gate_run --allow-open-findings 'The finding #3400 is fixed here, as are #41 and #42 of the ledger.' \
        --allow-owed-escapes 'The fix release cannot wait: #41 and #42, and the finding #3401, are fixed in it.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"| finding | issue #3401 |"* ]] || { echo "$output"; false; }
    _gate_run --allow-open-findings 'The findings #3400 and #3401 are fixed here, as is #42 of the ledger.' \
        --allow-owed-escapes 'The fix release cannot wait: #41 is fixed in it, and #3400 and #3401 as well.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"#42 is missing"* ]] || { echo "$output"; false; }
}

@test "escapes: a scheduled lane's finding is gate R7's, and more owed than a report holds are counted" {
    # Filed by the lanes' author under a lane's title: not a report against the version its log names.
    _escapes '.open_issues = [{number: 71, title: "Sanitizer nightly failed (ASan)", body: "Smatchet 1.2.3 ...", labels: [], author: "github-actions[bot]"}]
              | .closed_issues = [{number: 72, title: "Sanitizer nightly failed (ASan)", body: "1.2.3", labels: [], author: "github-actions[bot]", state_reason: "completed", closed_at: "2026-12-01T00:00:00Z"},
                                  {number: 73, title: "Sanitizer nightly in 1.2.3", body: "", labels: [], author: "a-user", state_reason: "completed", closed_at: "2026-12-01T00:00:00Z"},
                                  {number: 74, title: "Crash in 1.2.3", body: "", labels: [], author: "github-actions[bot]", state_reason: "completed", closed_at: "2026-12-01T00:00:00Z"}]' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --allow-open-findings 'The sanitizer finding #71 is fixed on this commit.'
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    if grep -E 'escape \| issue #7[12] ' <<<"$output"; then false; fi
    [[ "$output" == *"| escape | issue #73 |"*"| escape | issue #74 |"* ]] || { echo "$output"; false; }
    # 130 reports: 100 rows, the rest counted, and the summary stays small.
    _escapes '.open_issues = [range(0; 130) | {number: (. + 1000), title: "Crash in 1.2.3 ::error::x", body: "", labels: [], author: "u"}] | .closed_issues = []' > "$W/p1.json"
    _gate_run --summary-file "$W/summary.md"
    [ "$status" -eq 1 ]
    [ "$(grep -c '^| escape | issue #' "$W/summary.md")" -eq 100 ]
    grep -qF '| escape | release escapes |  | 30 more are owed and not listed here |' "$W/summary.md"
    run python3 "$GATE" escapes --manifest "$MANIFEST" --tree "$TREE" --repo o/r
    [[ "$output" == *"## Release escapes: 130 owed"* ]] || { echo "$output" | sed -n 1,5p; false; }
}

@test "escapes: a title or a record's reason that carries a workflow command or markup is shown inert" {
    _escapes '.open_issues = [{number: 61, title: "::error::1.2.3 ##[error]stop [x](https://example.invalid) <b>b</b> `c` | cell @owner", body: "", labels: [], author: "u"},
                              {number: 62, title: "y ##\u200b[set-env name=A]b in 1.2.3\n::warning::second line", body: "", labels: [], author: "u"}]
              | .closed_issues = []' > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _ledger 63 open '.reason = "Later ##[error]x and ::error::y, see `code`."'
    _gate_run --summary-file "$W/summary.md"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    if grep -nF '##[' <<<"$output"; then false; fi
    if grep -nF '##[' "$W/summary.md"; then false; fi
    if grep -nE '^[[:space:]]*::' <<<"$output"; then false; fi
    if grep -nF 'second line' <<<"$output" | grep -v 'issue #62'; then false; fi
    # The title is in a code span whose fence is longer than its backticks, and not in the table.
    grep -qF -- '- issue #61: `` ::error::1.2.3 ## [error]stop [x](https://example.invalid) <b>b</b> `c` | cell @owner ``' <<<"$output" || { echo "$output"; false; }
    if grep -F '| escape |' <<<"$output" | grep -F 'cell'; then false; fi
}

@test "escapes: a list the gate cannot read refuses, and never passes" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _ledger 41 no-test-possible
    _ledger 42 no-test-possible
    FAKE_GH_FAIL_ON="/releases" _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    FAKE_GH_FAIL_ON="state=closed" _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    FAKE_GH_GARBAGE_ON="state=closed" _gate_run
    [ "$status" -eq 3 ]
    _escapes '.closed_issues += [{number: 44, title: "x", body: "", author: "u", no_labels: true}]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"issue #44 has no label list"* ]]
    _escapes '.closed_issues += [{number: 44, title: "Crash in 1.2.3", body: "", labels: [], author: "u", closed_at: "yesterday"}]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    # An entry that does not say what it is.
    _escapes '.releases += [{tag_name: "v1.1.0"}]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"does not say whether it is a draft"* ]]
    _escapes '.closed_issues[0].state = "open"' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"issue #42 is in the list of closed issues and says it is 'open'"* ]] || { echo "$output"; false; }
    _escapes '.open_issues = [range(0; 5000) | {number: (. + 100), title: "x", body: "", labels: [], author: "u", pull_request: true}]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"more issues and pull requests are open than the gate reads"* ]] || { echo "$output"; false; }
    _escapes > "$W/p1.json"
    # An address that is not an issue's is not printed.
    _escapes '.open_issues[-1].html_url = "https://example.invalid/o/r/issues/41) [click](https://evil.invalid"' > "$W/p1.json"
    rm "$TREE/tests/release-escapes/41.json"
    _gate_run
    [ "$status" -eq 1 ]
    [[ "$output" == *"41.json (no url)"* ]] || { echo "$output"; false; }
    if grep -F 'evil.invalid' <<<"$output"; then false; fi
    _escapes > "$W/p1.json"
    _gate_run
    [[ "$output" == *"41.json (https://example.invalid/o/r/issues/41)"* ]] || { echo "$output"; false; }
    _ledger 41 no-test-possible
    # A closed listing longer than the gate reads refuses and says which date to move.
    _escapes '.closed_issues = [range(0; 5000) | {number: (. + 100), title: "x", body: "", labels: [], author: "u", pull_request: true}]' > "$W/p1.json"
    _gate_run
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"did not end within 50 pages"*"Move that date forward in release-gate.json"* ]] || { echo "$output"; false; }
    _escapes > "$W/p1.json"
    # The closed listing asks from the manifest's date on.
    _escapes > "$W/p1.json"
    FAKE_GH_CALLS_LOG=1 _gate_run
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -qF 'issues?state=closed&since=2026-08-05T18:34:23Z&' "$W/state/calls.log"
    # Open, closed, open again: an issue closed or reopened between two reads is in one of them.
    [ "$(grep -n 'issues?state=' "$W/state/calls.log" | grep -v 'creator=' | sed -E 's/.*state=(open|closed).*page=1$/\1/;t;d' | tr '\n' ' ')" = "open closed open " ] \
        || { grep 'issues?state=' "$W/state/calls.log"; false; }
}

@test "escapes: the issues are read before the wait and once more after it, not at every look" {
    _escapes > "$W/done.json"
    _ledger 41 no-test-possible
    _ledger 42 no-test-possible
    jq '(.runs[] | select(.path | endswith("/perf-full.yml"))) |= (.status = "in_progress" | .conclusion = null)' "$W/done.json" > "$W/running.json"
    export FAKE_GH_PHASES="$W/running.json $W/running.json $W/running.json $W/done.json"
    FAKE_GH_CALLS_LOG=1 _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(grep -c 'state=closed' "$W/state/calls.log")" -eq 2 ] || { grep -c 'state=closed' "$W/state/calls.log"; false; }
    # An escape reported while the lanes ran refuses the commit that would otherwise have passed.
    rm -r "$W/state"; mkdir -p "$W/state"
    jq '.open_issues += [{number: 45, title: "Data loss in 1.2.3", body: "", labels: [], author: "u"}]' "$W/done.json" > "$W/late.json"
    export FAKE_GH_PHASES="$W/running.json $W/running.json $W/late.json"
    _gate_run --dispatch --wait-minutes 5
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"issue #45 "* ]]
}

@test "escapes: report and override modes show what is owed and never refuse" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    _gate_run --mode report
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"| escape | issue #41 |"* ]] || { echo "$output"; false; }
    _gate_run --mode override --reason 'the release cannot wait for the proof today'
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"| escape | issue #42 |"* ]]
    _gate_run --mode report --allow-owed-escapes 'Both #41 and #42 are fixed in this release.'
    [ "$status" -eq 0 ]
    [[ "$output" == *"Owed release escapes WAIVED"* ]] || { echo "$output"; false; }
}

@test "escapes command: lists what is owed without a commit, and changes nothing" {
    _escapes > "$W/p1.json"
    export FAKE_GH_PHASES="$W/p1.json"
    run python3 "$GATE" escapes --manifest "$MANIFEST" --tree "$TREE" --repo o/r
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"## Release escapes: 2 owed"*"Released versions read: 1.2.3, 1.3.0."*"- issue #41: names the released version 1.2.3"* ]] || { echo "$output"; false; }
    [ -z "$(_posts)" ]
    # With the tag about to be released, that version is not judged.
    run python3 "$GATE" escapes --manifest "$MANIFEST" --tree "$TREE" --repo o/r --tag v1.3.0
    [[ "$output" == *"## Release escapes: 1 owed"*"Released versions read: 1.2.3."* ]] || { echo "$output"; false; }
    _ledger 41 no-test-possible
    run python3 "$GATE" escapes --manifest "$MANIFEST" --tree "$TREE" --repo o/r --tag v1.3.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"nothing owed"* ]]
    run python3 "$GATE" escapes --manifest "$MANIFEST" --repo nope
    [ "$status" -eq 2 ]
    run python3 "$GATE" escapes --manifest "$MANIFEST" --repo o/r --tag 1.3.0
    [ "$status" -eq 2 ]
}

@test "escapes manifest: no date for closed issues, or a completed close left uncounted, is rejected" {
    bad() { jq "$1" "$MANIFEST" > "$W/m.json"; run python3 "$GATE" evaluate --manifest "$W/m.json" --tree "$TREE" --snapshot "$W/green.json"; [ "$status" -eq 3 ] || { echo "$1"; echo "$output"; false; }; }
    bad 'del(.release_escapes)'
    bad 'del(.release_escapes.closed_since)'
    bad '.release_escapes.closed_since = "2026-08-05"'
    bad '.release_escapes.uncounted_close_reasons = ["completed"]'
    bad '.release_escapes.uncounted_close_reasons = ["not_planned", "anything"]'
    bad '.release_escapes.uncounted_close_reasons = "not_planned"'
}

@test "escapes: without --tree the ledger is the one of the tree the script is in" {
    run python3 "$GATE" evaluate --manifest "$MANIFEST" --ref v9.9.9 --snapshot "$W/green.json" --json
    [ "$status" -le 1 ] || { echo "$output"; false; }
    real="$(find "$REPO_ROOT/tests/release-escapes" -name '[0-9]*.json' -exec jq -r 'select(.state == "open") | .issue' {} + | sort -n)"
    seen="$(jq -r '.blockers[] | select(.kind == "escape") | .workflow | ltrimstr("issue #")' <<<"$output" | sort -n)"
    [ "$real" = "$seen" ] || { echo "real: $real"; echo "seen: $seen"; false; }
}
