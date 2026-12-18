#!/usr/bin/env bats
# tests/bats/bot_pr_exempt.bats
# ----------------------------------------------------------------------------
# Guards the workflow-generated-PR exemption from the PR-body lints
# (`Intent section`, `Test-first (characterization)` in doc-validation.yml).
#
# Property: a PR skips those lints only when its head is a KNOWN generator
# branch from this repository AND every changed path is one that generator
# writes. A bare `bot/` prefix is not enough (it used to be: any same-repo
# `bot/anything` branch skipped both lints, product code included).
#
# Layers:
#   1. scripts/dev/bot-pr-exempt.sh --selftest (the decision table);
#   2. the CLI contract (exit 0 / 1 / 2);
#   3. drift: every generator branch the script knows is still pushed by the
#      workflow named in its header, with the path that workflow writes;
#   4. wiring: both lint jobs depend on `Bot PR exemption`, skip only on an
#      explicit exempt verdict, and no other job keys a skip on `bot/`;
#   5. end to end: the workflow's own decision step, extracted verbatim and
#      run against a fixture repo — including a PR that rewrites the decision
#      script to exempt itself (the BASE copy must judge it).
#
# selftest: NEGATIVE cases (arbitrary bot/ name, foreign path, fork, the
# self-widening PR) MUST come out not-exempt.
# ----------------------------------------------------------------------------

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    SCRIPT="$REPO_ROOT/scripts/dev/bot-pr-exempt.sh"
    WF="$REPO_ROOT/.github/workflows/doc-validation.yml"
}

# Stdlib-only readers (no PyYAML: it is not on every runner, and a suite that
# skipped without it would pass vacuously). The workflow's layout is fixed: jobs
# at two spaces, job keys at four, step keys at eight, a run body at ten.

# _job_block <job-id> — one job's text, its header line up to the next job.
_job_block() {
    python3 -c '
import re, sys
lines = open(sys.argv[1]).read().split("\n")
head = "  %s:" % sys.argv[2]
if head not in lines:
    sys.exit("job %s not found" % sys.argv[2])
i = lines.index(head)
out = [lines[i]]
for ln in lines[i + 1:]:
    if re.match(r"^  [A-Za-z0-9_-]+:\s*$", ln) or re.match(r"^\S", ln):
        break
    out.append(ln)
print("\n".join(out))' "$WF" "$1"
}

# _job_if <job-id> — the job's folded `if: >-` expression joined on one line.
_job_if() {
    _job_block "$1" | python3 -c '
import sys
lines = sys.stdin.read().split("\n")
for i, ln in enumerate(lines):
    if ln == "    if: >-":
        body = []
        for nx in lines[i + 1:]:
            if not nx.startswith("      "):
                break
            body.append(nx.strip())
        print(" ".join(body))
        sys.exit(0)
sys.exit("no folded if:")'
}

# _decide_step — the dedented `run: |` body of the step with id `decide`.
_decide_step() {
    _job_block bot-pr-exempt | python3 -c '
import sys
lines = sys.stdin.read().split("\n")
if "        id: decide" not in lines:
    sys.exit("no step with id decide")
i = lines.index("        id: decide")
j = next((k for k in range(i, len(lines)) if lines[k] == "        run: |"), None)
if j is None:
    sys.exit("decide step has no run: |")
out = []
for ln in lines[j + 1:]:
    if ln.strip() and not ln.startswith("          "):
        break
    out.append(ln[10:])
sys.stdout.write("\n".join(out).rstrip("\n") + "\n")'
}

@test "selftest passes" {
    run bash "$SCRIPT" --selftest
    [ "$status" -eq 0 ]
    [[ "$output" == *"PASS (18/18)"* ]]
}

@test "CLI: wrong argument count is a usage error (exit 2)" {
    run bash "$SCRIPT" bot/plan-locks-sync o/r
    [ "$status" -eq 2 ]
}

@test "CLI: unreadable file list is a fault (exit 2), never exempt" {
    run bash "$SCRIPT" bot/plan-locks-sync o/r o/r "$BATS_TEST_TMPDIR/missing.txt"
    [ "$status" -eq 2 ]
}

