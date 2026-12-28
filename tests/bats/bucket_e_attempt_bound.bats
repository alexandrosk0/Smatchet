#!/usr/bin/env bats
# tests/bats/bucket_e_attempt_bound.bats
# ----------------------------------------------------------------------------
# Pins the per-attempt bound of the `Bucket-E UI tests (Mesa headless GL)` run
# step in .github/workflows/build-and-test.yml, and the no-pipe rule for every
# CI caller of a `--spawn` run.
#
# The defect (infra 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child;
# PR #2705, job 149856950053): the step captured each attempt with
# `out="$(timeout 520 ./Smatchet.exe … --spawn … 2>&1)"`. `timeout` kills only
# the parent CLI. The --spawn child inherits the parent's stdout/stderr (the
# write end of the `$(…)` pipe: CliSpawn.cpp CreateProcessA passes
# bInheritHandles=TRUE), so a hung child that outlived the parent kept the
# substitution waiting for EOF. The taskkill reap after it never ran, attempts 2
# and 3 never started, and the job sat silent until its 50-minute cap.
#
# The cases below run the REAL step script (extracted from the workflow with
# PyYAML, its 1320 s bound rewritten to 2 s) against a stub `Smatchet.exe` that
# backgrounds a long `sleep` holding its stdout (the hung child) and then hangs
# itself, with a stub `taskkill` on PATH that records each call and kills the
# stub's orphans. They assert the attempt is killed at its bound, logged as a
# timeout, reaped, and retried like a collapse, and that the step's wall-clock
# stays bounded. A control case shows the old `$(…)` shape wedging on the same
# stub. A lint case holds every workflow and every script under scripts/ to a
# file-backed capture of a --spawn run.
#
# selftest: asserts-failure — the hang cases assert the timeout / broken path
# and a bounded wall-clock, not just a pass.
#
# Requires: bash, coreutils `timeout`, python3 + PyYAML, bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips or fails.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    WF="$REPO_ROOT/.github/workflows/build-and-test.yml"
    PY3="$(command -v python3 || true)"
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/bucket-e-bound.XXXXXX")"
    export SANDBOX
    ORPHANS="$SANDBOX/orphans"
    export ORPHANS
    : > "$ORPHANS"
}

# Per-case prerequisites, so a host without one skips only the cases that need it (the wrapper
# fails a run in which every case skipped).
_need_yaml() {
    [ -n "$PY3" ] || skip "python3 not on PATH"
    "$PY3" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
}
_need_stub_host() {
    _need_yaml
    command -v timeout >/dev/null 2>&1 || skip "coreutils timeout not on PATH"
    command -v setsid >/dev/null 2>&1 || skip "setsid not on PATH"
}

teardown() {
    local pid
    if [ -f "${ORPHANS:-}" ]; then
        while read -r pid; do
            [ -n "$pid" ] && kill "$pid" 2>/dev/null
        done < "$ORPHANS"
    fi
    [ -n "${SANDBOX:-}" ] && rm -rf "$SANDBOX"
    return 0
}

# _extract_step <step-name-substring> <out> — write the step's `run:` script to <out>,
# with `${{ github.workspace }}` pointed at $SANDBOX/ws.
_extract_step() {
    "$PY3" - "$WF" "$1" "$2" "$SANDBOX/ws" <<'EOF'
import sys, yaml
wf, name, out, ws = sys.argv[1:5]
jobs = yaml.safe_load(open(wf, encoding="utf-8"))["jobs"]
steps = [s for j in jobs.values() for s in j.get("steps", []) if name in str(s.get("name", ""))]
assert len(steps) == 1, "expected exactly one step named like %r, got %d" % (name, len(steps))
script = steps[0]["run"].replace("${{ github.workspace }}", ws)
assert "${{" not in script, "unhandled expression left in the step script"
open(out, "w", encoding="utf-8").write(script)
EOF
}

# _mk_workspace — a fake checkout: the real scripts/ (the helper lib + count parser), a
# working dir for the step, and stub `taskkill` / `python` on $SANDBOX/bin.
_mk_workspace() {
    mkdir -p "$SANDBOX/ws/build/ninja-ui-test-msvc" "$SANDBOX/bin"
    ln -s "$REPO_ROOT/scripts" "$SANDBOX/ws/scripts"
    # taskkill: log the call, then reap what the stub exe left behind (the process tree).
    cat > "$SANDBOX/bin/taskkill" <<'EOF'
#!/usr/bin/env bash
echo "taskkill $*" >> "$SANDBOX/taskkill.log"
while read -r pid; do [ -n "$pid" ] && kill "$pid" 2>/dev/null; done < "$ORPHANS"
exit 0
EOF
    printf '#!/usr/bin/env bash\nexec %q "$@"\n' "$PY3" > "$SANDBOX/bin/python"
    chmod +x "$SANDBOX/bin/taskkill" "$SANDBOX/bin/python"
}

