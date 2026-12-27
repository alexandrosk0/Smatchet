#!/usr/bin/env bats
# tests/bats/all_checks_green_sweep.bats
# ----------------------------------------------------------------------------
# all-checks-green-sweep.yml judges the finished PR heads while the evaluations of
# all-checks-green.yml wait for a runner. It holds actions: write and runs outside their
# per-commit concurrency group, so these tests pin what that needs: nothing a PR
# controls reaches it, the chain of runs ends, and two overlapping evaluations never leave
# a green on a head that is not green.
# Runs the steps' real scripts, and the layer's real gate script, against a stub gh.

SELF="All checks green (block-on-any-red)"
A="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
B="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

setup() {
    command -v python3 >/dev/null 2>&1 || skip "python3 not on PATH"
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML not installed"
    command -v timeout >/dev/null 2>&1 || skip "GNU timeout not on PATH"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    ROOT="$BATS_TEST_DIRNAME/../.."
    WF="$ROOT/.github/workflows/all-checks-green-sweep.yml"
    GATE="$ROOT/agent-layer/agents/scripts/core/all-checks-green.sh"
    T="$BATS_TEST_TMPDIR"
    python3 - "$WF" "$T" <<'PY'
import sys, yaml
jobs = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]
start, = jobs["next"]["steps"]
_, sweep, reset = jobs["sweep"]["steps"]
for name, step in ("next", start), ("sweep", sweep), ("reset", reset):
    open(f"{sys.argv[2]}/{name}.sh", "w", newline="\n").write(step["run"])
PY
    mkdir -p "$T/bin"
    # The stub's GitHub is the directory $W: prs.json, runs.<sha>.json, checks.<sha>.json and
    # statuses.<sha>.json. A posted status is added to the last, the newest first. The call
    # number in $W/hook.at runs $W/hook before it is served, once.
    cat > "$T/bin/gh" <<'GH'
#!/usr/bin/env bash
set -euo pipefail
ep=""; method=GET; input=""; filter=.; fields=()
while [ $# -gt 0 ]; do
    case "$1" in
        api) ;;
        -X) method="$2"; shift ;;
        --input) input="$2"; shift ;;
        --jq) filter="$2"; shift ;;
        -f) fields+=("$2"); shift ;;
        *) ep="$1" ;;
    esac
    shift
done
echo "$method $ep ${fields[*]-}" >> "$W/calls"
if [ -e "$W/hook.at" ] && [ "$(wc -l < "$W/calls")" -eq "$(cat "$W/hook.at")" ]; then
    rm "$W/hook.at"
    bash "$W/hook" >&2
fi
if [ -s "$W/fail" ] && grep -qF -f "$W/fail" <<<"$method $ep"; then echo "HTTP 502" >&2; exit 1; fi
sha="$(grep -oE '[ab]{40}' <<<"$ep" || true)"
case "$method $ep" in
    "GET rate_limit") jq -n --argjson n "$(cat "$W/left")" '{resources: {core: {remaining: $n}}}' ;;
    "GET repos/o/r/actions/runs/7") cat "$W/run.json" ;;
    "GET repos/o/r/actions/workflows/all-checks-green-sweep.yml/runs?status=completed&branch=develop&per_page=100") cat "$W/before.json" ;;
    "POST repos/o/r/actions/workflows/all-checks-green-sweep.yml/dispatches") exit 0 ;;
    "GET repos/o/r/pulls?state=open&base=develop&"*) cat "$W/prs.json" ;;
    "GET repos/o/r/actions/runs?head_sha="*) cat "$W/runs.$sha.json" ;;
    "GET repos/o/r/commits/"*"/check-runs?"*) cat "$W/checks.$sha.json" ;;
    "GET repos/o/r/commits/"*"/statuses?"*) cat "$W/statuses.$sha.json" ;;
    # The combined status: the newest of each context.
    "GET repos/o/r/commits/"*"/status?"*) jq '{statuses: (group_by(.context) | map(max_by(.id)))}' "$W/statuses.$sha.json" ;;
    "POST repos/o/r/statuses/"*)
        new="$(if [ -n "$input" ]; then cat "$input"; else jq -n '[$ARGS.positional[] | capture("^(?<key>[^=]+)=(?<value>.*)$"; "s")] | from_entries' --args "${fields[@]}"; fi)"
        jq -e '(.description | length) <= 140' <<<"$new" >/dev/null
        now="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        jq --argjson n "$new" --arg t "$now" '[$n + {id: (([.[].id] | max // 0) + 1), created_at: $t, updated_at: $t,
            creator: {login: "github-actions[bot]"}}] + .' "$W/statuses.$sha.json" > "$W/tmp"
        mv "$W/tmp" "$W/statuses.$sha.json"
        jq '.[0]' "$W/statuses.$sha.json" ;;
    *) echo "stub gh: unexpected $method $ep" >&2; exit 1 ;;