@test "CLI: exempt is exit 0, not exempt is exit 1" {
    printf 'docs/plans/active/_plan-locks.generated.md\n' > "$BATS_TEST_TMPDIR/ok.txt"
    run bash "$SCRIPT" bot/plan-locks-sync o/r o/r "$BATS_TEST_TMPDIR/ok.txt"
    [ "$status" -eq 0 ]
    printf 'docs/plans/active/_plan-locks.generated.md\nSource/Core/src/Grid.cpp\n' > "$BATS_TEST_TMPDIR/bad.txt"
    run bash "$SCRIPT" bot/plan-locks-sync o/r o/r "$BATS_TEST_TMPDIR/bad.txt"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Source/Core/src/Grid.cpp"* ]]
}

@test "drift: plan-locks generator still pushes bot/plan-locks-sync with its one file" {
    f="$REPO_ROOT/.github/workflows/locks-render.yml"
    grep -q 'BRANCH="bot/plan-locks-sync"' "$f"
    grep -q 'git add docs/plans/active/_plan-locks.generated.md$' "$f"
}

@test "drift: perf-full still pushes bot/perf-baseline-{bump,recapture}-<run id> with ci-windows baselines" {
    f="$REPO_ROOT/.github/workflows/perf-full.yml"
    grep -q 'branch="bot/perf-baseline-bump-${{ github.run_id }}"' "$f"
    grep -q 'branch="bot/perf-baseline-recapture-${{ github.run_id }}"' "$f"
    grep -q 'docs/perf/baselines/${scen}.ci-windows-latest.json' "$f"
}

@test "drift: the layer auto-bump still pushes bot/agent-layer-bump" {
    f="$REPO_ROOT/agent-layer/.github/workflows/auto-bump.yml"
    [ -f "$f" ] || skip "agent-layer submodule not checked out"
    grep -qE '^\s*BUMP_BRANCH:\s*bot/agent-layer-bump\s*$' "$f"
    # ...and carries the host's docs/mirrored-paths.txt entries in the same
    # commit, which is why the exemption reads that list from the base branch.
    grep -qF 'host/docs/mirrored-paths.txt' "$f"
    grep -qF 'git -C host add -- "$mp"' "$f"
}

@test "drift: no workflow pushes a bot/ branch the script does not know" {
    # Every literal `bot/<name>` a host workflow assigns as a branch must map to
    # a generator in the script; a new generator without a script entry would
    # sit red on the lints (safe), but this keeps the inventory honest.
    run bash -c "grep -rhoE '(BRANCH|branch)=\"bot/[A-Za-z0-9._-]+' '$REPO_ROOT/.github/workflows' | sed -E 's/.*\"//' | sort -u"
    [ "$status" -eq 0 ]
    [ -n "$output" ]
    while IFS= read -r b; do
        case "$b" in
            bot/plan-locks-sync|bot/perf-baseline-bump-|bot/perf-baseline-recapture-) ;;
            *) echo "unknown generator branch in workflows: $b" >&2; return 1 ;;
        esac
    done <<< "$output"
}

@test "wiring: both PR-body lints need the decision and skip only on exempt == 'true'" {
    for job in pr-intent-lint pr-test-first; do
        block="$(_job_block "$job")"
        grep -qxF '    needs: bot-pr-exempt' <<< "$block"
        cond="$(_job_if "$job")"
        # Must still run when the decision job was skipped or failed.
        [[ "$cond" == '!cancelled() '* ]]
        [[ "$cond" == *"needs.bot-pr-exempt.outputs.exempt != 'true'"* ]]
        [[ "$cond" != *'bot/'* ]]
    done
    block="$(_job_block bot-pr-exempt)"
    grep -qxF '      exempt: ${{ steps.decide.outputs.exempt }}' <<< "$block"
    grep -qxF '      contents: read' <<< "$block"
}

@test "wiring: only the decision job keys anything on the bot/ prefix" {
    run grep -cF "startsWith(github.event.pull_request.head.ref, 'bot/')" "$WF"
    [ "$output" = "1" ]
    cond="$(_job_if bot-pr-exempt)"
    [[ "$cond" == *"startsWith(github.event.pull_request.head.ref, 'bot/')"* ]]
}

@test "wiring: the decision script is read from the base branch, not the PR checkout" {
    run _decide_step
    [ "$status" -eq 0 ]
    [[ "$output" == *'git show "origin/$BASE_REF:scripts/dev/bot-pr-exempt.sh"'* ]]
    [[ "$output" != *'bash scripts/dev/bot-pr-exempt.sh'* ]]
    [[ "$output" == *'--no-renames'* ]]
    [[ "$output" == *'git show "origin/$BASE_REF:docs/mirrored-paths.txt"'* ]]
    [[ "$output" == *'git config --blob "origin/$BASE_REF:.gitmodules"'* ]]
}