# _mk_exe <hang-attempts> — the stub Smatchet.exe. On attempts 1..<hang-attempts> it prints
# the parent's [spawn] lines, backgrounds a `sleep` holding its stdout/stderr (the hung --spawn
# child), and hangs; on a later attempt it prints a passing ui_test.run envelope and exits 0.
_mk_exe() {
    cat > "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe" <<EOF
#!/usr/bin/env bash
n=\$(( \$(cat "$SANDBOX/count" 2>/dev/null || echo 0) + 1 ))
echo "\$n" > "$SANDBOX/count"
echo "[spawn] launching ephemeral instance on port 58225 ..."
if [ "\$n" -le $1 ]; then
    # setsid: like the real --spawn child on Windows, the sleeper sits outside the process group
    # that coreutils \`timeout\` signals, so only the parent dies at the bound.
    setsid sleep 300 3>&- &
    echo "\$!" >> "$ORPHANS"
    exec sleep 300 3>&-
fi
printf '%s\n' '{"command":"ui_test.run","data":{"failed":0,"passed":7,"tested":7},"ok":true}'
exit 0
EOF
    chmod +x "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe"
}

# _run_lane_integrity — the blocking step that reads the sentinel; sets RC and OUT.
_run_lane_integrity() {
    _extract_step "Lane-integrity — bucket-E did not pass-nothing" "$SANDBOX/lane.sh"
    RC=0
    OUT="$(SMATCHET_LANE_STATUS_FILE="$SANDBOX/ws/build/tmp/lane-status" GITHUB_STEP_SUMMARY="$SANDBOX/summary" \
        bash -eo pipefail "$SANDBOX/lane.sh" 2>&1)" || RC=$?
}

# _run_step <cap-secs> — run the extracted step the way Actions does (bash -eo pipefail) from
# its working directory, with the 1320 s bound cut to 2 s; sets RC, ELAPSED and OUT.
_run_step() {
    _extract_step "Run bucket-E ImGui Test Engine scenario" "$SANDBOX/step.sh"
    grep -q '^ *attempt_bound_secs=1320$' "$SANDBOX/step.sh"
    sed -i 's/^\( *\)attempt_bound_secs=1320$/\1attempt_bound_secs=2/' "$SANDBOX/step.sh"
    if [ -n "${DEADLINE_MS:-}" ]; then
        grep -q '^ *deadline_ms=1200000$' "$SANDBOX/step.sh"
        sed -i "s/^\( *\)deadline_ms=1200000$/\1deadline_ms=$DEADLINE_MS/" "$SANDBOX/step.sh"
    fi
    local start=$SECONDS
    RC=0
    (
        cd "$SANDBOX/ws/build/ninja-ui-test-msvc" &&
            PATH="$SANDBOX/bin:$PATH" SMATCHET_LANE_STATUS_FILE="$SANDBOX/ws/build/tmp/lane-status" \
                timeout "$1" bash -eo pipefail "$SANDBOX/step.sh"
    ) > "$SANDBOX/out" 2>&1 < /dev/null 3>&- || RC=$?
    ELAPSED=$((SECONDS - start))
    OUT="$(cat "$SANDBOX/out")"
}

@test "control: the old \$(timeout ...) capture wedges when the --spawn child outlives a killed parent" {
    _need_stub_host
    _mk_workspace
    _mk_exe 9
    local start=$SECONDS rc=0
    # The pre-fix shape, bounded only by this test's own outer cap of 8 s.
    timeout 8 bash -c 'out="$(timeout 2 "$1" cmd ui_test.run --spawn --yes 2>&1)"' _ \
        "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe" > /dev/null 2>&1 < /dev/null 3>&- || rc=$?
    # The inner `timeout 2` fired, yet the capture still sat until the outer cap killed it.
    [ "$rc" -eq 124 ]
    [ $((SECONDS - start)) -ge 7 ]
}

