#!/usr/bin/env bats
# tests/bats/stale_contract_snapshots.bats
# ----------------------------------------------------------------------------
# scripts/ci/stale-contract-snapshots.py finds open pull requests whose contract snapshot
# tests ran on an outdated develop. Each case builds a small develop with dated commits and
# answers the script's API calls from files, then checks what is published.

setup() {
    command -v python3 >/dev/null 2>&1 || skip "python3 not on PATH"
    ROOT="$(cd "$BATS_TEST_DIRNAME/../.." && pwd)"
    CHECK="$ROOT/scripts/ci/stale-contract-snapshots.py"
    WF="$ROOT/.github/workflows/stale-contract-snapshots.yml"
    T="$BATS_TEST_TMPDIR"
    export W="$T/github"
    mkdir -p "$W" "$T/bin" "$T/repo"
    # GitHub is the directory $W: <endpoint with / as _>.json per list; a posted status is a line in $W/posted.
    cat > "$T/bin/gh" <<'GH'
#!/usr/bin/env python3
import json, os, sys
args = sys.argv[2:]
endpoint, _, query = args[0].partition("?")
w = os.environ["W"]
if "POST" in args:
    fields = dict(args[i + 1].split("=", 1) for i, a in enumerate(args) if a == "-f")
    open(w + "/posted", "a").write("%s %s %s | %s\n" % (endpoint.rsplit("/", 1)[1][:4], fields["state"], fields["context"], fields["description"]))
    sys.exit(0)
if "/compare/" in endpoint:
    base = "%s/base_%s" % (w, endpoint.rsplit("...", 1)[1][:4])
    root = open(base if os.path.exists(base) else w + "/base").read().strip()
    print(json.dumps({"merge_base_commit": {"sha": root}}))
    sys.exit(0)
name = endpoint.replace("repos/o/r/", "").replace("/", "_")
if name == "actions_runs":
    name += "_" + dict(p.split("=") for p in query.split("&"))["head_sha"]
path = "%s/%s.json" % (w, name)
if not os.path.exists(path):
    sys.stderr.write("HTTP 404\n"); sys.exit(1)
page = int(dict(p.split("=") for p in query.split("&"))["page"])
data = json.load(open(path))
cut = lambda items: items[(page - 1) * 100:page * 100]
print(json.dumps({k: cut(v) for k, v in data.items()} if isinstance(data, dict) else cut(data)))
GH
    chmod +x "$T/bin/gh"
    export PATH="$T/bin:$PATH"
    cd "$T/repo"
    git init -q -b develop .
    git config user.email t@example.invalid
    git config user.name t
    git config commit.gpgsign false
    _land 08:00 "the start" Source/Core/src/Commands/A.cpp tests/contracts/commands.snap README.md
    echo '[]' > "$W/pulls.json"
    git rev-parse HEAD > "$W/base"      # where every branch left develop, unless a test says otherwise
}

# _land <hh:mm> <subject> <path>...: one commit on develop that changes (or adds) each path
_land() {
    local at="2026-12-28T$1:00Z" subject="$2" path
    shift 2
    for path in "$@"; do
        mkdir -p "$(dirname "$path")"
        echo "$subject" >> "$path"
    done
    git add -A
    GIT_AUTHOR_DATE="$at" GIT_COMMITTER_DATE="$at" git commit -q -m "$subject"
}

# _pull <number> <tested hh:mm, or none> <status:path>...
_pull() {
    PYTHONUTF8=1 python3 - "$W" "$@" <<'PY'
import json, sys
w, number, tested, files = sys.argv[1], int(sys.argv[2]), sys.argv[3], [f.split(":", 1) for f in sys.argv[4:]]
sha = ("%04d" % number) * 10
save = lambda name, data: open("%s/%s.json" % (w, name), "w").write(json.dumps(data))
pulls = json.load(open(w + "/pulls.json"))
save("pulls", pulls + [{"number": number, "head": {"sha": sha}}])
save("pulls_%d_files" % number, [{"status": s, "filename": p} for s, p in files])
run = lambda at, end, path=".github/workflows/build-and-test.yml": {"created_at": "2026-12-28T%s:00Z" % at, "conclusion": end, "path": path}
# Runs that started no job and another workflow's run, all later, must not count as a test run.
save("actions_runs_" + sha, {"workflow_runs": ([] if tested == "none" else [run(tested, "success"), run("05:00", "failure")])
     + [run("22:00", "action_required"), run("22:30", "startup_failure"), run("23:00", "cancelled"), run("23:30", "success", ".github/workflows/shell-lint.yml")]})
save("commits_%s_status" % sha, {"statuses": []})
PY
}

_check() {
    run python3 "$CHECK" --repo o/r --ref develop "$@"
    echo "$output"
    [ ! -f "$W/posted" ] || cat "$W/posted"
}

_stale() {
    _check
    [ "$status" -eq 0 ]
    [ "$(wc -l < "$W/posted")" -eq 1 ]
    grep -q "failure Contract snapshots are current | Merge develop, run update-contract-snapshots.sh: .*$1" "$W/posted"
}

_current() {
    _check
    [ "$status" -eq 0 ]
    [ ! -e "$W/posted" ]
}

@test "a new snapshot is stale when develop changed the code behind it (#3478 and #3456)" {
    _pull 3478 10:00 added:tests/contracts/commands-app.snap
    _land 11:00 "ranges" Source/Plugins/Whisper/WhisperPlugin.cpp
    _stale "changes code behind a snapshot this adds"
}

@test "a changed snapshot is stale when develop changed the same surface" {
    _pull 3476 10:00 modified:tests/contracts/commands.snap
    _land 11:00 "ranges" tests/contracts/commands.snap
    _stale "also changes the commands snapshot"
}