esac | jq -r "$filter"
GH
    chmod +x "$T/bin/gh"
    export W="$T/w" PATH="$T/bin:$PATH" REPO=o/r RUN_ID=7 MIN_WAIT_SECONDS=300
    export AGENT_LAYER_ROOT="$ROOT/agent-layer" PROJECT_ROOT="$ROOT" PC_CONFIG_FILE="$ROOT/project.config.json"
    export ACG_REPO=o/r ACG_SELF="$SELF" SELF ACG_REQUIRED_CONTEXTS=Build ACG_DETAILS_URL=https://example.invalid/run
    export DETAILS_URL=https://example.invalid/run OPEN="$T/open" MIN_CALLS_LEFT=500
    unset ACG_SHA GITHUB_STEP_SUMMARY
    mkdir -p "$W"
    echo 900 > "$W/left"
}

need_layer() { [ -f "$GATE" ] || skip "agent-layer submodule not checked out"; }

# world <sha> <conclusion or in_progress> — a head with one workflow run and its one check.
world() {
    jq -n --arg c "$2" '(if $c == "in_progress" then {status: $c, conclusion: null} else {status: "completed", conclusion: $c} end) as $s
        | {workflow_runs: [{id: 1, name: "Build and test", path: ".github/workflows/b.yml", run_attempt: 1} + $s]}' > "$W/runs.$1.json"
    jq '{check_runs: [.workflow_runs[0] | {id: 2, name: "Build", status, conclusion, started_at: "2026-01-01T00:00:00Z",
        completed_at: (if .status == "completed" then "2026-01-01T00:01:00Z" else null end), app: {id: 15368}, check_suite: {id: 3}}]}' \
        "$W/runs.$1.json" > "$W/checks.$1.json"
    [ -e "$W/statuses.$1.json" ] || echo '[]' > "$W/statuses.$1.json"
}

prs() { jq -n '[$ARGS.positional | to_entries[] | {number: (.key + 1), head: {sha: .value}, base: {ref: "develop"}, body: "", labels: []}]' --args "$@" > "$W/prs.json"; }

verdict() { jq -r --arg n "$SELF" '[.[] | select(.context == $n)][0].state // "none"' "$W/statuses.$1.json"; }

calls() { grep -c "$1" "$W/calls" || true; }

# ---------- the workflow's shape ----------

@test "no pull request event starts it, no PR text reaches a shell, and only develop's version acts" {
    run python3 - "$WF" <<'PY'
import re, sys, yaml
src = open(sys.argv[1], encoding="utf-8").read()
wf = yaml.safe_load(src)
on = wf.get("on", wf.get(True))
assert on["push"] == {"branches": ["develop"]}, on
# An input would be one more value from outside.
assert set(on) == {"push", "schedule", "workflow_dispatch"} and not on["workflow_dispatch"], on
for name, job in wf["jobs"].items():
    assert job["if"] == "github.ref == 'refs/heads/develop'", name
    assert "advisory" in job["name"], name
    assert not any("${{" in s.get("run", "") for s in job["steps"]), name
    for s in job["steps"]:
        if "uses" in s:
            assert re.fullmatch(r"actions/checkout@[0-9a-f]{40}", s["uses"]), s
            assert set(s["with"]) == {"persist-credentials", "submodules", "sparse-checkout"}, s
            assert s["with"]["persist-credentials"] is False, s
# The whole list of values that enter from outside.
used = set(re.findall(r"\$\{\{\s*([^}]*?)\s*\}\}", src))
assert used == {"github.ref", "github.token", "github.repository", "github.run_id", "github.event_name",
                "github.server_url", "github.workspace", "runner.temp"}, used
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "only the job without a checkout can start workflows, and it can do nothing else" {
    run python3 - "$WF" <<'PY'
import sys, yaml
wf = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))
assert wf["permissions"] == {}
got = {n: j["permissions"] for n, j in wf["jobs"].items()}
assert got == {"next": {"actions": "write"}, "sweep": {"contents": "read", "actions": "read", "checks": "read",
               "statuses": "write", "pull-requests": "read"}}, got