@test "a hung attempt is killed at its bound, logged as a timeout, reaped, and retried; all-hung ends broken" {
    _need_stub_host
    _mk_workspace
    _mk_exe 9
    _run_step 120
    echo "$OUT"
    echo "elapsed=${ELAPSED}s rc=$RC"
    # Bounded: 3 attempts x (2 s + 5 s TERM grace at most) plus parsing, far under the 120 s cap;
    # the step ran to its end and wrote the sentinel.
    [ "$ELAPSED" -lt 60 ]
    grep -q '^bucket-E lane-status: status=broken' <<<"$OUT"
    [ "$(grep -c 'hit the 2s per-attempt bound' <<<"$OUT")" -eq 3 ]
    [ "$(grep -c '::warning::bucket-E transient collapse' <<<"$OUT")" -eq 2 ]
    [ "$(wc -l < "$SANDBOX/taskkill.log")" -eq 3 ]
    grep -qx 'taskkill //F //IM Smatchet.exe //T' "$SANDBOX/taskkill.log"
    grep -qx 'status=broken passed=0 failed=1' "$SANDBOX/ws/build/tmp/lane-status"
    # The step's exit carries the last attempt's timeout status (masked by its continue-on-error).
    [ "$RC" -eq 124 ]
}

@test "a hung attempt 1 is retried and a clean attempt 2 is accepted" {
    _need_stub_host
    _mk_workspace
    _mk_exe 1
    _run_step 120
    echo "$OUT"
    echo "elapsed=${ELAPSED}s rc=$RC"
    [ "$RC" -eq 0 ]
    [ "$ELAPSED" -lt 40 ]
    grep -q 'bucket-E: attempt 1/3 hit the 2s per-attempt bound' <<<"$OUT"
    grep -q 'bucket-E: attempt 2/3 accepted (status=ok passed=7 failed=0)' <<<"$OUT"
    # Counted, not `! grep`: errexit ignores a negated command that is not the test's last line.
    [ "$(grep -c 'ms --timeout deadline' <<<"$OUT")" -eq 0 ]
    [ "$(wc -l < "$SANDBOX/taskkill.log")" -eq 2 ]
    grep -qx 'status=ok passed=7 failed=0' "$SANDBOX/ws/build/tmp/lane-status"
}

@test "an attempt that trips the CLI's --timeout deadline is named as a deadline, not a test failure" {
    _need_stub_host
    _mk_workspace
    # The parent's own deadline envelope on every attempt: no counts, so the lane still ends red,
    # after one retry instead of two.
    cat > "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe" <<'EOF'
#!/usr/bin/env bash
echo '{"command":"ui_test.run","error":{"code":"timeout","message":"--spawn: scenario did not finish within expected time."},"ok":false}' >&2
exit 8
EOF
    chmod +x "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe"
    _run_step 60
    echo "$OUT"
    [ "$RC" -eq 8 ]
    [ "$(grep -c '^::warning::bucket-E: attempt ./3 hit the 1200000 ms --timeout deadline (rc=8)' <<<"$OUT")" -eq 2 ]
    [ "$(grep -c 'transient collapse' <<<"$OUT")" -eq 0 ]
    [ "$(grep -c 'per-attempt bound' <<<"$OUT")" -eq 0 ]
    grep -qx 'status=timeout passed=0 failed=1' "$SANDBOX/ws/build/tmp/lane-status"
    [ "$(grep -c "child log at the deadline: no 'Tests Result' line" <<<"$OUT")" -eq 2 ]
    _run_lane_integrity
    echo "$OUT"
    [ "$RC" -eq 1 ]
    grep -q '::error::lane-integrity — bucket-E ran out of time' <<<"$OUT"
    grep -qx 'BROKEN-LANE: Bucket-E UI tests (Mesa headless GL)' "$SANDBOX/summary"
    # The message this keys on is the CLI's own wording.
    grep -q 'scenario did not finish within expected time' "$REPO_ROOT/Source/Standalone/CliDispatch.cpp"
}

@test "a suite that failed tests and then missed the deadline has its result line shown" {
    _need_stub_host
    _mk_workspace
    printf 'Tests Result: Errors (424/425 passed)\r\n' > "$SANDBOX/ws/build/ninja-ui-test-msvc/child.log"
    cat > "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe" <<'EOF'
#!/usr/bin/env bash
echo "[spawn] child stdout/stderr -> child.log"
echo '{"command":"ui_test.run","error":{"code":"timeout","message":"--spawn: scenario did not finish within expected time."},"ok":false}' >&2
exit 8
EOF
    chmod +x "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe"
    _run_step 60
    echo "$OUT"
    [ "$RC" -eq 8 ]
    [ "$(grep -c 'child log at the deadline: Tests Result: Errors (424/425 passed)$' <<<"$OUT")" -eq 2 ]
}

