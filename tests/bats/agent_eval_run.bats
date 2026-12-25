#!/usr/bin/env bats
# tests/bats/agent_eval_run.bats
# ----------------------------------------------------------------------------
# Bats tests for scripts/dev/agent-eval-run.sh — the agent eval runner.
#
# Uses --fake-runner (canned result, NO live tokens) to assert:
#   * the emitted JSON conforms to docs/agent-eval/result-schema.json;
#   * the before/after seam (--prompt-root) + trial count are honoured;
#   * usage errors exit 2;
#   * runner -> scorer integration: two fake runs score clean (exit 0);
#   * the real-mode findings parser (severity headings, citation fallback),
#     driven through a stub harness exe.
# Plan: docs/plans/shipped/subagent-eval-harness.md § Verification (Runner test).
#
# Requires: bash, bats, python (3.x) on PATH.
# ----------------------------------------------------------------------------

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    RUNNER="$REPO_ROOT/scripts/dev/agent-eval-run.sh"
    SCORER="$REPO_ROOT/scripts/dev/agent-eval-score.py"
    VALIDATOR="$REPO_ROOT/tests/agent-eval/validate_schema.py"
    POLICY="$REPO_ROOT/docs/agent-eval/scoring-policy.json"
    CASE="$REPO_ROOT/tests/agent-eval/code-review/cr-dpapi-secret-loss.json"
    export RUNNER SCORER VALIDATOR POLICY CASE

    # Exec-validate the interpreter (bats-coverage-02): a bare `command -v python3`
    # matches the Windows WinStore alias that exits 49 on run. Try each candidate
    # and skip cleanly when none works.
    PY=""
    for c in python3 python py; do
        if command -v "$c" >/dev/null 2>&1 && "$c" -c "" >/dev/null 2>&1; then PY="$c"; break; fi
    done
    export PY
    [ -n "$PY" ] || skip "no working python interpreter"

    WORK="$BATS_TEST_TMPDIR"
    export WORK
}

@test "fake-runner writes a result that validates against result-schema.json" {
    out="$WORK/r.json"
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --out="$out"
    [ "$status" -eq 0 ]
    [ -f "$out" ]
    run "$PY" "$VALIDATOR" "$REPO_ROOT/docs/agent-eval/result-schema.json" "$out"
    [ "$status" -eq 0 ]
    [[ "$output" == *"OK"* ]]
}

@test "result records caseId, fake-runner harness, and prompt-root" {
    out="$WORK/r.json"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --out="$out"
    run "$PY" -c 'import json,sys; d=json.load(open(sys.argv[1],encoding="utf-8")); print(d["caseId"], d["harness"], d["promptRoot"])' "$out"
    [ "$status" -eq 0 ]
    [[ "$output" == *"cr-dpapi-secret-loss"* ]]
    [[ "$output" == *"fake-runner"* ]]
}

@test "--trials=3 produces exactly 3 trials" {
    out="$WORK/r.json"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --trials=3 --out="$out"
    run "$PY" -c 'import json,sys; print(len(json.load(open(sys.argv[1],encoding="utf-8"))["trials"]))' "$out"
    [ "$status" -eq 0 ]
    [ "$output" -eq 3 ]
}

@test "space-form flags (--out PATH) parse identically to --out=PATH" {
    out="$WORK/space.json"
    run bash "$RUNNER" "$CASE" --prompt-root "$REPO_ROOT" --fake-runner --out "$out"
    [ "$status" -eq 0 ]
    [ -f "$out" ]
}

@test "missing prompt-root yields exit 2" {
    run bash "$RUNNER" "$CASE" --fake-runner --out="$WORK/r.json"
    [ "$status" -eq 2 ]
    [[ "$output" == *"prompt-root"* ]]
}

@test "missing case file yields exit 2" {
    run bash "$RUNNER" --prompt-root="$REPO_ROOT" --fake-runner
    [ "$status" -eq 2 ]
}

@test "unknown flag yields exit 2" {
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --bogus
    [ "$status" -eq 2 ]
    [[ "$output" == *"unknown flag"* ]]
}

@test "non-integer trials yields exit 2" {
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --trials=abc
    [ "$status" -eq 2 ]
}

@test "runner emits the result path on the last stdout line" {
    out="$WORK/r.json"
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --out="$out"
    [ "$status" -eq 0 ]
    last="$(printf '%s\n' "$output" | tail -n 1)"
    [ "$last" = "$out" ]
}

