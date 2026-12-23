#!/usr/bin/env bats
# tests/bats/all_checks_green_fallback.bats
# ----------------------------------------------------------------------------
# When all-checks-green.yml cannot check out the gate script, an earlier green
# aggregate would stand for a head nobody re-read. The fallback step puts it back
# to pending. Runs the step's real script against a stub gh. The gate script's own
# failures are covered by the layer's tests/bats/all_checks_green.bats.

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
open(out + "/order", "w").write("%s|%s" % (steps[i - 1].get("uses", "").split("@")[0], i + 1 == len(steps) - 1))
open(out + "/self", "w", encoding="utf-8").write("%s|%s" % (steps[i]["env"]["SELF"], steps[-1]["env"]["ACG_SELF"]))
PY
    mkdir -p "$BATS_TEST_TMPDIR/bin" "$BATS_TEST_TMPDIR/empty"
    printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$@" > "$GH_LOG"\nexit "${GH_RC:-0}"\n' > "$BATS_TEST_TMPDIR/bin/gh"
    chmod +x "$BATS_TEST_TMPDIR/bin/gh"
    export GH_LOG="$BATS_TEST_TMPDIR/gh.log" REPO=o/r SHA=abc SELF="All checks green (block-on-any-red)" DETAILS_URL=https://example.invalid/run
}

run_step() { cd "$BATS_TEST_TMPDIR/empty" && PATH="$BATS_TEST_TMPDIR/bin:$PATH" run bash "$BATS_TEST_TMPDIR/step.sh"; }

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