assert not any("uses" in s for s in wf["jobs"]["next"]["steps"])
# A job of the required context's name would publish its own result as the verdict.
assert "All checks green (block-on-any-red)" not in [j["name"] for j in wf["jobs"].values()]
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "one run at a time, none is cancelled half-way, and no step sleeps" {
    run python3 - "$WF" <<'PY'
import sys, yaml
wf = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))
assert wf["concurrency"] == {"group": "all-checks-green-sweep-${{ github.ref }}", "cancel-in-progress": False}
assert not any("concurrency" in j for j in wf["jobs"].values())
for j in wf["jobs"].values():
    assert j["timeout-minutes"] <= 15 and not any("sleep" in s.get("run", "") for s in j["steps"])
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "it judges with the same settings as all-checks-green.yml" {
    run python3 - "$WF" "$ROOT/.github/workflows/all-checks-green.yml" <<'PY'
import sys, yaml
here, there = (yaml.safe_load(open(p, encoding="utf-8"))["jobs"] for p in sys.argv[1:])
a, b = here["sweep"]["steps"], there["evaluate"]["steps"]
assert a[0]["uses"] == b[0]["uses"] and a[0]["with"] == b[0]["with"]
drop = {"ACG_SHA", "ACG_DONE_RUN_ID", "ACG_DONE_RUN_ATTEMPT", "ACG_DONE_RUN_CONCLUSION"}
assert {k: v for k, v in a[1]["env"].items() if k not in ("OPEN", "MIN_CALLS_LEFT")} == \
       {k: v for k, v in b[1]["env"].items() if k not in drop}
assert a[2]["env"]["SELF"] == b[2]["env"]["SELF"] == a[1]["env"]["ACG_SELF"]
assert a[2]["if"] == "always()"
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

# ---------- the chain of runs ----------

# waited <seconds since this run was started> <seconds since the run before ended>
waited() {
    jq -n --argjson s "$1" '{run_started_at: (now - $s | floor | todate)}' > "$W/run.json"
    jq -n --argjson s "$2" '{workflow_runs: [{event: "push", conclusion: "cancelled", updated_at: (now | floor | todate)},
        {event: "pull_request", conclusion: "action_required", updated_at: (now | floor | todate)},
        {event: "workflow_dispatch", conclusion: "success", updated_at: (now - $s | floor | todate)},
        {event: "push", conclusion: "success", updated_at: "2026-01-01T00:00:00Z"}]}' > "$W/before.json"
    rm -f "$W/calls"
    EVENT=workflow_dispatch run bash -e "$T/next.sh"
}

@test "a push and the schedule always start one more run, on develop" {
    local e
    for e in push schedule; do
        rm -f "$W/calls"
        EVENT="$e" run bash -e "$T/next.sh"
        [ "$status" -eq 0 ]
        [ "$(cat "$W/calls")" = "POST repos/o/r/actions/workflows/all-checks-green-sweep.yml/dispatches ref=develop" ]
    done
}

# The list also holds a cancelled run and one of a fork's pull request whose branch is called
# develop. Both ended just now, and neither may count as the run before.
@test "a run that waited for a runner starts the next one; one that did not ends the chain" {
    waited 900 3600
    [ "$status" -eq 0 ]
    [ "$(calls dispatches)" -eq 1 ]
    waited 20 3600
    [ "$status" -eq 0 ]
    [ "$(calls dispatches)" -eq 0 ]
    # Most of its time went by behind the run before, not in the queue for a runner. Without
    # this the chain would go on for ever with every runner free.
    waited 900 20
    [ "$status" -eq 0 ]
    [ "$(calls dispatches)" -eq 0 ]
}

@test "the first run ever has no run before it" {
    waited 900 3600
    echo '{"workflow_runs": []}' > "$W/before.json"
    rm "$W/calls"
    EVENT=workflow_dispatch run bash -e "$T/next.sh"
    [ "$status" -eq 0 ]
    [ "$(calls dispatches)" -eq 1 ]
}