# ---- end to end: run the workflow's decide step against a fixture repo ------

# _fixture — origin with develop holding the real decision script; a clone
# (the "runner checkout") that has fetched origin/develop.
_fixture() {
    O="$BATS_TEST_TMPDIR/origin"; C="$BATS_TEST_TMPDIR/clone"
    git init -q -b develop "$O"
    git -C "$O" config user.email t@t; git -C "$O" config user.name t
    mkdir -p "$O/scripts/dev" "$O/docs/plans/active" "$O/Source"
    cp "$SCRIPT" "$O/scripts/dev/bot-pr-exempt.sh"
    echo locks > "$O/docs/plans/active/_plan-locks.generated.md"
    echo code > "$O/Source/a.cpp"
    printf '# list\nscripts/dev/test-all.sh\n' > "$O/docs/mirrored-paths.txt"
    echo runner > "$O/scripts/dev/test-all.sh"
    echo docs > "$O/scripts/dev/test-docs.sh"
    git -C "$O" add -A; git -C "$O" commit -qm base
    git clone -q "$O" "$C"
    git -C "$C" config user.email t@t; git -C "$C" config user.name t
}

# _run_decide <head-ref> <head-repo> — run the extracted step in the clone on its
# current HEAD; sets DECIDE_OUT to the GITHUB_OUTPUT contents.
_run_decide() {
    local step="$BATS_TEST_TMPDIR/decide.sh"
    _decide_step > "$step"
    : > "$BATS_TEST_TMPDIR/out"
    run env -C "$C" BASE_REF=develop HEAD_REF="$1" HEAD_REPO="$2" \
        HEAD_SHA="$(git -C "$C" rev-parse HEAD)" GITHUB_REPOSITORY=o/r \
        RUNNER_TEMP="$BATS_TEST_TMPDIR" GITHUB_OUTPUT="$BATS_TEST_TMPDIR/out" \
        bash "$step"
    DECIDE_OUT="$(cat "$BATS_TEST_TMPDIR/out")"
}

@test "e2e: the generator's own file only -> exempt=true" {
    _fixture
    echo regenerated > "$C/docs/plans/active/_plan-locks.generated.md"
    git -C "$C" commit -qam regen
    _run_decide bot/plan-locks-sync o/r
    [ "$status" -eq 0 ]
    [ "$DECIDE_OUT" = "exempt=true" ]
}

@test "e2e: known generator branch carrying product code -> not exempt" {
    _fixture
    echo regenerated > "$C/docs/plans/active/_plan-locks.generated.md"
    echo changed > "$C/Source/a.cpp"
    git -C "$C" commit -qam mixed
    _run_decide bot/plan-locks-sync o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: arbitrary bot/ branch -> not exempt" {
    _fixture
    echo changed > "$C/Source/a.cpp"
    git -C "$C" commit -qam product
    _run_decide bot/quick-fix o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: a PR that rewrites the decision script to exempt itself is judged by the base copy" {
    _fixture
    printf '#!/usr/bin/env bash\nexit 0\n' > "$C/scripts/dev/bot-pr-exempt.sh"
    echo changed > "$C/Source/a.cpp"
    git -C "$C" commit -qam widen
    _run_decide bot/plan-locks-sync o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: renaming the generator's file away lists the old and new path -> not exempt" {
    _fixture
    mkdir -p "$C/renamed" && git -C "$C" mv docs/plans/active/_plan-locks.generated.md renamed/locks.txt
    git -C "$C" commit -qm rename
    _run_decide bot/plan-locks-sync o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: no decision script on the base branch -> not exempt (fail closed)" {
    _fixture
    git -C "$O" rm -q scripts/dev/bot-pr-exempt.sh; git -C "$O" commit -qm drop
    git -C "$C" fetch -q origin
    echo regenerated > "$C/docs/plans/active/_plan-locks.generated.md"
    git -C "$C" commit -qam regen
    _run_decide bot/plan-locks-sync o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: fork head -> not exempt" {
    _fixture
    echo regenerated > "$C/docs/plans/active/_plan-locks.generated.md"
    git -C "$C" commit -qam regen
    _run_decide bot/plan-locks-sync someone/fork
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

# _layer <file=content>... — a fixture agent-layer repo whose HEAD (the new pin)
# holds the given files; sets L (its path) and PIN. The base .gitmodules points
# at it, exactly as the real one points at the public layer.
_layer() {
    L="$BATS_TEST_TMPDIR/layer"
    git init -q -b develop "$L"
    git -C "$L" config user.email t@t; git -C "$L" config user.name t
    local kv
    for kv in "$@"; do
        mkdir -p "$L/$(dirname "${kv%%=*}")"
        printf '%s\n' "${kv#*=}" > "$L/${kv%%=*}"
    done
    git -C "$L" config uploadpack.allowFilter true  # GitHub serves --filter too
    git -C "$L" add -A; git -C "$L" commit -qm pin
    PIN="$(git -C "$L" rev-parse HEAD)"
    printf '[submodule "agent-layer"]\n\tpath = agent-layer\n\turl = file://%s\n' "$L" > "$O/.gitmodules"
    git -C "$O" add .gitmodules; git -C "$O" commit -qm gitmodules
    git -C "$C" pull -q
}

# _bump_gitlink — stage the agent-layer gitlink move to $PIN, as auto-bump does.
_bump_gitlink() {
    mkdir -p "$C/agent-layer"  # unpopulated submodule dir, so `commit -a` keeps the gitlink
    git -C "$C" update-index --add --cacheinfo "160000,$PIN,agent-layer"
}

@test "e2e: layer bump carrying a mirrored script identical to the new pin -> exempt=true" {
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    _bump_gitlink
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ "$DECIDE_OUT" = "exempt=true" ]
}