@test "the job cap covers three attempts killed at the outer bound after a slow build" {
    _need_yaml
    cap="$("$PY3" -c 'import sys,yaml
print(yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["bucket-e-ui-tests"]["timeout-minutes"])' "$WF")"
    bound="$(sed -n 's/^ *attempt_bound_secs=\([0-9]*\)$/\1/p' "$WF")"
    # 1200 s: the slowest build seen before this step (1176 s, run 50923365877). 60 s: the steps after it.
    [ $((3 * (bound + 5) + 1200 + 60)) -le $((cap * 60)) ]
}

@test "a deadline trip on attempt 1 is retried and a clean attempt 2 is accepted" {
    _need_stub_host
    _mk_workspace
    _mk_exe 0
    sed -i '3a if [ ! -e "$SANDBOX/tripped" ]; then : > "$SANDBOX/tripped"; echo "scenario did not finish within expected time" >&2; exit 8; fi' \
        "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe"
    _run_step 60
    echo "$OUT"
    [ "$RC" -eq 0 ]
    grep -q 'attempt 1/3 was cut off by the deadline, retrying once' <<<"$OUT"
    grep -qx 'status=ok passed=7 failed=0' "$SANDBOX/ws/build/tmp/lane-status"
    _run_lane_integrity
    [ "$RC" -eq 0 ]
    [ ! -s "$SANDBOX/summary" ]
}

@test "every attempt prints its share of the deadline, and a green one warns from 85%" {
    _need_stub_host
    _mk_workspace
    _mk_exe 0
    _run_step 60
    echo "$OUT"
    grep -qE '^bucket-E: attempt 1/3 used [0-9]+s of the 1200s --timeout deadline \([0-9]+%' <<<"$OUT"
    [ "$(grep -c 'of its --timeout deadline' <<<"$OUT")" -eq 0 ]
    # The same run against a deadline it nearly fills: one second or more of 1 s.
    sed -i '2i sleep 1.1' "$SANDBOX/ws/build/ninja-ui-test-msvc/Smatchet.exe"
    DEADLINE_MS=1000 _run_step 60
    echo "$OUT"
    [ "$RC" -eq 0 ]
    grep -qE '^::warning::bucket-E: attempt 1/3 used [0-9]+% of its --timeout deadline' <<<"$OUT"
    grep -q 'attempt 1/3 accepted (status=ok' <<<"$OUT"
}

