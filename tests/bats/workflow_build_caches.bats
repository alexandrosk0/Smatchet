#!/usr/bin/env bats
# tests/bats/workflow_build_caches.bats
# ----------------------------------------------------------------------------
# The compiler-object (.sccache) and dependency-source (.fetchcontent-src) caches
# must reach the job they were saved for. Measured 2026-12-24/25, "Windows + MSVC"
# restored its own objects in 1 of 30 runs, for two reasons this suite pins:
#
#   * restore-keys match by prefix and the NEWEST match wins, so `sccache-msvc-`
#     restored the ARM64, ASan and light lanes' objects, which hold no hit for it.
#   * every PR run saved its own copies, which no other PR can read, and that
#     evicted develop's copies, the only ones every PR can read.
#
# On 2026-12-27 develop's own saves evicted the objects "Coverage" needed. The sources
# were part of that: their key also hashed the test lists, so in one week 38 of 110
# merges changed it (four copies, 2.2 GB), and one of them had changed a dependency.
#
# Needs python3 with PyYAML.
# ----------------------------------------------------------------------------

# Not TMP: that name comes from the environment (Windows always sets it), and teardown also
# runs when setup skips or fails before its mktemp, so it would delete the real directory.
SANDBOX=""

setup() {
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    ROOT="$(cd "$BATS_TEST_DIRNAME/../.." && pwd)"
    SANDBOX="$(mktemp -d)"
    cat > "$SANDBOX/check.py" <<'PY'
import collections, glob, os, re, sys, yaml

root = sys.argv[1]
DEVELOP = "github.ref == 'refs/heads/develop'"
ACTION = ".github/actions/develop-cache/action.yml"
load = lambda p: yaml.safe_load(open(os.path.join(root, p), encoding="utf-8"))
strip = lambda e: re.sub(r"^\$\{\{\s*(.*?)\s*\}\}$", r"\1", str(e).strip())
GUARD = re.compile(re.escape(DEVELOP) + r"( && steps\.[\w-]+\.outputs\.cache-hit != 'true')?")
# The files that pin the dependencies, except doctest's in tests/CMakeLists.txt.
SOURCES_HASH = "${{ hashFiles('CMakeLists.txt', 'cmake/*.cmake') }}"
SOURCES_KEY = re.compile(r"\$\{\{ runner\.os \}\}-[\w-]+-" + re.escape(SOURCES_HASH))
guarded = lambda s: bool(GUARD.fullmatch(strip(s.get("if", ""))))
bad = []

# Whatever the action does, every caller does: develop restores and saves, all others restore the same.
steps = load(ACTION)["runs"]["steps"]
want = [("actions/cache@", DEVELOP), ("actions/cache/restore@", DEVELOP.replace("==", "!="))]
got = [(re.sub(r"@.*", "@", str(s.get("uses", ""))), strip(s.get("if", ""))) for s in steps]
inputs = {k: "${{ inputs.%s }}" % k for k in ("path", "key", "restore-keys")}
if got != want or any(s.get("with") != inputs for s in steps):
    bad.append(f"{ACTION}: must save on develop only and restore the same inputs everywhere else")

Cache = collections.namedtuple("Cache", "name key path prefixes objects saves")
caches = []
for path in sorted(glob.glob(os.path.join(root, ".github/workflows/*.yml"))):
    wf = load(os.path.relpath(path, root))
    on = wf.get("on", wf.get(True))
    pr = "pull_request" in on or "merge_group" in on
    on_develop = "push" in on or "schedule" in on
    for job, body in wf["jobs"].items():
        keys, configured = {}, False
        for step in body.get("steps") or []:
            uses, w = str(step.get("uses", "")), step.get("with") or {}
            where = str(w.get("path", ""))
            configured = configured or bool(re.search(r"\bcmake --(preset|build)|gradlew", str(step.get("run", ""))))
            objects = bool(re.search("sccache", where + str(w.get("key", "")), re.I))
            sources = "fetchcontent" in where + str(w.get("key", ""))
            if not ("actions/cache" in uses or uses.endswith("/develop-cache")) or not (objects or sources):
                continue
            name = f"{os.path.basename(path)}:{job}: {step.get('name')}"
            key = str(w["key"]).strip()
            keys[f"${{{{ steps.{step.get('id')}.outputs.cache-primary-key }}}}"] = key
            save_only = uses.startswith("actions/cache/save@")
            if (save_only or configured) and "hashFiles" in key:
                bad.append(f"{name}: hashes files again after the build changed them; use the restore step's cache-primary-key")
            key = keys.get(key, key)
            if sources and not SOURCES_KEY.fullmatch(key):
                bad.append(f"{name}: a sources key must be the OS, a lane name and {SOURCES_HASH}")
            if pr and uses.startswith("actions/cache@"):
                bad.append(f"{name}: saves from PR runs; use ./.github/actions/develop-cache or actions/cache/restore")
            if save_only and not guarded(step):
                bad.append(f"{name}: saves without `if: {DEVELOP}`")
            prefixes = [p.strip() for p in str(w.get("restore-keys", "")).split("\n") if p.strip()]
            if objects and not save_only and not prefixes:
                bad.append(f"{name}: has no restore-keys, so only the same commit can ever restore")
            pr_only = "github.event_name == 'pull_request'" in str(body.get("if", ""))
            saves = on_develop and not pr_only and not uses.startswith("actions/cache/restore@")
            caches.append(Cache(name, key, where.strip(), prefixes, objects, saves))

lane = lambda key: re.sub(r"\$\{\{ (github\.sha|steps\.[^}]*) \}\}$", "", key)
for c in caches:
    # The path is part of what a restore matches on, so it must be the same text.
    if not any(o.saves and (o.key, o.path) == (c.key, c.path) for o in caches):
        bad.append(f"{c.name}: no run on develop saves its key {c.key} with that path")
    for prefix in c.prefixes if c.objects else []:
        for o in caches:
            if o.objects and o.key.startswith(prefix) and lane(o.key) != prefix:
                bad.append(f"{c.name}: restore key '{prefix}' also matches the objects of {o.name}")
if len(caches) < 4:
    bad.append(f"only {len(caches)} build caches found; the reader is broken")
print("\n".join(bad))
sys.exit(1 if bad else 0)
PY
}