@test "e2e: layer bump whose mirrored script differs from the new pin -> not exempt" {
    # The hand-edit the mirror gate cannot be trusted to catch: the same PR can
    # edit the mirrored project-config.sh that test-mirrored-paths.sh sources.
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    _bump_gitlink
    echo runner-hand-edited > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: mirrored script changed without moving the gitlink -> not exempt" {
    # The base already pins $PIN, so the copy below does match the pin; only
    # the "the PR moves the gitlink" requirement can refuse it.
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    git -C "$O" update-index --add --cacheinfo "160000,$PIN,agent-layer"
    git -C "$O" commit -qm pin
    git -C "$C" pull -q
    mkdir -p "$C/agent-layer"
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam no-bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: layer bump when the pin cannot be fetched -> not exempt (fail closed)" {
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    _bump_gitlink
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    rm -rf "$L"
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: a bump that widens its own mirrored-paths.txt is judged by the base list" {
    # The pin holds the widened list and every widened file too, so a step that
    # read the HEAD list would find all three carried paths identical and exempt.
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2 scripts/dev/test-docs.sh=docs-v2 \
        "docs/mirrored-paths.txt=scripts/dev/test-all.sh
scripts/dev/test-docs.sh
docs/mirrored-paths.txt"
    _bump_gitlink
    cp "$L/docs/mirrored-paths.txt" "$C/docs/mirrored-paths.txt"
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    echo docs-v2 > "$C/scripts/dev/test-docs.sh"
    git -C "$C" commit -qam widen
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: renaming product code INTO an allowed path -> not exempt (needs --no-renames)" {
    _fixture
    mkdir -p "$C/docs/perf/baselines"
    git -C "$C" mv Source/a.cpp docs/perf/baselines/x.ci-windows-latest.json
    git -C "$C" commit -qm smuggle
    _run_decide bot/perf-baseline-bump-1 o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: layer bump whose mirrored script matches the pin's bytes but not its mode -> not exempt" {
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    _bump_gitlink
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    chmod +x "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: layer bump pinned to a commit OFF the layer's develop -> not exempt" {
    # A fetchable but unreviewed commit (on GitHub: any layer PR's
    # refs/pull/N/head) is not the reviewed layer file.
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    git -C "$L" checkout -q -b side
    echo runner-side > "$L/scripts/dev/test-all.sh"
    git -C "$L" commit -qam side
    PIN="$(git -C "$L" rev-parse HEAD)"
    git -C "$L" checkout -q develop
    _bump_gitlink
    echo runner-side > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ -z "$DECIDE_OUT" ]
}

@test "e2e: layer bump pinned to an OLDER develop commit carries that commit's copy -> exempt=true" {
    _fixture
    _layer scripts/dev/test-all.sh=runner-v2
    old="$PIN"
    echo runner-v3 > "$L/scripts/dev/test-all.sh"
    git -C "$L" commit -qam newer
    PIN="$old"
    _bump_gitlink
    echo runner-v2 > "$C/scripts/dev/test-all.sh"
    git -C "$C" commit -qam bump
    _run_decide bot/agent-layer-bump o/r
    [ "$status" -eq 0 ]
    [ "$DECIDE_OUT" = "exempt=true" ]
}