@test "lint: no workflow or script captures a --spawn run through a pipe" {
    _need_yaml
    run "$PY3" - "$REPO_ROOT" <<'EOF'
import glob, os, re, sys, yaml

root = sys.argv[1]
# Any exe reference: Smatchet.exe, $EXE, ${SMATCHET_EXE}, $exe_path, ...
EXE = re.compile(r'Smatchet\.exe|\$\{?\w*(?:EXE|exe)\w*\b')
SCRIPT = re.compile(r'scripts/dev/[\w.-]+\.sh')
LOOP = re.compile(r'for\s+(\w+)\s+in\s+([^;\n]*)')
EXEC = re.compile(r'exec\s+bash\s+"\$\(dirname\s+"\$0"\)/([\w.-]+\.sh)"')

def scripts_run_by(text):
    """scripts/dev/*.sh paths a run block names, incl. `for d in a b; ... scripts/dev/${d}.sh`."""
    found = set(SCRIPT.findall(text))
    for var, words in LOOP.findall(text):
        if "scripts/dev/${%s}.sh" % var in text or "scripts/dev/$%s.sh" % var in text:
            found.update("scripts/dev/%s.sh" % w for w in words.split())
    return found

def logical_lines(text):
    """Join backslash continuations; drop whole-line comments."""
    buf = ""
    for raw in text.splitlines():
        line = raw.rstrip()
        if not buf and line.lstrip().startswith("#"):
            continue
        if line.endswith("\\"):
            buf += line[:-1] + " "
            continue
        yield buf + line
        buf = ""
    if buf:
        yield buf

def commands(text, cap=40):
    """logical_lines, plus the following lines while a `$(` / `<(` is still open (up to <cap>).

    Not followed across lines: a backtick capture, and a `$(` holding a `case` pattern's bare `)`."""
    lines, i = list(logical_lines(text)), 0
    while i < len(lines):
        n = 1
        while n < cap and i + n < len(lines) and walk("\n".join(lines[i:i + n]))[1]:
            n += 1
        joined = "\n".join(lines[i:i + n])
        if walk(joined)[1]:  # never closed within the cap: judge this line alone
            joined, n = lines[i], 1
        yield joined
        i += n

def violations(text):
    """A --spawn CLI run (outside quotes) inside an open $( / <( / backtick, or piped on."""
    return [hit for cmd in commands(text) if "--spawn" in cmd and EXE.search(cmd) for hit in walk(cmd)[0]]

def walk(line):
    """(violations in <line>, whether a `$(` / `<(` is still open at its end)."""
    hit = False
    # stack holds (opener, quote state to restore on its close); a `$(` opens a fresh
    # quoting context even inside double quotes.
    stack, quote, i = [], None, 0
    spawn_at = None
    while i < len(line):
        c = line[i]
        if quote == "'":
            quote = None if c == "'" else quote
        elif quote == '"' and c == '"':
            quote = None
        elif quote in (None, '"') and line.startswith("$(", i):
            stack.append(("$(", quote)); quote = None; i += 1
        elif quote == '"':
            pass
        elif c in "'\"":
            quote = c
        elif c == "#" and (i == 0 or line[i - 1] in " \t\n"):
            nl = line.find("\n", i)
            if nl < 0:
                break
            i = nl
        elif line.startswith("<(", i):
            stack.append(("<(", None)); i += 1
        elif c == "(":
            stack.append(("(", None))
        elif c == ")" and stack:
            quote = stack.pop()[1]
        elif c == "`":
            stack.append(("`", None))
        elif line.startswith("--spawn", i):
            spawn_at = i
            if any(op in ("$(", "<(", "`") for op, _ in stack):
                hit = True
        elif spawn_at is not None and quote is None and c == "|" and not line.startswith("||", i) \
                and (i == 0 or line[i - 1] != "|"):
            hit = True
        elif spawn_at is not None and quote is None and c in ";&\n" and not line.startswith("&&", i) \
                and not line.startswith(">&", i - 1) and not line.startswith("2>&", i - 2):
            spawn_at = None
        i += 1
    return [" ".join(line.split())] if hit else [], any(op in ("$(", "<(") for op, _ in stack)

bad, to_scan = [], set()
for wf in sorted(glob.glob(os.path.join(root, ".github/workflows/*.yml"))):
    jobs = (yaml.safe_load(open(wf, encoding="utf-8")) or {}).get("jobs", {}) or {}
    for jname, job in jobs.items():
        for step in job.get("steps", []) or []:
            if str(step.get("shell", "bash")).startswith("pwsh") or str(step.get("shell", "")) == "powershell":
                continue  # PowerShell smokes are bounded by Wait-Job -Timeout instead
            run_text = step.get("run", "") or ""
            to_scan |= scripts_run_by(run_text)
            for v in violations(run_text):
                bad.append("%s :: %s :: %s" % (os.path.basename(wf), step.get("name", jname), v))
# Every script under scripts/, so a driver only developers run is held to the same rule.
to_scan |= {os.path.relpath(p, root) for p in glob.glob(os.path.join(root, "scripts/**/*.sh"), recursive=True)}
# Plus every script a workflow runs, following `exec bash "$(dirname "$0")/x.sh"` hand-offs.
seen, spawning = set(), []
while to_scan:
    s = to_scan.pop()
    path = os.path.join(root, s)
    if s in seen or not os.path.isfile(path):
        continue
    seen.add(s)
    text = open(path, encoding="utf-8").read()
    to_scan |= {os.path.join(os.path.dirname(s), x) for x in EXEC.findall(text)}
    if "--spawn" in text:
        spawning.append(s)
        for v in violations(text):
            bad.append("%s :: %s" % (s, v))
print("scanned %d script(s) that start a --spawn CLI" % len(spawning))
if os.path.isdir(os.path.join(root, "Source")):
    # The real repo: the discovery must still see the lanes this file was written for.
    for must in ("scripts/dev/test-ui-jira-deterministic-backend.sh", "scripts/dev/test-ui-grid-spreadsheet.sh",
                 "scripts/dev/test-screenshot-diff.sh", "scripts/dev/perf-run.sh",
                 "scripts/dev/test-ui-sync-stall-visible-cue.sh"):
        if must not in spawning:
            bad.append("discovery lost %s" % must)
for b in bad:
    print("PIPED --spawn CAPTURE: " + b)
sys.exit(1 if bad else 0)
EOF
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "lint self-test: the checker flags the pre-fix shapes" {
    _need_yaml
    # Feed the lint's own scanner the shapes this file guards against, via a scratch workflow.
    mkdir -p "$SANDBOX/repo/.github/workflows"
    cat > "$SANDBOX/repo/.github/workflows/w.yml" <<'EOF'
jobs:
  j:
    steps:
      - name: subst
        run: |
          out="$(SMATCHET_USER_DATA=x \
            timeout 520 ./Smatchet.exe cmd ui_test.run --all --spawn --yes 2>&1)"
      - name: procsubst
        run: |
          mapfile -t a < <(./build/Smatchet.exe cmd scenario.list --spawn --yes --quiet 2>/dev/null | grep -v '^$')
      - name: piped
        run: |
          "$SMATCHET_EXE" cmd app.version --spawn --yes 2>&1 | tee log
      - name: multiline
        run: |
          # the `$(` spans lines with no backslash: it's one command
          out="$(
            "$EXE" cmd app.version --spawn --yes 2>&1
          )"
      - name: fine
        run: |
          echo "launch: $EXE cmd app.version --spawn --yes"
          ui_test_capture 45 "$EXE" cmd app.version --spawn --yes || true
          n="$(
            wc -l < log
          )"
          "$EXE" cmd app.quit --spawn --yes
          echo done | cat