@test "the full application's file counts as the same surface as the light one" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    _land 11:00 "app only" tests/contracts/commands-app.snap
    _stale "also changes the commands snapshot"
}

@test "code is stale when develop got a snapshot it was never compared with" {
    _pull 3441 10:00 modified:Source/Core/src/Config/ConfigManager_Save.cpp
    _land 11:00 "freeze" tests/contracts/config-keys.snap
    _stale "adds a snapshot this was not tested with"
}

@test "a renamed snapshot is judged as a new one" {
    _pull 1 10:00 renamed:tests/contracts/other.snap
    _land 11:00 "code" Source/Core/src/Commands/A.cpp
    _stale "changes code behind a snapshot this adds"
}

@test "nothing is published for what landed before the tests ran" {
    _land 09:00 "ranges" tests/contracts/commands.snap Source/Core/src/Commands/A.cpp
    _pull 1 10:00 modified:tests/contracts/commands.snap added:tests/contracts/new.snap
    _current
}

@test "nothing is published for changes that cannot meet" {
    _pull 1 10:00 modified:tests/contracts/commands.snap       # code alone: develop's own test covers it
    _pull 2 10:00 modified:Source/Core/src/Commands/A.cpp      # an existing snapshot: its own test covers it
    _pull 3 10:00 modified:docs/x.md
    _pull 4 10:00 added:tests/contracts/config-keys.snap
    _land 11:00 "docs" README.md docs/x.md
    _land 12:00 "code" Source/Core/src/Ui/Draw.cpp
    _current
    _land 13:00 "a surface" Source/Core/src/Commands/A.cpp
    _check
    [ "$(cut -c1-4 "$W/posted")" = 0004 ]
}

@test "a commit just before the run counts, as the run's merge commit may be older" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    _land 09:59 "ranges" tests/contracts/commands.snap
    _stale "also changes the commands snapshot"
}

@test "a commit the head already contains is left out, however close to the run it landed" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    _land 09:59 "ranges" tests/contracts/commands.snap
    git rev-parse HEAD > "$W/base_0001"
    _current
    _land 11:00 "more ranges" tests/contracts/commands.snap
    _stale "also changes the commands snapshot"
}

@test "a merge commit on develop is judged by everything it brings" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    git checkout -q -b side
    _land 07:00 "old work" tests/contracts/commands.snap
    git checkout -q develop
    GIT_AUTHOR_DATE=2026-12-28T11:00:00Z GIT_COMMITTER_DATE=2026-12-28T11:00:00Z git merge -q --no-ff -m "Merge side" side
    _stale "also changes the commands snapshot"
}

@test "a head without a finished or running test run is left alone" {
    _pull 1 none added:tests/contracts/new.snap
    _land 11:00 "code" Source/Core/src/Commands/A.cpp
    _current
    [[ "$output" == *"no test run yet"* ]]
}

@test "an old failure on a head that is current again becomes a success" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    echo '{"statuses": [{"context": "Contract snapshots are current", "state": "failure"}]}' \
        > "$W/commits_0001000100010001000100010001000100010001_status.json"
    _check
    [ "$status" -eq 0 ]
    grep -q "^0001 success " "$W/posted"
}

@test "a pull request that cannot be read fails the run, and the others are still judged" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    _pull 2 10:00 modified:tests/contracts/commands.snap
    _land 11:00 "ranges" tests/contracts/commands.snap
    rm "$W/pulls_1_files.json"
    _check
    [ "$status" -eq 1 ]
    [[ "$output" == *"::error::#1 could not be judged"* ]]
    grep -q "^0002 failure " "$W/posted"
}

@test "the second page of a pull request's files is read" {
    local many=() i
    for i in $(seq 1 100); do many+=("modified:docs/$i.md"); done
    _pull 1 10:00 "${many[@]}" added:tests/contracts/new.snap
    _land 11:00 "code" Source/Core/src/Commands/A.cpp
    _stale "changes code behind a snapshot this adds"
}

@test "--dry-run publishes nothing" {
    _pull 1 10:00 modified:tests/contracts/commands.snap
    _land 11:00 "ranges" tests/contracts/commands.snap
    _check --dry-run
    [ "$status" -eq 0 ]
    [[ "$output" == *"STALE"* ]]
    [ ! -e "$W/posted" ]
}

@test "the workflow starts on the script's paths, and never on a pull request" {
    python3 -c 'import yaml' 2>/dev/null || skip "PyYAML not installed"
    python3 "$CHECK" --paths > "$T/paths"
    python3 - "$WF" "$T/paths" <<'PY'
import sys, yaml
flow = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))
on = flow.get("on", flow.get(True))
assert sorted(on) == ["push", "workflow_dispatch"], on
assert on["push"]["branches"] == ["develop"]
assert on["push"]["paths"] == ["tests/contracts/*.snap"] + open(sys.argv[2]).read().split()
job, = flow["jobs"].values()
assert job["if"] == "github.ref == 'refs/heads/develop'"
# A re-run keeps its old github.sha: judged against that, a stale head would turn green.
checkout, publish = job["steps"]
assert checkout["with"]["ref"] == "develop" and checkout["with"]["fetch-depth"] == 0
assert publish["run"].endswith("--ref HEAD")
PY
}

@test "every path of the list exists in the tree" {
    local pattern
    while IFS= read -r pattern; do
        [ -n "$(git -C "$ROOT" ls-files -- ":(glob)$pattern")" ] || { echo "nothing matches $pattern"; false; }
    done < <(python3 "$CHECK" --paths)
}