# ---------- runner -> scorer integration (no live tokens) ----------

@test "two fake runs of the same case score clean (exit 0)" {
    base="$WORK/base.json"
    head="$WORK/head.json"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --out="$base"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --out="$head"

    # Fake judge so judge dimensions resolve deterministically.
    cat > "$WORK/judge.py" <<'JUDGE'
import json, sys
json.load(sys.stdin)
print(json.dumps({"score": 0.9}))
JUDGE
    jpath="$WORK/judge.py"
    if command -v cygpath >/dev/null 2>&1; then jpath="$(cygpath -m "$jpath")"; fi

    run "$PY" "$SCORER" "$base" "$head" --policy "$POLICY" --judge-cmd "$PY $jpath"
    [ "$status" -eq 0 ]
    [[ "$output" == *"No regressions."* ]]
}

# ---------- real-mode findings parser (stub harness exe, no live tokens) ----------
# The claude-print adapter runs "$EXE" -p "<packet>"; a stub exe that prints a
# canned review drives the real-mode parser without a model. It ignores its working
# directory, so these runs pass --checkout=none (the checkout has its own cases below).

# make_stub_exe <review-file> — writes $WORK/stub-claude that prints the file.
make_stub_exe() {
    local review="$1"
    STUB="$WORK/stub-claude"
    printf '#!/usr/bin/env bash\ncat %q\n' "$review" > "$STUB"
    chmod +x "$STUB"
}

# findings_of <result.json> — one "severity file line" row per trial-0 finding,
# then "parser=<runMeta.parserByTrial[0]>". Fails on a summary over 200 chars.
findings_of() {
    "$PY" - "$1" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
for f in d["trials"][0]["findings"]:
    assert len(f["summary"]) <= 200, f["summary"]
    print(f.get("severity"), f.get("file"), f.get("line"))
print("parser=%s" % d["runMeta"]["parserByTrial"][0])
PY
}

# parse_review — runs the review text on stdin through the real-mode runner
# against $CASE and prints findings_of for the result.
parse_review() {
    local review="$WORK/review-stdin.md"
    cat > "$review"
    make_stub_exe "$review"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --exe="$STUB" --checkout=none --out="$WORK/parsed.json" >/dev/null
    findings_of "$WORK/parsed.json"
}

