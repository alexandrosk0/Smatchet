#!/usr/bin/env bats
# tests/bats/all_checks_green_fallback.bats
# ----------------------------------------------------------------------------
# When all-checks-green.yml cannot check out the gate script, an earlier green
# aggregate would stand for a head nobody re-read. The fallback step puts it back
# to pending, and so does the evaluation step when the gate script fails or runs out of time.
# Runs the steps' real scripts against a stub gh. The gate script's own failures are
# covered by the layer's tests/bats/all_checks_green.bats.

setup() {
    command -v python3 >/dev/null 2>&1 || skip "python3 not on PATH"
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML not installed"
    WF="$BATS_TEST_DIRNAME/../../.github/workflows/all-checks-green.yml"
    python3 - "$WF" "$BATS_TEST_TMPDIR" <<'PY'
import sys, yaml
steps = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["evaluate"]["steps"]
i = next(n for n, s in enumerate(steps) if s.get("if") == "failure()")
out = sys.argv[2]
open(out + "/step.sh", "w", newline="\n").write(steps[i]["run"])
open(out + "/evaluate.sh", "w", newline="\n").write(steps[-1]["run"])
open(out + "/order", "w").write("%s|%s" % (steps[i - 1].get("uses", "").split("@")[0], i + 1 == len(steps) - 1))
open(out + "/self", "w", encoding="utf-8").write("%s|%s" % (steps[i]["env"]["SELF"], steps[-1]["env"]["ACG_SELF"]))
PY
    mkdir -p "$BATS_TEST_TMPDIR/bin" "$BATS_TEST_TMPDIR/empty"
    printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$@" > "$GH_LOG"\nexit "${GH_RC:-0}"\n' > "$BATS_TEST_TMPDIR/bin/gh"
    chmod +x "$BATS_TEST_TMPDIR/bin/gh"
    export GH_LOG="$BATS_TEST_TMPDIR/gh.log" REPO=o/r SHA=abc SELF="All checks green (block-on-any-red)" DETAILS_URL=https://example.invalid/run
}

run_step() { cd "$BATS_TEST_TMPDIR/empty" && PATH="$BATS_TEST_TMPDIR/bin:$PATH" run bash -e "$BATS_TEST_TMPDIR/step.sh"; }

@test "a failed checkout publishes the aggregate as pending, from an empty workspace" {
    run_step
    [ "$status" -eq 0 ]
    grep -qxF "repos/o/r/check-runs" "$GH_LOG"
    grep -qxF "name=$SELF" "$GH_LOG"
    grep -qxF "head_sha=abc" "$GH_LOG"
    grep -qxF "status=in_progress" "$GH_LOG"
    # acg:* is what lets the next evaluation update this run instead of adding one.
    grep -qxF "external_id=acg:error" "$GH_LOG"
    run grep -c '^conclusion=' "$GH_LOG"
    [ "$output" = "0" ]
}

@test "a fallback that cannot publish fails its step" {
    GH_RC=1 run_step
    [ "$status" -ne 0 ]
}

@test "the fallback sits between the checkout and the evaluation, under the same check name" {
    # After the evaluation it would also fire on the script's own, already published, errors.
    [ "$(cat "$BATS_TEST_TMPDIR/order")" = "actions/checkout|True" ]
    [ "$(cat "$BATS_TEST_TMPDIR/self")" = "$SELF|$SELF" ]
}

# run_evaluate <gate script body> — the evaluation step, with its time limit cut to 1 s, under
# GitHub's default shell (bash -e).
run_evaluate() {
    local root="$BATS_TEST_TMPDIR/layer"
    mkdir -p "$root/agents/scripts/core"
    printf '%s\n' "$1" > "$root/agents/scripts/core/all-checks-green.sh"
    printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$@" > "$GH_LOG"\necho call >> "$GH_LOG.calls"\n[ "$(wc -l < "$GH_LOG.calls")" -gt "${GH_FAILS:-0}" ]\n' > "$BATS_TEST_TMPDIR/bin/gh"
    sed 's/timeout -k 10 150 /timeout -k 1 1 /' "$BATS_TEST_TMPDIR/evaluate.sh" > "$BATS_TEST_TMPDIR/fast.sh"
    ! cmp -s "$BATS_TEST_TMPDIR/evaluate.sh" "$BATS_TEST_TMPDIR/fast.sh"
    rm -f "$GH_LOG" "$GH_LOG.calls"
    AGENT_LAYER_ROOT="$root" ACG_REPO=o/r ACG_SHA=abc ACG_SELF="$SELF" ACG_DETAILS_URL="$DETAILS_URL" \
        PATH="$BATS_TEST_TMPDIR/bin:$PATH" run bash -e "$BATS_TEST_TMPDIR/fast.sh"
}

