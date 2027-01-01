#!/usr/bin/env bats
# tests/bats/develop_push_overtake.bats
# ----------------------------------------------------------------------------
# build-and-test.yml: a push to develop that waits for an earlier run is cancelled when a
# newer push arrives. This suite pins what that needs to be safe:
#
#   * only a first-attempt push shares a group, and a run that holds it always finishes;
#   * the run that overtook a commit still tests that commit's changes
#     (scripts/ci/develop-tested-base.sh, used by the `changes` job, the C++ lint and the
#     operand-order check);
#   * the readers of develop runs take an overtaken run as "not tested": the release gate
#     refuses and runs it again, and the develop-red sweep looks past it.
#
# The workflow steps are run as they stand in the file, with their ${{ }} filled in, and the
# rules are also checked against broken copies, so a rule that holds nothing fails here.
#
# Requires: bash, git, jq, python3 with PyYAML, bats.
# ----------------------------------------------------------------------------

setup() {
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    ROOT="$(cd "$BATS_TEST_DIRNAME/../.." && pwd)"
    WF="$ROOT/.github/workflows/build-and-test.yml"
    W="$BATS_TEST_TMPDIR"
    mkdir -p "$W/bin"
    cat > "$W/wf.py" <<'PY'
import re, sys, yaml

def fill(text, ctx):
    """Evaluates each ${{ }} of && || == and context names, as GitHub does for these operands."""
    def one(match):
        expr = re.sub(r"(?<![\w'])(github|inputs|needs|steps)\.[\w.-]+(?![\w'])",
                      lambda m: repr(ctx.get(m.group(0), "")), match.group(1))
        value = eval(expr.replace("&&", " and ").replace("||", " or "), {})
        return {True: "true", False: "false"}.get(value, value) if isinstance(value, bool) else str(value)
    return re.sub(r"\$\{\{(.*?)\}\}", one, str(text))

def ctx_of(args):
    return dict(a.split("=", 1) for a in args)

wf = yaml.safe_load(open(sys.argv[2], encoding="utf-8"))
if sys.argv[1] == "group":
    c = wf["concurrency"]
    print(fill(c["group"], ctx_of(sys.argv[3:])), fill(c["cancel-in-progress"], ctx_of(sys.argv[3:])).lower())
else:  # step <workflow> <job> <step id> <context>... : the step as a script
    job, step_id = sys.argv[3:5]
    step = next(s for s in wf["jobs"][job]["steps"] if s.get("id") == step_id)
    ctx = ctx_of(sys.argv[5:])
    for key, value in (step.get("env") or {}).items():
        print("export %s='%s'" % (key, fill(value, ctx)))
    print(fill(step["run"], ctx))
PY
    # gh: answers the runs listing from $W/runs.json through the call's own --jq; fails while $W/down exists.
    cat > "$W/bin/gh" <<'SH'
#!/usr/bin/env bash
echo "$*" >> "$W/gh.log"
[ ! -e "$W/down" ] || exit 1
[ -n "${GH_TOKEN:-}" ] || { echo "no token" >&2; exit 4; }
case "$2" in
    "repos/o/r/actions/workflows/build-and-test.yml/runs?branch=develop&event=push&status=completed&per_page=100") ;;
    *) echo "unexpected request: $2" >&2; exit 1 ;;
esac
jq -r "$4" "$W/runs.json"
SH
    chmod +x "$W/bin/gh"
    export W
}

# _repo — develop as c0 (C++) <- c1 (C++, clean) <- c2 (C++) <- c3 (documents, HEAD).
_repo() {
    R="$W/repo"
    git init -q -b develop "$R"
    git -C "$R" config user.email t@example.invalid
    git -C "$R" config user.name t
    git -C "$R" config commit.gpgsign false
    mkdir -p "$R/scripts/ci" "$R/Source/Core/src" "$R/docs"
    cp "$ROOT/scripts/ci/detect-changes.sh" "$ROOT/scripts/ci/develop-tested-base.sh" "$R/scripts/ci/"
    local i path
    for i in 0 1 2 3; do
        path="Source/Core/src/F$i.cpp"
        [ "$i" -ne 3 ] || path="docs/note.md"
        echo "$i" > "$R/$path"
        git -C "$R" add -A
        git -C "$R" commit -qm "c$i"
        eval "C$i=\$(git -C \"$R\" rev-parse HEAD)"
    done
}