@test "a wait that cannot be read, or a start that is refused, fails the job and starts nothing" {
    waited 900 3600
    local f
    for f in "GET repos/o/r/actions/runs/7" "GET repos/o/r/actions/workflows"; do
        echo "$f" > "$W/fail"; rm "$W/calls"
        EVENT=workflow_dispatch run bash -e "$T/next.sh"
        [ "$status" -ne 0 ]
        [ "$(calls dispatches)" -eq 0 ]
    done
    # Each read is tried three times.
    [ "$(wc -l < "$W/calls")" -eq 4 ]
    echo dispatches > "$W/fail"; rm "$W/calls"
    EVENT=push run bash -e "$T/next.sh"
    [ "$status" -ne 0 ]
    [ "$(calls dispatches)" -eq 3 ]
}

# ---------- the sweep ----------

sweep() { run bash -e "$T/sweep.sh"; echo "$output"; }

@test "every finished head gets its own verdict; one with a run left gets none" {
    need_layer
    local c="abababababababababababababababababababab"
    prs "$A" "$B" "$c"
    world "$A" success; world "$B" failure; world "$c" in_progress
    sweep
    [ "$status" -eq 0 ]
    [ "$(verdict "$A") $(verdict "$B") $(verdict "$c")" = "success failure none" ]
    [ ! -s "$OPEN" ]
    # Nothing changed: the next sweep posts nothing.
    rm "$W/calls"
    sweep
    [ "$status" -eq 0 ]
    [ "$(calls '^POST')" -eq 0 ]
}

@test "a head whose required check never reported stays pending, however finished it looks" {
    need_layer
    prs "$A"; world "$A" success
    ACG_REQUIRED_CONTEXTS=$'Build\nCoverage' sweep
    [ "$status" -eq 0 ]
    [ "$(verdict "$A")" = pending ]
}

@test "with few API calls left, or an unreadable count, nothing is judged" {
    prs "$A"; world "$A" success
    echo 499 > "$W/left"
    sweep
    [ "$status" -eq 0 ]
    [ "$(cat "$W/calls")" = "GET rate_limit " ]
    echo 900 > "$W/left"
    echo rate_limit > "$W/fail"
    sweep
    [ "$status" -eq 0 ]
    [[ "$output" == *"::warning::"* ]]
    [ "$(verdict "$A")" = none ]
}

@test "a sweep whose API calls run out stops before the next head" {
    need_layer
    prs "$A" "$B"
    world "$A" success; world "$B" success
    # The first verdict is written, then little is left.
    sed -i 's|^    "POST repos/o/r/statuses/"\*)|&\n        echo 499 > "$W/left"|' "$T/bin/gh"
    sweep
    [ "$status" -eq 0 ]
    [ "$(calls '^POST')" -eq 1 ]
    [ "$( (verdict "$A"; verdict "$B") | sort | tr '\n' ' ')" = "none success " ]
    [ ! -s "$OPEN" ]
}

@test "a head whose evaluation fails is put back to pending; the others are still judged" {
    # A gate that cannot judge $A and publishes nothing itself.
    mkdir -p "$T/layer/agents/scripts/core"
    cat > "$T/layer/agents/scripts/core/all-checks-green.sh" <<SH
[ "\${1:-}" != --list-stuck ] || { echo '["$A","$B"]'; exit 0; }
echo "\$ACG_SHA" >> "$T/judged"
[ "\$ACG_SHA" != "$A" ]
SH
    world "$A" success; world "$B" success
    AGENT_LAYER_ROOT="$T/layer" sweep
    [ "$status" -ne 0 ]
    [ "$(cat "$T/judged")" = "$A"$'\n'"$B" ]
    [ "$(cat "$OPEN")" = "$A" ]
    run bash -e "$T/reset.sh"
    [ "$status" -eq 0 ]
    [ "$(verdict "$A") $(verdict "$B")" = "pending none" ]
}