teardown() { [ -z "$SANDBOX" ] || rm -rf "$SANDBOX"; }

# A copy of the real workflows with one edit, which must change something.
mutated() { # <file> <python expression over t, the file's text>
    rm -rf "$SANDBOX/r"; mkdir -p "$SANDBOX/r/.github/actions"
    cp -R "$ROOT/.github/workflows" "$SANDBOX/r/.github/"
    cp -R "$ROOT/.github/actions/develop-cache" "$SANDBOX/r/.github/actions/"
    python3 - "$SANDBOX/r/.github/$1" "$2" <<'PY'
import sys
t = open(sys.argv[1], encoding="utf-8").read()
new = eval(sys.argv[2])
assert new != t, "the edit changed nothing"
open(sys.argv[1], "w", encoding="utf-8").write(new)
PY
}

flagged() { # <expected text>
    run python3 "$SANDBOX/check.py" "$SANDBOX/r"
    echo "$output"
    [ "$status" -eq 1 ]
    [[ "$output" == *"$1"* ]]
}

@test "every build cache is saved by develop only and restored by its own lane only" {
    run python3 "$SANDBOX/check.py" "$ROOT"
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "the MSVC job saves its sources before the build and its objects before the tests" {
    run python3 - "$ROOT" <<'PY'
import sys, yaml
steps = yaml.safe_load(open(sys.argv[1] + "/.github/workflows/build-and-test.yml", encoding="utf-8"))["jobs"]["windows-msvc"]["steps"]
at = lambda pred: next(i for i, s in enumerate(steps) if pred(s))
save = lambda what: at(lambda s: str(s.get("uses", "")).startswith("actions/cache/save@") and what in s["with"]["path"])
configure = at(lambda s: str(s.get("run", "")) == "cmake --preset ninja-test-msvc")
build = at(lambda s: "--build --preset ninja-test-msvc" in str(s.get("run", "")))
test = at(lambda s: str(s.get("run", "")).startswith("ctest"))
order = (configure, save(".fetchcontent-src"), build, save(".sccache"), test)
assert list(order) == sorted(order), order
PY
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "the check flags the action saving outside develop or not restoring there" {
    mutated actions/develop-cache/action.yml "t.replace(\"      if: github.ref == 'refs/heads/develop'\\n\", '')"
    flagged "must save on develop only"
    mutated actions/develop-cache/action.yml "t.replace(\"      if: github.ref == 'refs/heads/develop'\\n\", \"      if: github.ref == 'refs/heads/develop' || true\\n\")"
    flagged "must save on develop only"
    mutated actions/develop-cache/action.yml "t.replace('github.ref != ', 'github.ref == ')"
    flagged "must save on develop only"
    mutated actions/develop-cache/action.yml "t[:t.rindex('        restore-keys:')]"
    flagged "must save on develop only"
}

@test "the check flags a workflow step that saves from PR runs or with a widened guard" {
    mutated workflows/build-and-test.yml "t.replace('uses: ./.github/actions/develop-cache', 'uses: actions/cache@v6', 1)"
    flagged "saves from PR runs"
    mutated workflows/build-and-test.yml "t.replace(\"if: github.ref == 'refs/heads/develop'\\n\", \"if: github.ref == 'refs/heads/develop' || github.event_name == 'pull_request'\\n\")"
    flagged "saves without"
}

@test "the check flags a prefix that matches another lane and a key nobody saves" {
    mutated workflows/build-and-test.yml "t.replace('-sccache-msvc-x64-dev-\\n', '-sccache-msvc-\\n')"
    flagged "also matches the objects of build-and-test.yml:windows-msvc-light"
    mutated workflows/build-and-test.yml "t.replace('-sccache-msvc-x64-dev-', '-sccache-msvc-x64-other-')"
    flagged "perf-pr-fast.yml:perf-pr-fast: Cache sccache objects (perf-iter): no run on develop saves its key"
}

@test "the check flags a save that hashes the files again" {
    mutated workflows/build-and-test.yml "t.replace('key: \${{ steps.deps.outputs.cache-primary-key }}', \"key: \${{ runner.os }}-fetchcontent-msvc-\${{ hashFiles('CMakeLists.txt', 'cmake/*.cmake') }}\")"
    flagged "hashes files again"
}

@test "the check flags a cache named by variable, a different path and a pull-request-only saver" {
    mutated workflows/build-and-test.yml "t.replace('uses: ./.github/actions/develop-cache\n        with:\n          path: \${{ github.workspace }}\\\\.sccache', 'uses: actions/cache@v6\n        with:\n          path: \${{ env.SCCACHE_DIR }}', 1)"
    flagged "saves from PR runs"
    mutated workflows/perf-pr-fast.yml "t.replace('path: \${{ github.workspace }}\\\\.sccache', 'path: .sccache')"
    flagged "perf-iter): no run on develop saves its key"
    mutated workflows/build-and-test.yml "t.replace('    name: Windows + MSVC\n    needs: changes\n    if: \${{ ', '    name: Windows + MSVC\n    needs: changes\n    if: \${{ github.event_name == \'pull_request\' && ')"
    flagged "Cache FetchContent _deps (msvc): no run on develop saves its key"
}

@test "the check flags an object cache without restore-keys and an inverted save guard" {
    mutated workflows/perf-pr-fast.yml "t.replace('          restore-keys: |\n            \${{ runner.os }}-sccache-msvc-x64-dev-\n', '')"
    flagged "has no restore-keys"
    mutated workflows/build-and-test.yml "t.replace(\"cache-hit != 'true'\", \"cache-hit == 'true'\")"
    flagged "saves without"
}

@test "the check flags a sources key that a new test file would change" {
    mutated workflows/coverage.yml "t.replace(\"'cmake/*.cmake'\", \"'**/CMakeLists.txt'\")"
    flagged "coverage.yml:windows-coverage: Cache FetchContent _deps: a sources key must be"
    mutated workflows/coverage.yml "t.replace('-fetchcontent-msvc-\${{ hashFiles', '-fetchcontent-msvc-\${{ github.sha }}-\${{ hashFiles')"
    flagged "coverage.yml:windows-coverage: Cache FetchContent _deps: a sources key must be"
}