# _runs <sha>:<conclusion>... — the completed develop push runs, newest first.
_runs() { jq -n '{workflow_runs: [$ARGS.positional[] | split(":") | {head_sha: .[0], conclusion: .[1]}]}' --args "$@" > "$W/runs.json"; }

# _step <job> <step id> <context>... — runs that step in the repo; its outputs go to $OUT.
_step() {
    OUT="$W/out"; : > "$OUT"
    python3 "$W/wf.py" step "$WF" "$@" github.repository=o/r github.token=t > "$W/step.sh" || return 1
    (cd "$R" && PATH="$W/bin:$PATH" GITHUB_OUTPUT="$OUT" bash "$W/step.sh")
}
_changes() { _step changes detect github.event_name=push github.ref=refs/heads/develop "github.event.before=$C2"; }
_lint_range() { _step cpp-lint-advisory range github.event_name=push "github.event.before=$C2" "needs.changes.outputs.push_base=$1"; }

_group() { python3 "$W/wf.py" group "$@"; }

# _groups_ok <workflow> — the whole concurrency contract; rc 1 names the first rule broken.
_groups_ok() {
    local f="$1" a b event
    local dev=(github.event_name=push github.ref=refs/heads/develop)
    a="$(_group "$f" "${dev[@]}" github.run_attempt=1 github.run_id=11)"
    b="$(_group "$f" "${dev[@]}" github.run_attempt=1 github.run_id=12)"
    [ "$a" = "$b" ] || { echo "two develop pushes do not share a group: $a / $b"; return 1; }
    [[ "$a" == *" false" ]] || { echo "a started develop run can be cancelled: $a"; return 1; }
    b="$(_group "$f" "${dev[@]}" github.run_attempt=2 github.run_id=11)"
    [ "$b" = "ci-11 false" ] || { echo "a re-run has no group of its own: $b"; return 1; }
    for event in merge_group workflow_dispatch schedule; do
        b="$(_group "$f" "github.event_name=$event" github.ref=refs/heads/develop github.run_attempt=1 github.run_id=13)"
        [ "$b" = "ci-13 false" ] || { echo "$event has no group of its own: $b"; return 1; }
    done
    b="$(_group "$f" github.event_name=pull_request github.ref=refs/pull/7/merge github.run_attempt=2 github.run_id=14)"
    [ "$b" = "ci-refs/pull/7/merge true" ] || { echo "a pull request's older run is not cancelled: $b"; return 1; }
}

