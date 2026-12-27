#!/usr/bin/env bats
# tests/bats/all_checks_green_fallback.bats
# ----------------------------------------------------------------------------
# When all-checks-green.yml cannot check out the gate script, or that script fails, is cut
# off or is cancelled, an earlier green aggregate would stand for a head nobody re-read.
# The workflow's last step puts it back to pending.
# Runs the steps' real scripts against a stub gh. The gate script's own failures are
# covered by the layer's tests/bats/all_checks_green.bats.

setup() {
    command -v python3 >/dev/null 2>&1 || skip "python3 not on PATH"
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML not installed"
    command -v timeout >/dev/null 2>&1 || skip "GNU timeout not on PATH"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    WF="$BATS_TEST_DIRNAME/../../.github/workflows/all-checks-green.yml"
    python3 - "$WF" "$BATS_TEST_TMPDIR" <<'PY'
import sys, yaml
steps = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["evaluate"]["steps"]
checkout, evaluate, fallback = steps
out = sys.argv[2]
open(out + "/step.sh", "w", newline="\n").write(fallback["run"])
open(out + "/evaluate.sh", "w", newline="\n").write(evaluate["run"])
open(out + "/order", "w").write("%s|%s|%s" % (checkout["uses"].split("@")[0], evaluate.get("if"), fallback["if"]))
open(out + "/self", "w", encoding="utf-8").write("%s|%s" % (fallback["env"]["SELF"], evaluate["env"]["ACG_SELF"]))
PY
    mkdir -p "$BATS_TEST_TMPDIR/bin" "$BATS_TEST_TMPDIR/empty"
    # A write: logs its arguments and every call; the first $GH_FAILS calls fail. The list of
    # open PRs: $PULLS through the step's own --jq filter, or an error when $PULLS is empty.
    cat > "$BATS_TEST_TMPDIR/bin/gh" <<'GH'
#!/usr/bin/env bash
if [ "$2" = "repos/o/r/pulls?state=open&base=develop&per_page=100" ]; then
    [ -n "$PULLS" ] || { echo "HTTP 502" >&2; exit 1; }
    [ "$3" = --jq ] || exit 1
    jq -r "$4" <<<"$PULLS"
    exit
fi
printf "%s\n" "$@" > "$GH_LOG"
echo call >> "$GH_LOG.calls"
[ "$(wc -l < "$GH_LOG.calls")" -gt "${GH_FAILS:-0}" ]
GH
    chmod +x "$BATS_TEST_TMPDIR/bin/gh"
    export GH_LOG="$BATS_TEST_TMPDIR/gh.log" REPO=o/r SHA=abc SELF="All checks green (block-on-any-red)" DETAILS_URL=https://example.invalid/run
    export PULLS='[{"head": {"sha": "other"}}, {"head": {"sha": "abc"}}]'
}

# pending_posted — the last call posted the aggregate as pending on the head.
pending_posted() {
    local l
    for l in repos/o/r/statuses/abc "context=$SELF" state=pending; do grep -qxF "$l" "$GH_LOG" || return 1; done
    # GitHub refuses a longer one.
    [ "$(sed -n 's/^description=//p' "$GH_LOG" | wc -m)" -le 141 ]
}

run_step() { cd "$BATS_TEST_TMPDIR/empty" && PATH="$BATS_TEST_TMPDIR/bin:$PATH" run bash -e "$BATS_TEST_TMPDIR/step.sh"; }

@test "a failed checkout publishes the aggregate as pending, from an empty workspace" {
    run_step
    [ "$status" -eq 0 ]
    pending_posted
    [ "$(wc -l < "$GH_LOG.calls")" -eq 1 ]
}

@test "a commit that is no open PR's head gets nothing; if that cannot be told, pending is posted" {
    PULLS='[{"head": {"sha": "other"}}]' run_step
    [ "$status" -eq 0 ]
    [ ! -e "$GH_LOG.calls" ]
    # The list could not be read, or may go on past its first page.
    local pulls
    for pulls in "" "$(jq -nc '[range(100) | {head: {sha: "other"}}]')"; do
        rm -f "$GH_LOG" "$GH_LOG.calls"
        PULLS="$pulls" run_step
        [ "$status" -eq 0 ]
        pending_posted
    done
}

