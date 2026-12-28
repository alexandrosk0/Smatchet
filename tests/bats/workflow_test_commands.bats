#!/usr/bin/env bats
# tests/bats/workflow_test_commands.bats
# ----------------------------------------------------------------------------
# Two lints over the commands CI runs, each for a command that reported nothing
# while looking like a result:
#
#   * `Smatchet.exe scenario.run … --spawn` without the `cmd` token. The exe enters
#     CLI mode only on `cmd`; anything else boots the GUI, so the texture-guard lane
#     sat at its 300 s bound on every run and was read as a render deadlock
#     (infra 2026-07-05-texture-guard-llvmpipe-spawn-hang).
#   * `ctest` without `--no-tests=error`. ctest exits 0 when it finds no tests, so a
#     lane that stopped registering them stays green
#     (infra 2026-10-03-clang-cl-sanitizer-lanes-apply-asan-only).
#
# Each lint runs over the real tree and, as a self-test, over a scratch tree that
# holds the defect.
#
# selftest: asserts-failure — the scratch cases assert the defect is reported.
#
# Requires: bash, python3 + PyYAML, bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    PY3="$(command -v python3 || true)"
    [ -n "$PY3" ] || skip "python3 not on PATH"
    "$PY3" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/wf-test-commands.XXXXXX")"
    LINT="$SANDBOX/lint.py"
    cat > "$LINT" <<'EOF'
import glob, os, re, sys, yaml

root = sys.argv[1]
# The exe as a command word: Smatchet.exe / Smatchet-Light.exe or a variable that holds its path.
EXE = re.compile(r'(?:Smatchet[\w-]*\.exe|\$\{?\w*(?:EXE|exe)\w*\}?)"?(?=\s)')
# ctest in command position: at a line start or after a separator / keyword, behind any
# `VAR=x`, `env`, `time` or `timeout [-k N] N` prefix, with or without arguments.
CTEST = re.compile(r'(?:^|[;&|(!]|\b(?:run|then|do|else|if)\s)\s*'
                   r'(?:(?:\w+=\S*|env|time|timeout(?:\s+-\S+(?:\s+\d+\w?)?)*\s+\d+\w?)\s+)*'
                   r'ctest(?=\s+-|\s*(?:$|[;&|)]))')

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
        yield (buf + line).strip()
        buf = ""
    if buf:
        yield buf.strip()

bad, spawns, ctests = [], 0, 0

def scan(where, text):
    global spawns, ctests
    for line in logical_lines(text):
        for m in EXE.finditer(line):
            args = re.split(r'[;|]|&&', line[m.end():], maxsplit=1)[0]
            if "--spawn" not in args.split("#", 1)[0]:
                continue
            spawns += 1
            if args.split()[0] != "cmd":
                bad.append("NO cmd TOKEN: %s :: %s" % (where, line))
        if CTEST.search(line):
            ctests += 1
            if "--no-tests=error" not in line:
                bad.append("CTEST ACCEPTS NO TESTS: %s :: %s" % (where, line))

for wf in sorted(glob.glob(os.path.join(root, ".github/workflows/*.yml"))):
    jobs = (yaml.safe_load(open(wf, encoding="utf-8")) or {}).get("jobs") or {}
    for jname, job in jobs.items():
        for step in job.get("steps") or []:
            scan("%s :: %s" % (os.path.basename(wf), step.get("name", jname)), step.get("run") or "")
for sh in sorted(glob.glob(os.path.join(root, "scripts/**/*.sh"), recursive=True)):
    scan(os.path.relpath(sh, root), open(sh, encoding="utf-8").read())
print("scanned: %d --spawn call(s), %d ctest call(s)" % (spawns, ctests))
for b in bad:
    print(b)
sys.exit(1 if bad else 0)
EOF
}

teardown() {
    [ -n "${SANDBOX:-}" ] && rm -rf "$SANDBOX"
    return 0
}

@test "every --spawn call has the cmd token and every ctest call rejects an empty test list" {
    run "$PY3" "$LINT" "$REPO_ROOT"
    echo "$output"
    [ "$status" -eq 0 ]
    # The scan still sees the calls it was written for (a regex that matches nothing passes too).
    [[ "$output" =~ scanned:\ ([0-9]+)\ --spawn\ call\(s\),\ ([0-9]+)\ ctest ]]
    [ "${BASH_REMATCH[1]}" -ge 30 ]
    [ "${BASH_REMATCH[2]}" -ge 7 ]
}

@test "self-test: the pre-fix commands are reported, the fixed ones are not" {
    mkdir -p "$SANDBOX/repo/.github/workflows" "$SANDBOX/repo/scripts/dev"
    cat > "$SANDBOX/repo/.github/workflows/w.yml" <<'EOF'
jobs:
  j:
    steps:
      - name: gui-boot
        run: ui_test_capture 300 ./Smatchet.exe scenario.run --name=x --frames=8 --spawn --yes
      - name: cli
        run: |
          # ./Smatchet.exe scenario.run --spawn (a comment)
          ui_test_capture 300 ./Smatchet.exe cmd scenario.run --name=x --spawn --yes
          ls ./Smatchet.exe
      - name: empty-ok
        run: |
          ctest --output-on-failure
          X=1 timeout -k 5 600 ctest -V
          time ctest
          echo "ctest passed"; which ctest-wrapper
      - name: empty-red
        run: cd build && ctest --output-on-failure --no-tests=error
EOF
    cat > "$SANDBOX/repo/scripts/dev/driver.sh" <<'EOF'
out="$("$EXE" ui_test.run \
    --filter=x --spawn --yes 2>&1)"
out="$("$EXE" cmd ui_test.run --filter=x --spawn --yes 2>&1)"
EOF
    run "$PY3" "$LINT" "$SANDBOX/repo"
    echo "$output"
    [ "$status" -eq 1 ]
    [ "$(grep -c '^NO cmd TOKEN' <<<"$output")" -eq 2 ]
    grep -q '^NO cmd TOKEN: w.yml :: gui-boot' <<<"$output"
    grep -q '^NO cmd TOKEN: scripts/dev/driver.sh' <<<"$output"
    [ "$(grep -c '^CTEST ACCEPTS NO TESTS' <<<"$output")" -eq 3 ]
    [ "$(grep -c ':: empty-red ::' <<<"$output")" -eq 0 ]
    grep -q ':: empty-ok ::' <<<"$output"
}