@test "only first-attempt develop pushes share a group, and none of them is cancelled once started" {
    run _groups_ok "$WF"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "the group check fails for each way of breaking it" {
    local n=0 edit
    for edit in \
        "s/github.run_attempt == '1'/github.run_attempt != '0'/" \
        "s/github.event_name == 'push' && github.run_attempt/github.run_attempt/" \
        "s/ || (github.event_name == 'push' && github.run_attempt == '1')//" \
        "s/cancel-in-progress: .*/cancel-in-progress: true/" \
        "s/cancel-in-progress: .*/cancel-in-progress: false/"; do
        sed "$edit" "$WF" > "$W/broken.yml"
        ! cmp -s "$WF" "$W/broken.yml" || { echo "changed nothing: $edit"; false; }
        run _groups_ok "$W/broken.yml"
        [ "$status" -eq 1 ] || { echo "not caught: $edit"; false; }
        n=$((n + 1))
    done
    [ "$n" -eq 5 ]
}

@test "documents pushed after an overtaken C++ commit still build it" {
    _repo
    _runs "$C2:cancelled" "$C1:success" "$C0:success"
    _changes
    grep -qx "push_base=$C1" "$OUT"
    grep -qx "code=true" "$OUT"
    grep -qx "source_core_cpp=true" "$OUT"
}

@test "documents pushed after a tested commit skip the builds, as before" {
    _repo
    _runs "$C2:success" "$C1:success"
    _changes
    grep -qx "push_base=$C2" "$OUT"
    grep -qx "code=false" "$OUT" || { cat "$OUT"; false; }
}

# A failed build skips the lanes that need it: no push run would ever run them on that code.
@test "a commit whose run failed is not a base, so what it skipped runs next time" {
    _repo
    _runs "$C2:failure" "$C1:success"
    _changes
    grep -qx "push_base=$C1" "$OUT"
    grep -qx "source_core_cpp=true" "$OUT"
}

@test "only a successful run makes a base" {
    _repo
    local conclusion
    for conclusion in failure cancelled skipped timed_out action_required stale startup_failure neutral null; do
        _runs "$C2:$conclusion" "$C1:success"
        run env PATH="$W/bin:$PATH" GH_TOKEN=t REPO=o/r bash -c 'cd "$1" && bash scripts/ci/develop-tested-base.sh "$2" 2>/dev/null' _ "$R" "$C2"
        [ "$status" -eq 0 ]
        [ "$output" = "$C1" ] || { echo "$conclusion: $output"; false; }
    done
}

@test "every lane runs when the last tested commit cannot be found" {
    _repo
    local all; all="$(printf 'code=true\nsource_core_cpp=true\nandroid_only=false')"
    # No successful run in reach; a successful run on a commit develop does not hold; no answer.
    _runs "$C2:cancelled" "$C1:cancelled"
    _changes; [ "$(cat "$OUT")" = "$all" ]
    _runs "0123456789012345678901234567890123456789:success"
    _changes; [ "$(cat "$OUT")" = "$all" ]
    _runs "$C2:success"
    touch "$W/down"; : > "$W/gh.log"
    _changes; [ "$(cat "$OUT")" = "$all" ]
    [ "$(wc -l < "$W/gh.log")" -eq 3 ]
}

@test "a before that is not in the pushed history gives no base" {
    _repo
    git -C "$R" checkout -q -b side "$C0"
    _runs "$C2:success" "$C0:success"
    run env PATH="$W/bin:$PATH" GH_TOKEN=t REPO=o/r bash -c 'cd "$1" && bash scripts/ci/develop-tested-base.sh "$2" 2>/dev/null' _ "$R" "$C2"
    [ "$status" -eq 1 ]
    [ -z "$output" ]
}

@test "the C++ lint reads the overtaken commit too, and the whole tree when the base is unknown" {
    _repo
    _lint_range "$C1" >/dev/null
    grep -qx "count=1" "$OUT"
    grep -qx "Source/Core/src/F2.cpp" /tmp/cpp-lint-files.txt
    _lint_range "" >/dev/null
    grep -qx "count=3" "$OUT"
    grep -qx "range=" "$OUT"
    _lint_range "$C2" >/dev/null
    grep -qx "count=0" "$OUT"
}

@test "the operand-order check starts at the last tested commit, and reads every test when that is unknown" {
    local want
    # A stand-in for python3 that says what the step asked for.
    mkdir -p "$W/py"; printf '#!/usr/bin/env bash\necho "$*" >> "$W/asked"\n' > "$W/py/python3"; chmod +x "$W/py/python3"
    _asked() { : > "$W/asked"; python3 "$W/wf.py" step "$WF" mobile-posix-core-check operand-order "$@" > "$W/step.sh"
               PATH="$W/py:$PATH" bash "$W/step.sh"; want="$(tail -n 1 "$W/asked")"; }
    _asked github.event_name=push needs.changes.outputs.push_base=abc
    [ "$want" = "scripts/dev/check-operand-order.py --base abc" ]
    _asked github.event_name=push
    [ "$want" = "scripts/dev/check-operand-order.py --all" ]
    _asked github.event_name=pull_request
    [ "$want" = "scripts/dev/check-operand-order.py --base HEAD^1" ]
}

# A lane added later with the old idea of "since the previous push" would miss overtaken commits.
@test "no step takes the commit before the push as its base without asking what was tested" {
    [ "$(grep -cF 'github.event.before' "$WF")" -eq 2 ]
    [ "$(grep -cF 'range="${before}' "$WF")" -eq 0 ]
    [ "$(grep -cE "^[^#]*HEAD(\^1|~1)" "$WF")" -eq 3 ] || { grep -nE "^[^#]*HEAD(\^1|~1)" "$WF"; false; }
}

@test "a pull request's scripts get no token" {
    python3 "$W/wf.py" step "$WF" changes detect github.event_name=pull_request github.token=t > "$W/pr.sh"
    grep -qx "export GH_TOKEN=''" "$W/pr.sh"
    python3 "$W/wf.py" step "$WF" changes detect github.event_name=push github.token=t > "$W/push.sh"
    grep -qx "export GH_TOKEN='t'" "$W/push.sh"
}

@test "the release gate takes an overtaken run, which has no jobs, as missing and never as a verdict" {
    local sha="1111111111111111111111111111111111111111"
    jq -n --arg sha "$sha" '{sha: $sha, check_runs: [], statuses: [], open_issues: [], jobs: {"5": []},
        runs: [{id: 5, path: ".github/workflows/build-and-test.yml", event: "push", status: "completed",
                conclusion: "cancelled", run_attempt: 1, head_sha: $sha}]}' > "$W/snap.json"
    mkdir -p "$W/tree/tests/release-escapes"
    run python3 "$ROOT/scripts/publish/release-gate.py" evaluate --manifest "$ROOT/scripts/publish/release-gate.json" \
        --tree "$W/tree" --ref v9.9.9 --snapshot "$W/snap.json"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"missing"*"build-and-test.yml"*"run 5 was cancelled"*"gh run rerun 5"* ]] || { echo "$output"; false; }
    [[ "$output" != *"failed"*"build-and-test.yml"* ]]
}

@test "the develop-red sweep looks far enough back to count three reds between overtaken runs" {
    local sweep="$ROOT/.github/workflows/develop-red-sweep.yml" walk i runs="" api="$W/api"
    walk="$(python3 -c 'import sys, yaml
steps = yaml.safe_load(open(sys.argv[1]))["jobs"]["sweep"]["steps"]
print(next(s["env"]["SMATCHET_DEVTIP_WALK_RUNS"] for s in steps if "--sweep" in s.get("run", "")))' "$sweep")"
    # Every sixth run executed, and each of those was red: the worst share of the measured pushes.
    mkdir -p "$api"
    for i in $(seq 1 100); do
        runs+="{\"id\":$i,\"head_sha\":\"s$i\",\"created_at\":\"2027-01-01T00:00:00Z\"},"
        if [ $((i % 6)) -eq 1 ]; then echo '{"jobs":[{"name":"Lane","conclusion":"failure","id":9}]}'
        else echo '{"jobs":[]}'; fi > "$api/jobs.$i"
    done
    echo "[${runs%,}]" > "$api/runs"
    cat > "$W/bin/gh" <<'SH'
#!/usr/bin/env bash
[ "$1" = api ] || exit 1
if [ "$2" = -X ]; then echo "$3 $4" >> "$W/writes"; echo 77; exit 0; fi
filter="$4"
case "$2" in
    *commits?sha=develop*) echo '[{"sha":"s1"}]' ;;
    *commits/s1/check-runs*) echo '{"check_runs":[{"name":"Lane","status":"completed","conclusion":"failure","started_at":"x","details_url":"https://github.com/o/r/actions/runs/1/job/9"}]}' ;;
    */issues*) echo '[]' ;;
    */actions/runs/1) echo '{"workflow_id":5,"event":"push"}' ;;
    */workflows/5/runs*) jq --argjson n "${2##*per_page=}" '{workflow_runs: .[:$n]}' "$W/api/runs" ;;
    */actions/runs/*/jobs*) id="${2#*/actions/runs/}"; cat "$W/api/jobs.${id%%/*}" ;;
    *) exit 1 ;;
esac | jq -r "$filter"
SH
    : > "$W/writes"
    run env PATH="$W/bin:$PATH" REPO=o/r SMATCHET_DEVTIP_WALK_RUNS="$walk" \
        bash "$ROOT/agent-layer/agents/scripts/core/develop-tip-required-green.sh" --sweep
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"opened #77: Lane"* ]] || { echo "$output"; false; }
    # Twelve runs back hold two of them: the window is what makes the difference.
    run env PATH="$W/bin:$PATH" REPO=o/r SMATCHET_DEVTIP_WALK_RUNS=12 \
        bash "$ROOT/agent-layer/agents/scripts/core/develop-tip-required-green.sh" --sweep
    [[ "$output" == *"red for 2 run(s), below 3: Lane"* ]] || { echo "$output"; false; }
}