@test "a fallback whose write is refused tries again, and fails its step after three" {
    GH_FAILS=2 run_step
    [ "$status" -eq 0 ]
    [ "$(wc -l < "$GH_LOG.calls")" -eq 3 ]
    rm "$GH_LOG.calls"
    GH_FAILS=3 run_step
    [ "$status" -ne 0 ]
    [ "$(wc -l < "$GH_LOG.calls")" -eq 3 ]
}

@test "the fallback comes last, also runs when the job is cancelled, and uses the same name" {
    # failure() alone is false for a cancelled job and for one GitHub stops at its time limit.
    [ "$(cat "$BATS_TEST_TMPDIR/order")" = "actions/checkout|None|failure() || cancelled()" ]
    [ "$(cat "$BATS_TEST_TMPDIR/self")" = "$SELF|$SELF" ]
}

# run_evaluate <gate script body> — the evaluation step, with its time limit cut to 1 s, under
# GitHub's default shell (bash -e).
run_evaluate() {
    local root="$BATS_TEST_TMPDIR/layer"
    mkdir -p "$root/agents/scripts/core"
    printf '%s\n' "$1" > "$root/agents/scripts/core/all-checks-green.sh"
    sed 's/timeout -k 10 150 /timeout -k 1 1 /' "$BATS_TEST_TMPDIR/evaluate.sh" > "$BATS_TEST_TMPDIR/fast.sh"
    ! cmp -s "$BATS_TEST_TMPDIR/evaluate.sh" "$BATS_TEST_TMPDIR/fast.sh"
    rm -f "$GH_LOG" "$GH_LOG.calls"
    AGENT_LAYER_ROOT="$root" run bash -e "$BATS_TEST_TMPDIR/fast.sh"
}

@test "an evaluation that runs out of time or ends in error fails its step, so the fallback runs" {
    # The second one ignores the first signal and has to be killed.
    local body
    for body in 'sleep 20' 'trap "" TERM; for i in {1..200}; do sleep 0.1; done' 'exit 2'; do
        run_evaluate "$body"
        [ "$status" -ne 0 ]
    done
    run_evaluate 'echo verdict; exit 0'
    [ "$status" -eq 0 ]
    [ "$output" = verdict ]
}

@test "a verdict still being written at the cut-off lands before the step ends" {
    # The script's own `timeout gh` is a process group of its own, so the cut-off misses it.
    run_evaluate 'timeout 30 bash -c "sleep 3; echo green >> \"$GH_LOG.calls\"" > /dev/null 2>&1'
    [ "$status" -ne 0 ]
    [ "$(cat "$GH_LOG.calls")" = green ]
}

@test "pending can still be published when the checkout and the evaluation both use up their time" {
    # GitHub ends the whole job at its own limit, and nothing runs after that.
    run python3 - "$WF" <<'PY'
import re, sys, yaml
job = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["evaluate"]
steps = job["steps"]
kill, limit = map(int, re.search(r"timeout -k (\d+) (\d+) bash", steps[1]["run"]).groups())
run = steps[2]["run"]
tries = len(re.search(r"for attempt in ([\d ]+); do", run).group(1).split())
calls = [int(t) for t in re.findall(r"timeout (\d+) gh api", run)]
assert len(calls) == 2, calls
# The list, each write, and one more call: the one that can outlive the cut-off.
used = 60 * steps[0]["timeout-minutes"] + limit + kill + calls[0] + (tries + 1) * calls[1]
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
want = {"resolve": read, "evaluate": {**read, "statuses": "write"}}
got = {name: job.get("permissions") for name, job in wf["jobs"].items()}
print(got)
sys.exit(wf["permissions"] != {} or {k: got[k] for k in want} != want or set(got) != set(want))
PY
    echo "$output"
    [ "$status" -eq 0 ]
}