@test "an evaluation that runs out of time publishes pending and fails its job" {
    # The second one ignores the first signal and has to be killed.
    local body
    for body in 'sleep 20' 'trap "" TERM; for i in {1..200}; do sleep 0.1; done'; do
        run_evaluate "$body"
        [ "$status" -eq 1 ]
        [ "$(wc -l < "$GH_LOG.calls")" -eq 1 ]
        grep -qxF "repos/o/r/check-runs" "$GH_LOG"
        grep -qxF "name=$SELF" "$GH_LOG"
        grep -qxF "head_sha=abc" "$GH_LOG"
        grep -qxF "status=in_progress" "$GH_LOG"
        grep -qxF "external_id=acg:error" "$GH_LOG"
        run grep -c '^conclusion=' "$GH_LOG"
        [ "$output" = "0" ]
    done
    # A refused write is tried three times in all.
    GH_FAILS=2 run_evaluate 'sleep 20'
    [ "$status" -eq 1 ]
    [ "$(wc -l < "$GH_LOG.calls")" -eq 3 ]
    [[ "$output" != *"could not be published either"* ]]
    GH_FAILS=3 run_evaluate 'sleep 20'
    [ "$status" -eq 1 ]
    [ "$(wc -l < "$GH_LOG.calls")" -eq 3 ]
    [[ "$output" == *"could not be published either"* ]]
}

@test "a verdict still being written at the cut-off lands before the pending one, not after it" {
    # The script's own `timeout gh` is a process group of its own, so the cut-off misses it.
    run_evaluate 'timeout 30 bash -c "sleep 3; echo green >> \"$GH_LOG.calls\"" > /dev/null 2>&1'
    [ "$status" -eq 1 ]
    [ "$(cat "$GH_LOG.calls")" = $'green\ncall' ]
}

@test "an evaluation that ends in error publishes pending; one that succeeds decides by itself" {
    # The script can also stop before it has read, or published, anything.
    run_evaluate 'exit 2'
    [ "$status" -eq 1 ]
    grep -qxF "status=in_progress" "$GH_LOG"
    run_evaluate 'echo verdict; exit 0'
    [ "$status" -eq 0 ]
    [ "$output" = verdict ]
    [ ! -e "$GH_LOG" ]
}

@test "pending can still be published when the checkout and the evaluation both use up their time" {
    # GitHub ends the whole job at its own limit, and nothing runs after that.
    run python3 - "$WF" <<'PY'
import re, sys, yaml
job = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["evaluate"]
steps = job["steps"]
run = steps[-1]["run"]
kill, limit = map(int, re.search(r"timeout -k (\d+) (\d+) bash", run).groups())
tries = len(re.search(r"for attempt in ([\d ]+); do", run).group(1).split())
call = int(re.search(r"timeout (\d+) gh api", run).group(1))
# One more call: the one that can outlive the cut-off.
used = 60 * steps[0]["timeout-minutes"] + limit + kill + (tries + 1) * call
print("used", used, "of", 60 * job["timeout-minutes"])
sys.exit(used + 60 > 60 * job["timeout-minutes"])
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "each job holds exactly the scopes its reads need, and only evaluate can write" {
    # A read refused for want of a scope skips that head in the sweep without an error.
    run python3 - "$WF" <<'PY'
import sys, yaml
wf = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))
read = {k: "read" for k in ("contents", "actions", "checks", "pull-requests", "statuses")}
want = {"resolve": read, "evaluate": {**read, "checks": "write"}}
got = {name: job.get("permissions") for name, job in wf["jobs"].items()}
print(got)
sys.exit(wf["permissions"] != {} or {k: got[k] for k in want} != want or set(got) != set(want))
PY
    echo "$output"
    [ "$status" -eq 0 ]
}