@test "real mode: severity headings parse one finding per bullet, evidence and clean sections skipped" {
    review="$WORK/review.md"
    cat > "$review" <<'REVIEW'
Reviewed the diff against the checklist.

## Critical

## High
- Source/Core/src/secrets/Store.cpp:120 — DPAPI blob is dropped on re-save, so the stored secret is lost.
  Evidence: Source/Core/src/secrets/Store.cpp:98 reads the blob, Source/Core/src/secrets/Store.cpp:131
  writes an empty one.
  - Caller: Source/Core/src/secrets/Settings.cpp:44
  ```cpp
  // Source/Core/src/secrets/Store.cpp:131
  ## not a heading
  ```

## Medium
- None

## Low / Nits
* Source/Core/src/secrets/Store.h:12 — comment names the old function.

## Verified clean
- Ownership: Source/Core/src/secrets/Store.cpp:60 releases on every path.
- Threading: Source/Core/src/secrets/Store.cpp:75 holds the lock.
```text
## High
- Source/Core/src/fake.cpp:1 inside a fence is not a finding
```

## Outcome: applied

## Self-improvement
- Checklist could name Source/Core/src/secrets/Store.cpp:120 style re-save paths.
REVIEW
    make_stub_exe "$review"
    out="$WORK/r.json"
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --exe="$STUB" --checkout=none --out="$out"
    [ "$status" -eq 0 ]
    run "$PY" "$VALIDATOR" "$REPO_ROOT/docs/agent-eval/result-schema.json" "$out"
    [ "$status" -eq 0 ]
    run findings_of "$out"
    [ "$status" -eq 0 ]
    [ "$output" = "high Source/Core/src/secrets/Store.cpp 120
low Source/Core/src/secrets/Store.h 12
parser=headings" ]
}

# Each output shape below is tested in both directions: a review whose
# findings must all count, and one whose bullets must all be dropped.

@test "real mode: empty-section markers under severity headings yield zero findings" {
    run parse_review <<'REVIEW'
## Critical
- No critical findings.

## High
No findings.

## Medium
- None: the diff is clean.
- None
  The shift loop stays in bounds.
- None — the loop at Source/Core/include/SmatchetUI.h:410 is bounds-safe.
- No findings (checked Source/Core/include/SmatchetUI.h:415).

## Low / Nits
- Nothing to report.
- _n/a_
- No findings in this category.
- No issues identified.
- None identified.
- None at this severity.
- No high-severity findings.
- No critical or high findings.
- Nothing to flag.
- No new findings.
- None that meet the bar.
- **None**
- No high or medium findings.
- No new or additional issues.
- None reported.
- Nothing to note.
- No findings in this diff.
- No issues found in this diff.
- None identified in this change.
- No critical issues found in the changed code.
- No genuine correctness bugs.
- No genuine correctness bugs found.

## Verified clean
- Source/Core/src/secrets/Store.cpp:60 releases on every path.

## Outcome: applied
REVIEW
    [ "$status" -eq 0 ]
    [ "$output" = "parser=headings" ]
}

@test "real mode: findings that start like an empty-section marker still count" {
    run parse_review <<'REVIEW'
## High
- None of the three callers holds mLock before calling Flush().
- Nothing releases the DPAPI handle on the early-return path.
- No bounds check on idx before the shift loop.
- No other caller checks the return value of Protect().
- Nothing in the destructor frees the buffer.
- No issue key is validated before the PATCH at Source/Core/src/JiraClient.cpp:210.
- No issue-type check before Source/Core/src/JiraClient.cpp:240 dereferences it.
- No problem details are logged when Source/Core/src/Replay.cpp:88 drops a write.
- No bug-tracker id reaches Source/Core/src/PlaneClient.cpp:55.
- No findings-cache invalidation after Source/Core/src/Grid.cpp:300.
- None in the code path at Source/Core/src/Grid.cpp:310 checks the row bound.
REVIEW
    [ "$status" -eq 0 ]
    [ "$output" = "high None None
high None None
high None None
high None None
high None None
high Source/Core/src/JiraClient.cpp 210
high Source/Core/src/JiraClient.cpp 240
high Source/Core/src/Replay.cpp 88
high Source/Core/src/PlaneClient.cpp 55
high Source/Core/src/Grid.cpp 300
high Source/Core/src/Grid.cpp 310
parser=headings" ]
}

@test "real mode: decorated and indented headings still open and close sections" {
    run parse_review <<'REVIEW'
## **High** (1)
- Source/Core/src/secrets/Store.cpp:120 — secret lost on re-save.
 ## Verified clean
- Source/Core/src/secrets/Store.cpp:60 releases on every path.
## Low / Nits — 1
- Source/Core/src/secrets/Store.h:12 — stale comment.
REVIEW
    [ "$status" -eq 0 ]
    [ "$output" = "high Source/Core/src/secrets/Store.cpp 120
low Source/Core/src/secrets/Store.h 12
parser=headings" ]
}

@test "real mode: a # line at a bullet's content column is wrapped text, not a heading" {
    run parse_review <<'REVIEW'
## High
- a.cpp:1 — real finding
  # shell prompt line inside a wrapped bullet
- b.cpp:2 — second
## Verified clean
- c.cpp:3
REVIEW
    [ "$status" -eq 0 ]
    [ "$output" = "high a.cpp 1
high b.cpp 2
parser=headings" ]
}

@test "real mode: no severity heading scans citations outside the evidence sections" {
    run parse_review <<'REVIEW'
## Findings
- [P1] Plaintext PAT erased before encrypt succeeds — Source_Core/src/ConfigManager.cpp:374

Finding 2 (LOW) — Source_Core/src/ConfigManager.cpp:390

### 3. Source_Core/src/ConfigManager.cpp:402 — same pattern for plane_api_key
If ProtectSecretForConfig fails, the only copy of the key is lost.

## Verified clean
- Source_Core/src/ConfigManager.cpp:380 mcp_auth_token guard is correct.

## Outcome: applied

## Self-improvement
- Checklist could name Source_Core/src/ConfigManager.cpp:374 style erase-before-encrypt paths.
REVIEW
    [ "$status" -eq 0 ]
    [ "$output" = "info Source_Core/src/ConfigManager.cpp 374
info Source_Core/src/ConfigManager.cpp 390
info Source_Core/src/ConfigManager.cpp 402
parser=citations" ]
}

@test "real mode: a clean review with no severity heading scores finding_count 1.0 on a 0-finding case" {
    # The contract's clean shape: "no findings" + ## Verified clean + ## Outcome.
    # No severity heading, so the citation scan runs, but it must skip the
    # Verified-clean evidence citations.
    clean_case="$REPO_ROOT/tests/agent-eval/code-review/cr-recentlru-false-positive.json"
    review="$WORK/clean-noseverity.md"
    cat > "$review" <<'REVIEW'
No findings: the shift loop is bounds-safe.

## Verified clean
- Bounds: Source/Core/include/SmatchetUI.h:410 stops at size() - 1.
- Ordering: Source/Core/include/SmatchetUI.h:415 moves the hit to the front.

## Outcome: applied
REVIEW
    make_stub_exe "$review"
    base="$WORK/base.json"
    head="$WORK/head.json"
    bash "$RUNNER" "$clean_case" --prompt-root="$REPO_ROOT" --fake-runner --out="$base"
    bash "$RUNNER" "$clean_case" --prompt-root="$REPO_ROOT" --exe="$STUB" --checkout=none --out="$head"
    run findings_of "$head"
    [ "$status" -eq 0 ]
    [ "$output" = "parser=citations" ]

    cat > "$WORK/judge.py" <<'JUDGE'
import json, sys
json.load(sys.stdin)
print(json.dumps({"score": 0.9}))
JUDGE
    jpath="$WORK/judge.py"
    if command -v cygpath >/dev/null 2>&1; then jpath="$(cygpath -m "$jpath")"; fi
    run "$PY" "$SCORER" "$base" "$head" --policy "$POLICY" --judge-cmd "$PY $jpath"
    [ "$status" -eq 0 ]
    [[ "$output" == *"| \`finding_count\` | objective | 1.000 | 1.000 |"* ]]
    [[ "$output" == *"No regressions."* ]]
}

@test "real mode: heading-less output falls back to the per-line citation scan" {
    review="$WORK/plain.txt"
    cat > "$review" <<'REVIEW'
The secret is lost at Source/Core/src/secrets/Store.cpp:120 on re-save.
Nothing else stood out.
See also Source/Core/src/secrets/Store.h:12.
REVIEW
    make_stub_exe "$review"
    out="$WORK/r.json"
    run bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --exe="$STUB" --checkout=none --out="$out"
    [ "$status" -eq 0 ]
    run "$PY" "$VALIDATOR" "$REPO_ROOT/docs/agent-eval/result-schema.json" "$out"
    [ "$status" -eq 0 ]
    run findings_of "$out"
    [ "$status" -eq 0 ]
    [ "$output" = "info Source/Core/src/secrets/Store.cpp 120
info Source/Core/src/secrets/Store.h 12
parser=citations" ]
}

@test "fake-runner records the reference parser for every trial" {
    out="$WORK/r.json"
    bash "$RUNNER" "$CASE" --prompt-root="$REPO_ROOT" --fake-runner --trials=2 --out="$out"
    run "$PY" -c 'import json,sys; print(json.load(open(sys.argv[1],encoding="utf-8"))["runMeta"]["parserByTrial"])' "$out"
    [ "$status" -eq 0 ]
    [ "$output" = "['reference', 'reference']" ]
}

@test "every code-review case packet requests the headings the real-mode parser reads" {
    # The claude-print adapter sends delegationPacket as the whole prompt, so a
    # packet that omits the severity headings sends live runs to the coarse
    # citation fallback (runMeta.parserByTrial = "citations").
    run "$PY" - "$REPO_ROOT/tests/agent-eval/code-review" <<'PY'
import glob, json, os, sys
need = ["## Critical", "## High", "## Medium", "## Low / Nits", "## Verified clean", "## Outcome:"]
paths = sorted(glob.glob(os.path.join(sys.argv[1], "*.json")))
assert paths, "no code-review cases found"
bad = []
for p in paths:
    case = json.load(open(p, encoding="utf-8"))
    if case.get("agent") != "code-review":
        continue
    missing = [h for h in need if h not in case["delegationPacket"]]
    if missing:
        bad.append("%s: missing %s" % (os.path.basename(p), ", ".join(missing)))
print("\n".join(bad) if bad else "ok %d" % len(paths))
sys.exit(1 if bad else 0)
PY
    [ "$status" -eq 0 ]
    [[ "$output" == "ok "* ]]
}

# ---------- era checkout (--checkout) ----------
# A small host repository with two eras of docs, and the runner copied into it so its
# repo root is that repository. `old` is the case's repoRef; `new` is the prompt side.

make_era_repo() {
    unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR
    HOST="$WORK/host"
    export TMPDIR="$WORK/tmp"   # the runner's scratch directory, asserted empty afterwards
    mkdir -p "$TMPDIR"
    LAYER="$WORK/layer-src"
    G=(git -c user.email=t@t -c user.name=t -c protocol.file.allow=always)
    git init -q -b main "$LAYER"
    echo "layer rules v1" > "$LAYER/RULES.md"
    "${G[@]}" -C "$LAYER" add -A
    "${G[@]}" -C "$LAYER" commit -qm v1
    PIN1="$(git -C "$LAYER" rev-parse HEAD)"

    git init -q -b main "$HOST"
    mkdir -p "$HOST/scripts/dev" "$HOST/docs/guides" "$HOST/Source/Core"
    cp "$RUNNER" "$HOST/scripts/dev/"
    mkdir -p "$HOST/docs/agent-rules"
    echo "stale rule" > "$HOST/docs/agent-rules/ship-loops.md"
    echo "root old" > "$HOST/AGENTS.md"
    echo "gone in the new era" > "$HOST/docs/guides/retired.md"
    echo "int buggy;" > "$HOST/Source/Core/a.cpp"
    "${G[@]}" -C "$HOST" add -A
    "${G[@]}" -C "$HOST" commit -qm old
    OLD="$(git -C "$HOST" rev-parse HEAD)"

    echo "root new" > "$HOST/AGENTS.md"
    git -C "$HOST" rm -qr docs/guides/retired.md docs/agent-rules
    mkdir -p "$HOST/docs/guides"
    echo "checklist new" > "$HOST/docs/guides/review-checklist.md"
    echo "leaf new" > "$HOST/Source/Core/AGENTS.md"
    echo "int fixed;" > "$HOST/Source/Core/a.cpp"
    "${G[@]}" -C "$HOST" submodule --quiet add "$LAYER" agent-layer
    "${G[@]}" -C "$HOST" add -A
    "${G[@]}" -C "$HOST" commit -qm new
    NEW="$(git -C "$HOST" rev-parse HEAD)"

    ECASE="$WORK/case.json"
    "$PY" - "$CASE" "$ECASE" "$OLD" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
d["repoRef"] = sys.argv[3]
json.dump(d, open(sys.argv[2], "w", encoding="utf-8"))
PY
    # The stub reports what a reviewer in that directory would read.
    STUB="$WORK/stub-era"
    cat > "$STUB" <<'STUBEOF'
#!/usr/bin/env bash
echo "head=$(git rev-parse HEAD)"
echo "root=$(cat AGENTS.md)"
echo "code=$(cat Source/Core/a.cpp)"
echo "leaf=$(cat Source/Core/AGENTS.md 2>&1)"
echo "checklist=$(cat docs/guides/review-checklist.md 2>&1)"
echo "retired=$(ls docs/guides | grep -c retired)"
echo "layer=$(cat agent-layer/RULES.md 2>&1)"
echo "claude=$(cat .claude/CLAUDE.md)"
echo "claude-leaf=$(cat Source/Core/CLAUDE.md 2>&1)"
echo "stale-rules=$(ls docs/agent-rules 2>/dev/null | wc -l | tr -d ' ')"
echo "status=[$(git status --porcelain)]"
echo "diff=[$(git diff HEAD --stat)]"
STUBEOF
    chmod +x "$STUB"
}

era_run() { run bash "$HOST/scripts/dev/agent-eval-run.sh" "$ECASE" --exe="$STUB" --out="$WORK/era.json" "$@"; }

# era_out — the stub's output, then the recorded era and pin.
era_out() {
    "$PY" -c 'import json,sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
print(d["trials"][0]["output"] + "era=%s pin=%s" % (d["runMeta"].get("eraCommit"), d["runMeta"].get("layerPin")))' "$WORK/era.json"
}

@test "real mode runs in the case's repoRef with the prompt side's docs and layer, hidden from git" {
    make_era_repo
    era_run --prompt-root="$HOST"
    echo "$output"
    [ "$status" -eq 0 ]
    run era_out
    echo "$output"
    grep -qx "head=$OLD" <<<"$output"
    grep -qx "code=int buggy;" <<<"$output"
    grep -qx "root=root new" <<<"$output"
    grep -qx "leaf=leaf new" <<<"$output"
    grep -qx "checklist=checklist new" <<<"$output"
    grep -qx "retired=0" <<<"$output"
    grep -qx "layer=layer rules v1" <<<"$output"
    grep -qxF "status=[]" <<<"$output"
    grep -qxF "diff=[]" <<<"$output"
    grep -qx "era=$NEW pin=$PIN1" <<<"$output"
    "$PY" "$VALIDATOR" "$REPO_ROOT/docs/agent-eval/result-schema.json" "$WORK/era.json"
    # Claude Code loads CLAUDE.md files, which are generated and never committed.
    grep -qx "claude=@../AGENTS.md" <<<"$output"
    grep -qx "claude-leaf=@AGENTS.md" <<<"$output"
    # repoRef's own copy of a path that later moved into the layer is gone.
    grep -qx "stale-rules=0" <<<"$output"
    [ -z "$(ls -A "$TMPDIR")" ]
}

@test "the agent cannot see commits after repoRef, and its git writes stay out of this clone" {
    make_era_repo
    git -C "$HOST" worktree add -q "$WORK/sibling"
    mv "$WORK/sibling" "$WORK/sibling-away"
    before="$(git -C "$HOST" for-each-ref; git -C "$HOST" worktree list)"
    cat > "$STUB" <<'STUBEOF'
#!/usr/bin/env bash
echo "commits=$(git log --all --format=%H | wc -l | tr -d ' ')"
git branch leaked
echo edit >> Source/Core/a.cpp
git -c user.email=t@t -c user.name=t stash -q
STUBEOF
    era_run --prompt-root="$HOST"
    echo "$output"
    [ "$status" -eq 0 ]
    run era_out
    grep -qx "commits=1" <<<"$output"
    [ "$(git -C "$HOST" for-each-ref; git -C "$HOST" worktree list)" = "$before" ]
}

@test "the overlay is hidden from git status by a file that ripgrep does not read" {
    make_era_repo
    printf '%s\n' '#!/usr/bin/env bash' 'echo "ignored=$(grep -vc "^#" .git/info/exclude 2>/dev/null)"' \
        'echo "excludes=$(grep -c agent-layer/RULES.md "$(git config core.excludesFile)")"' \
        '! command -v rg >/dev/null || echo "rg=$(rg -l "layer rules" .)"' > "$STUB"
    era_run --prompt-root="$HOST"
    [ "$status" -eq 0 ]
    run era_out
    echo "$output"
    grep -qE "^ignored=0?$" <<<"$output"
    grep -qx "excludes=1" <<<"$output"
    ! grep -q '^rg=' <<<"$output" || grep -qx "rg=./agent-layer/RULES.md" <<<"$output"
}

@test "a checkout that cannot be built says why" {
    make_era_repo
    tree="$(git -C "$HOST" rev-parse "$OLD:Source/Core/a.cpp")"
    rm -f "$HOST/.git/objects/${tree:0:2}/${tree:2}"
    era_run --prompt-root="$HOST"
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAIL: could not check out "*"$OLD"*"Source/Core/a.cpp"* ]]
}

@test "an inherited GIT_DIR does not redirect the checkout into the caller's repository" {
    make_era_repo
    GIT_DIR="$HOST/.git" era_run --prompt-root="$HOST"
    [ "$status" -eq 0 ]
    [ "$(git -C "$HOST" rev-parse HEAD)" = "$NEW" ]
    [ -z "$(git -C "$HOST" status --porcelain)" ]
}

@test "a layer mount left over from another era is not used for a commit without one" {
    make_era_repo
    git -C "$HOST" checkout -q "$OLD" 2>/dev/null
    [ -e "$HOST/agent-layer/.git" ]
    era_run --prompt-root="$HOST"
    echo "$output"
    [ "$status" -eq 0 ]
    run era_out
    grep -qx "era=$OLD pin=" <<<"$output"
}

@test "each trial starts from a fresh checkout" {
    make_era_repo
    printf '#!/usr/bin/env bash\nls -a | grep -c left-behind\ntouch left-behind\n' > "$STUB"
    era_run --prompt-root="$HOST" --trials=2
    [ "$status" -eq 0 ]
    run "$PY" -c 'import json,sys
print([t["output"].strip() for t in json.load(open(sys.argv[1], encoding="utf-8"))["trials"]])' "$WORK/era.json"
    [ "$output" = "['0', '0']" ]
}

@test "a terminated run stops its harness and removes its directory" {
    make_era_repo
    printf '#!/usr/bin/env bash\necho $$ > "%s"\nexec sleep 60\n' "$WORK/pid" > "$STUB"
    bash "$HOST/scripts/dev/agent-eval-run.sh" "$ECASE" --exe="$STUB" --out="$WORK/era.json" \
        --prompt-root="$HOST" >/dev/null 2>&1 3>&- &
    runner=$!
    for _ in $(seq 100); do [ ! -s "$WORK/pid" ] || break; sleep 0.2; done
    [ -s "$WORK/pid" ]
    kill -TERM "$runner"
    rc=0; wait "$runner" || rc=$?
    [ "$rc" -eq 143 ]
    ! kill -0 "$(cat "$WORK/pid")" 2>/dev/null || false
    [ -z "$(ls -A "$TMPDIR")" ]
}

@test "uncommitted edits in the prompt root or its layer are announced" {
    make_era_repo
    echo edited >> "$HOST/agent-layer/RULES.md"
    era_run --prompt-root="$HOST"
    [ "$status" -eq 0 ]
    [[ "$output" == *"WARN: "*"uncommitted"* ]]
    git -C "$HOST/agent-layer" checkout -q RULES.md
    echo edited >> "$HOST/AGENTS.md"
    era_run --prompt-root="$HOST"
    [[ "$output" == *"WARN: "*"uncommitted"* ]]
}

@test "the default takes the layer commit mounted in the prompt root, not the host's pin" {
    make_era_repo
    echo "layer rules v2" > "$HOST/agent-layer/RULES.md"
    "${G[@]}" -C "$HOST/agent-layer" commit -qam v2
    era_run --prompt-root="$HOST"
    [ "$status" -eq 0 ]
    [[ "$output" != *WARN* ]]
    run era_out
    grep -qx "layer=layer rules v2" <<<"$output"
    # An explicit era uses the pin that commit records.
    era_run --prompt-root="$HOST" --checkout "$NEW"
    [ "$status" -eq 0 ]
    run era_out
    grep -qx "layer=layer rules v1" <<<"$output"
}

@test "an era before the layer existed gets no layer, and a relative --exe still runs" {
    make_era_repo
    cd "$WORK"
    run bash "$HOST/scripts/dev/agent-eval-run.sh" "$ECASE" --exe=./stub-era --out="$WORK/era.json" \
        --prompt-root=host --checkout="$OLD"
    echo "$output"
    [ "$status" -eq 0 ]
    run era_out
    grep -qx "root=root old" <<<"$output"
    grep -qx "retired=1" <<<"$output"
    grep -qx "stale-rules=1" <<<"$output"
    grep -q "layer=cat: " <<<"$output"
    grep -qx "era=$OLD pin=" <<<"$output"
}

@test "--checkout=none runs in the caller's directory and records no era" {
    make_era_repo
    cd "$HOST"
    era_run --prompt-root="$HOST" --checkout=none
    [ "$status" -eq 0 ]
    run era_out
    grep -qx "head=$NEW" <<<"$output"
    grep -qx "era=None pin=None" <<<"$output"
}

@test "a failed run and a repoRef this clone lacks both leave nothing behind" {
    make_era_repo
    printf '#!/usr/bin/env bash\nexit 3\n' > "$STUB"
    era_run --prompt-root="$HOST"
    [ "$status" -eq 1 ]
    [ -z "$(ls -A "$TMPDIR")" ]
    sed -i.bak "s/$OLD/0123456789012345678901234567890123456789/" "$ECASE"
    era_run --prompt-root="$HOST"
    [ "$status" -eq 1 ]
    [[ "$output" == *"is not in this clone"*"git fetch origin refs/pull/<n>/head"*"--checkout=none"* ]]
    [ -z "$(ls -A "$TMPDIR")" ]
}

@test "a prompt root inside a checkout, and an unknown --checkout commit, are refused" {
    make_era_repo
    era_run --prompt-root="$HOST/docs"
    [ "$status" -eq 1 ]
    [[ "$output" == *"--checkout="* ]]
    era_run --prompt-root="$HOST" --checkout=no-such-ref
    [ "$status" -eq 2 ]
}