@test "a sweep cancelled in the middle leaves its head for the reset, which fails if it cannot write" {
    mkdir -p "$T/layer/agents/scripts/core"
    cat > "$T/layer/agents/scripts/core/all-checks-green.sh" <<SH
[ "\${1:-}" != --list-stuck ] || { echo '["$A"]'; exit 0; }
kill -9 \$(cat "$T/pid")
SH
    world "$A" success
    AGENT_LAYER_ROOT="$T/layer" run bash -c 'echo $$ > "$1/pid"; exec bash -e "$1/sweep.sh"' _ "$T"
    [ "$status" -ne 0 ]
    [ "$(cat "$OPEN")" = "$A" ]
    echo "POST repos/o/r/statuses" > "$W/fail"; rm "$W/calls"
    run bash -e "$T/reset.sh"
    [ "$status" -ne 0 ]
    [ "$(calls '^POST')" -eq 3 ]
    rm "$W/fail"
    run bash -e "$T/reset.sh"
    [ "$status" -eq 0 ]
    [ "$(verdict "$A")" = pending ]
}

@test "with nothing left open the reset writes nothing" {
    run bash -e "$T/reset.sh"
    [ "$status" -eq 0 ]
    [ ! -e "$W/calls" ]
}

# ---------- two evaluations of one head at once ----------

# seed <verdict title> — the pending verdict an earlier evaluation left on $A, if any.
seed() {
    [ -z "$1" ] || jq -n --arg t "$1" --arg n "$SELF" '[{id: 1, context: $n, state: "pending", description: "\($t) [as of 2026-01-01T00:00:00Z]",
        created_at: "2026-01-01T00:00:00Z", updated_at: "2026-01-01T00:00:00Z"}]' > "$W/statuses.$A.json"
}

# overlap <state the check turns to> [title of the pending verdict on the head] — one evaluation
# that starts on a green head. At its Nth API call the check turns, and a second evaluation runs
# from start to end; then the first goes on. For every N. One line per N: the state left.
overlap() {
    local n total
    prs "$A"; world "$A" success; seed "${2-}"
    ACG_SHA="$A" bash "$GATE" >/dev/null 2>&1
    [ "$(verdict "$A")" = success ] || return 1
    total="$(wc -l < "$W/calls")"
    [ "$total" -ge 9 ] || return 1
    mkdir "$T/after"
    cp "$W/prs.json" "$T/after/"
    W="$T/after" world "$A" "$1"
    rm "$T/after/statuses.$A.json"
    for (( n = 1; n <= total; n++ )); do
        (
            export W="$T/w$n"
            mkdir "$W"
            prs "$A"; world "$A" success; seed "${2-}"
            echo "$n" > "$W/hook.at"
            printf 'cp "%s"/*.json "$W/"\nACG_SHA=%s bash "%s"\n' "$T/after" "$A" "$GATE" > "$W/hook"
            ACG_SHA="$A" bash "$GATE" > "$W/log" 2>&1
            [ ! -e "$W/hook.at" ] && verdict "$A" > "$W/end"
        ) &
        # A few at a time.
        (( n % 4 )) || wait
    done
    wait
    for (( n = 1; n <= total; n++ )); do echo "call $n: $(cat "$T/w$n/end")"; done
}

@test "overlap: a green read before a check turned red or started again never stands" {
    need_layer
    local c title
    for c in failure in_progress; do
        # With the second title the other evaluation finds its verdict on the head and writes nothing.
        for title in "" "Waiting on 2 check(s) or workflow run(s)"; do
            rm -rf "$W" "$T"/w[0-9]* "$T/after"; mkdir -p "$W"
            run overlap "$c" "$title"
            echo "$c, '$title': $output"
            [ "$status" -eq 0 ]
            [ "${#lines[@]}" -ge 9 ]
            [ "$(grep -cE ': (pending|failure)$' <<<"$output")" -eq "${#lines[@]}" ]
        done
    done
    # It did write nothing, or this shows less than it says.
    grep -q "verdict unchanged" "$T"/w[0-9]*/log
}

@test "overlap: two evaluations of a green head end green or pending, and the next sweep ends the pending" {
    need_layer
    run overlap success
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$(grep -cE ': (success|pending)$' <<<"$output")" -eq "${#lines[@]}" ]
    # At least one of them did collide, or this shows nothing.
    local d
    d="$(dirname "$(grep -lx pending "$T"/w[0-9]*/end | head -n 1)")"
    [ -f "$d/end" ]
    echo 900 > "$d/left"
    W="$d" sweep
    [ "$status" -eq 0 ]
    [ "$(W="$d" verdict "$A")" = success ]
}