EOF
    mkdir -p "$SANDBOX/repo/scripts/dev"
    cat > "$SANDBOX/repo/scripts/dev/test-ui-dev-only.sh" <<'EOF'
RAW_OUTPUT="$("$EXE" cmd ui_test.run --spawn --yes \
    --mcp-port=1 2>&1 || true)"
EOF
    # Re-run the lint case's scanner against the scratch repo.
    sed -n '/^@test "lint: no workflow/,/^}/p' "$BATS_TEST_FILENAME" \
        | sed -n "/<<'EOF'/,/^EOF/p" | sed '1d;$d' > "$SANDBOX/lint.py"
    run "$PY3" "$SANDBOX/lint.py" "$SANDBOX/repo"
    echo "$output"
    [ "$status" -eq 1 ]
    [ "$(grep -c '^PIPED --spawn CAPTURE' <<<"$output")" -eq 5 ]
    grep -q ':: multiline ::' <<<"$output"
    grep -q 'scripts/dev/test-ui-dev-only.sh ::' <<<"$output"
    grep -q ':: subst ::' <<<"$output"
    grep -q ':: procsubst ::' <<<"$output"
    grep -q ':: piped ::' <<<"$output"
    ! grep -q ':: fine ::' <<<"$output"
}

@test "the offline-first driver gives its run more than the CLI's default 40 s, and an override still wins" {
    _need_yaml # without it this case would pass alone and hide that the rest of the file skipped
    # The stub stands in for Smatchet.exe: it reports the budget it was handed and a passing envelope.
    cat > "$SANDBOX/fake-smatchet" <<'EOF'
#!/usr/bin/env bash
echo "budget=${SMATCHET_SPAWN_TIMEOUT_MS:-unset}"
echo '{"command":"ui_test.run","data":{"failed":0,"passed":1,"tested":1},"ok":true}'
EOF
    chmod +x "$SANDBOX/fake-smatchet"
    cd "$REPO_ROOT"
    run env -u SMATCHET_SPAWN_TIMEOUT_MS CI=true PYTHON="$PY3" SMATCHET_EXE="$SANDBOX/fake-smatchet" \
        bash scripts/dev/test-ui-offline-first.sh
    echo "$output"
    [ "$status" -eq 0 ]
    [[ "$output" == *"budget=120000"* ]]
    run env SMATCHET_SPAWN_TIMEOUT_MS=7000 CI=true PYTHON="$PY3" SMATCHET_EXE="$SANDBOX/fake-smatchet" \
        bash scripts/dev/test-ui-offline-first.sh
    echo "$output"
    [ "$status" -eq 0 ]
    [[ "$output" == *"budget=7000"* ]]
}
