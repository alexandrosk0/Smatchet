#!/usr/bin/env bats
#
# release_differential.bats — release gate R5: the differential run fails on any difference between the
# previous release and the candidate that no reviewed entry names.
#
# System under test: scripts/publish/differential-run.py with scripts/publish/lib/differential.py (the
# comparison), differential_script.py (the steps) and differential_{jira,github,plane,linear}.py (the
# tracker stand-ins).
#
# Two kinds of case:
#   * `compare` on hand-made records (tests/support/differential_records.py): each stream's comparison,
#     each normalisation rule with a value it replaces AND a value it must not hide, the approved-changes
#     file (an entry that approves, a stale one, an over-broad one), the image comparison.
#   * the whole `run` against tests/support/differential_stub.py, a stand-in installer and app: two equal
#     builds pass; every other case switches on ONE difference or defect in the candidate and asserts
#     that the run exits non-zero and names it.
#
# selftest: asserts-failure — every weakening case asserts a non-zero exit and the reason.
#
# Bucket A (CLI). Requires: bash, python3, bats.

setup() {
    # "k/N", set by the wrapper script: it runs N copies of this file side by side, and each test runs in
    # exactly one of them. The wrapper fails unless the copies together ran every test.
    if [ -n "${DIFFERENTIAL_SHARD:-}" ]; then
        [ $(( BATS_TEST_NUMBER % ${DIFFERENTIAL_SHARD#*/} )) -eq "${DIFFERENTIAL_SHARD%/*}" ] || skip "runs in another shard"
    fi
    # A report of these stub runs does not belong on the summary page of the job that runs the tests.
    unset GITHUB_STEP_SUMMARY
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    RUN="$REPO_ROOT/scripts/publish/differential-run.py"
    STUB="$REPO_ROOT/tests/support/differential_stub.py"
    RECORDS="$REPO_ROOT/tests/support/differential_records.py"
    PY="$(command -v python3 || command -v python)"
    W="$BATS_TEST_TMPDIR"
    export LOCALAPPDATA="$W/profile/Local" APPDATA="$W/profile/Roaming"
    export UPGRADE_MATRIX_REGISTRY_FILE="$W/profile/registry.json"
    export UPGRADE_MATRIX_SETTLE=0.02 DIFFERENTIAL_SETTLE=0.02
    # As on a runner: a credential in the environment (the stub refuses to start if it is handed one), and
    # a console that cannot encode the ticket text the run prints.
    export GH_TOKEN=runner-credential PYTHONIOENCODING=cp1252
    export PACKAGE_CONTENTS_GH="$W/bin/gh"
    mkdir -p "$LOCALAPPDATA" "$APPDATA" "$W/bin" "$W/published" "$W/candidate"
    printf '{"baseline": "v0.7.0", "entries": []}\n' > "$W/approved.json"
}

# ----------------------------------------------------------------------------- helpers: compare

# _records: two records, v0.7.0 and the candidate, that differ only in what the rules normalise.
_records() {
    "$PY" "$RECORDS" make "$W/old" v0.7.0 0.7.0
    "$PY" "$RECORDS" make "$W/new" candidate 1.0.0
}

# _edit <old|new> <python statements on r>
_edit() { "$PY" "$RECORDS" edit "$W/$1" "$2"; }

_compare() {
    run "$PY" "$RUN" compare --old "$W/old" --new "$W/new" --approved "$W/approved.json" --report "$W/report" "$@"
}

# _approve <entries as JSON list>
_approve() { printf '{"baseline": "v0.7.0", "entries": %s}\n' "$1" > "$W/approved.json"; }

_passes() {
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"differential-run: OK"* ]] || { echo "$output"; false; }
}

# _fails <text the run must print> [more text ...]
_fails() {
    [ "$status" -eq 1 ] || { echo "status $status"; echo "$output"; false; }
    local wanted
    for wanted in "$@"; do
        [[ "$output" == *"$wanted"* ]] || { echo "missing: $wanted"; echo "$output"; false; }
    done
    [[ "$output" == *"differential-run: FAILED"* ]] || { echo "$output"; false; }
}

# ----------------------------------------------------------------------------- helpers: the whole run

# _installer <path> <version>: an "installer" that installs the stub app of that version.
_installer() {
    printf '#!/bin/sh\nexec "%s" "%s" install --version %s "$@"\n' "$PY" "$STUB" "$2" > "$1"
    chmod +x "$1"
}

_builds() {
    _installer "$W/published/Smatchet-v0.7.0-windows-setup.exe" 0.7.0
    _installer "$W/published/Smatchet-v0.6.9-windows-setup.exe" 0.6.9
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 1.0.0
    CANDIDATE="$W/candidate/Smatchet-candidate-windows-setup.exe"
    printf 'v0.7.0 2026-08-18T00:00:00Z\nv0.6.9 2026-08-05T00:00:00Z\n' > "$W/published/releases.txt"
    # `gh api` as package-contents.py calls it: the release list, one release, one asset's bytes.
    cat > "$W/bin/gh" <<GH
#!$PY
import json, os, sys
root = "$W/published"
target = sys.argv[-1]
rows = [line.split() for line in open(os.path.join(root, "releases.txt")).read().splitlines() if line.strip()]
def asset(tag):
    name = "Smatchet-%s-windows-setup.exe" % tag
    return {"id": int(tag.replace("v", "").replace(".", "")), "name": name, "size": os.path.getsize(os.path.join(root, name))}
if target.endswith("/releases?per_page=100"):
    print(json.dumps([{"tag_name": tag, "draft": False, "published_at": when} for tag, when in rows]))
elif "/releases/tags/" in target:
    tag = target.rsplit("/", 1)[1]
    if not os.path.exists(os.path.join(root, "Smatchet-%s-windows-setup.exe" % tag)):
        sys.exit("release not found")
    print(json.dumps({"tag_name": tag, "assets": [asset(tag)]}))
elif "/releases/assets/" in target:
    wanted = int(target.rsplit("/", 1)[1])
    for tag, _ in rows:
        if asset(tag)["id"] == wanted:
            sys.stdout.buffer.write(open(os.path.join(root, asset(tag)["name"]), "rb").read())
            break
    else:
        sys.exit("asset not found")
else:
    sys.exit("unexpected gh call: %r" % sys.argv[1:])
GH
    chmod +x "$W/bin/gh"
}

# The commit the stub build of 1.0.0 says it was built from.
_stub_commit() { "$PY" -c 'import hashlib; print(hashlib.sha1(b"stub 1.0.0").hexdigest())'; }

_run() {
    run "$PY" "$RUN" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --approved "$W/approved.json" \
        --candidate-version 1.0.0 --renderer '' --disposable-machine "$@"
}

# _fault <fault> <text the run must print> [more text ...]: the candidate alone has the fault.
_fault() {
    _builds
    local fault="$1"
    shift
    DIFF_STUB_FAULT="$fault" _run
    _fails "$@"
    # Whatever went wrong, nothing stays installed and no user data is left behind.
    [ ! -e "$LOCALAPPDATA/Programs/Smatchet/Smatchet.exe" ]
    [ ! -e "$LOCALAPPDATA/Smatchet" ]
}

# ============================================================================= compare: the streams

@test "compare: two records that differ only in times, version, encrypted token and queue ticks are equal" {
    _records
    _compare
    _passes
    [[ "$output" == *"0 difference(s)"* ]]
    [[ "$output" == *"1 step(s) compared by shape"* ]]
    [[ "$output" == *"1 listing step(s)"* ]]
}

@test "compare: surface, a command only the candidate lists, a changed parameter, a Lua binding gone" {
    _records
    _edit new 'r["surface"]["commands"]["view.export"] = {"destructive": False}
r["surface"]["commands"]["ticket.create"]["destructive"] = False
del r["surface"]["lua_main"]["smatchet.get_ticket"]'
    _compare
    _fails "surface / commands / view.export: <absent> ->" "surface / commands / ticket.create / destructive: true -> false" \
        "surface / lua_main / smatchet.get_ticket: function -> <absent>" "3 not approved"
}

@test "compare: answers, a changed value, a key gone, a type changed from number to text" {
    _records
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["items"][1]["summary"] = "TWO"
del d["items"][0]["summary"]
r["steps"][4]["answer"]["exit_code"] = "0"'
    _compare
    _fails "answers / reads / app.version#1 / data / items / UPG-2 / summary: two -> TWO" \
        "answers / reads / app.version#1 / data / items / UPG-1 / summary: one -> <absent>" \
        'answers / reads / exit / exit_code: 0 -> 0'
}

@test "compare: answers, the same items in another order is a difference" {
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"].reverse()'
    _compare
    _fails "answers / reads / app.version#1 / data / items / <order>"
}

@test "compare: requests, a write with another body, a write added, a write in another place" {
    _records
    _edit new 'r["requests"]["writes"][1]["body"]["fields"]["labels"] = ["x"]'
    _compare
    _fails "requests / writes / writes / 0 / body / fields / labels: <absent> ->"
    _records
    _edit new 'r["requests"]["writes"].append(dict(r["requests"]["writes"][1], method="PUT", path="/rest/api/3/issue/UPG-1"))'
    _compare
    _fails "requests / writes / writes / 1: <absent> ->"
    _records
    _edit old 'r["requests"]["writes"].append(dict(r["requests"]["writes"][1], body={"fields": {"summary": "two"}}))'
    _edit new 'r["requests"]["writes"].insert(0, dict(r["requests"]["writes"][1], body={"fields": {"summary": "two"}}))'
    _compare
    _fails "requests / writes / writes / 0 / body / fields / summary: one -> two"
}

@test "compare: requests, a header of a write changed, and credentials no longer sent" {
    _records
    _edit new 'r["requests"]["writes"][1]["headers"]["content-type"] = "text/plain"
r["requests"]["writes"][1]["headers"]["authorization"] = "<other>"'
    _compare
    _fails "requests / writes / writes / 0 / headers / content-type: application/json -> text/plain" \
        "requests / writes / writes / 0 / headers / authorization: <fixture credentials> -> <other>"
}

@test "compare: requests, a read only one build sends is a difference; a read sent twice and not once is counted, not hidden" {
    _records
    _edit new 'r["requests"]["writes"].append(dict(r["requests"]["writes"][0], path="/rest/api/3/myself", query={}))'
    _compare
    _fails "requests / writes / reads / " "/rest/api/3/myself" "<absent> -> <sent>"
    _records
    _edit new 'r["requests"]["writes"].append(r["requests"]["writes"][0])'
    _compare
    _passes
    [[ "$output" == *"1 read request(s) sent a different number of times"* ]]
}

@test "compare: requests, a read sent many times more often is a difference" {
    _records
    _edit new 'r["requests"]["writes"].extend([r["requests"]["writes"][0]] * 10)'
    _compare
    _fails "requests / writes / read-counts / " ": 2 -> 12"
}

@test "compare: a repeated GitHub catalog read is timing, the first session's and any other read is not" {
    _records
    local side read='{"method": "GET", "path": "/repos/o/r/labels", "query": {}, "headers": {}, "body": None, "status": 200}'
    for side in old new; do
        _edit "$side" 'r["requests"].update({"github-reads": [], "github-writes": []})'
    done
    _edit new "r[\"requests\"][\"github-writes\"].append($read)"
    _compare
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _edit new "r[\"requests\"][\"github-reads\"].append($read)
r[\"requests\"][\"github-writes\"].append(dict($read, path=\"/repos/o/r/issues/1\"))
r[\"requests\"][\"github-writes\"].append(dict($read, method=\"DELETE\", path=\"/repos/o/r/labels\"))
r[\"requests\"][\"github-writes\"].extend([dict($read, path=\"/repos/o/r/assignees\")] * 6)
r[\"requests\"][\"writes\"].append(dict($read, path=\"/repos/o/r/milestones\"))"
    _compare
    _fails "requests / github-reads / reads / " "requests / github-writes / reads / " "/repos/o/r/issues/1" \
        "/repos/o/r/assignees" "requests / github-writes / writes / " "requests / writes / reads / " "5 not approved"
}

@test "compare: database, a value changed, a row gone, a row added, the schema and the format number changed" {
    _records
    _edit new 't = r["database"]["writes"]
t["tables"]["tickets_v2"]["rows"][0]["summary"] = "ONE"
del t["tables"]["tickets_v2"]["rows"][1]
t["tables"]["tickets_v2"]["rows"].append({"backend_key": "Jira", "id": "UPG-9", "summary": "nine", "fetched_at": None})
t["schema"]["index by_summary"] = "CREATE INDEX by_summary ON tickets_v2(summary)"
t["user_version"] = 2
t["location"] = "install-dir"'
    _compare
    _fails "database / writes / rows / tickets_v2 / UPG-1 / summary: one -> ONE" \
        "database / writes / rows / tickets_v2 / UPG-2: " \
        "database / writes / rows / tickets_v2 / UPG-9: <absent> ->" \
        "database / writes / schema / index by_summary: <absent> ->" \
        "database / writes / user_version: 1 -> 2" "database / writes / location: user-data -> install-dir"
}

@test "compare: database, a row filed under another tracker key is the same row with one changed column" {
    _records
    _edit new 'for row in r["database"]["writes"]["tables"]["tickets_v2"]["rows"]: row["backend_key"] = "Jira@127.0.0.1"'
    _compare
    _fails "database / writes / rows / tickets_v2 / UPG-1 / backend_key: Jira -> Jira@127.0.0.1" "2 not approved"
    [[ "$output" != *"<absent>"* ]]
}

@test "compare: database, a queued payload is compared member by member" {
    _records
    _edit new 'row = r["database"]["writes"]["tables"]["pending_creates"]["rows"][0]
row["payload"] = json.dumps({"summary": "queued", "labels": ["a", "b"]})'
    _compare
    _fails "database / writes / rows / pending_creates / 1 / payload / labels / b: <absent> -> b"
}

@test "compare: audit log, only the order of two writers is timing" {
    _records
    local side lines='[{"source": "ui", "action": "a"}, {"source": "ui", "action": "b"}, {"source": "client", "action": "c"}]'
    for side in old new; do
        _edit "$side" "r[\"files\"][\"writes\"][\"json\"][\"smatchet_backend_audit.jsonl\"] = $lines"
    done
    _edit new 'log = r["files"]["writes"]["json"]["smatchet_backend_audit.jsonl"]
log.insert(1, log.pop())'
    _compare
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # One writer's own two lines the other way round, and a line that is gone, are differences.
    _edit new 'log = r["files"]["writes"]["json"]["smatchet_backend_audit.jsonl"]
log.sort(key=lambda line: line["action"], reverse=True)'
    _compare
    _fails 'smatchet_backend_audit.jsonl / <order>: ["c#1","a#1","b#1"] -> ["c#1","b#1","a#1"]' "1 not approved"
    _edit new 'r["files"]["writes"]["json"]["smatchet_backend_audit.jsonl"].pop()'
    _compare
    _fails 'smatchet_backend_audit.jsonl / a#1: {"action":"a","source":"ui"} -> <absent>' "1 not approved"
}

@test "compare: database, the saved-permissions row of a new GitHub, Plane or Linear issue is timing, any other row is not" {
    _records
    local side
    for side in old new; do
        _edit "$side" 'r["database"]["writes"]["tables"]["lookup_cache"] = {"key": ["backend_key", "kind", "cache_key"], "rows": []}'
    done
    _edit new 'r["database"]["writes"]["tables"]["lookup_cache"]["rows"].append(
    {"backend_key": "GitHub", "kind": "editmeta_project_type", "cache_key": "|task", "payload_json": "{}"})
r["database"]["writes"]["tables"]["lookup_cache"]["rows"].append(
    {"backend_key": "Plane@127.0.0.1/w", "kind": "editmeta_project_type", "cache_key": "DIF|task", "payload_json": "{}"})
r["database"]["writes"]["tables"]["lookup_cache"]["rows"].append(
    {"backend_key": "Linear@h#w.u", "kind": "editmeta_project_type", "cache_key": "DIF|task", "payload_json": "{}"})'
    _compare
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _edit new 'rows = r["database"]["writes"]["tables"]["lookup_cache"]["rows"]
rows.append(dict(rows[0], cache_key="UPG|task"))
rows.append(dict(rows[0], kind="view_listing"))
rows.append(dict(rows[0], backend_key="Jira@site", cache_key="|bug"))
rows.append(dict(rows[1], cache_key="DIF|epic"))
rows.append(dict(rows[2], cache_key="DIF|story"))
rows.append(dict(rows[1], backend_key="Jira@site", cache_key="ENG|task"))'
    _compare
    _fails "rows / lookup_cache / editmeta_project_type|UPG|task: <absent> ->" "rows / lookup_cache / view_listing||task: <absent> ->" \
        "rows / lookup_cache / editmeta_project_type||bug: <absent> ->" \
        "rows / lookup_cache / editmeta_project_type|DIF|epic: <absent> ->" \
        "rows / lookup_cache / editmeta_project_type|DIF|story: <absent> ->" \
        "rows / lookup_cache / editmeta_project_type|ENG|task: <absent> ->" "6 not approved"
}

@test "compare: files, the hash of the run's API key is the run's, any other hash and the account's are not" {
    _records
    local side hash
    for side in old new; do
        [ "$side" = old ] && hash=0123456789ab || hash=ba9876543210
        _edit "$side" "r['meta']['api_key_sha256'] = '$hash' + 'c' * 52
f = r['files']['writes']['json']
f['smatchet_config.json']['linear_accounts'] = [{'host': '127.0.0.1', 'key_hash': '$hash', 'user_hash': 'aaaaaaaaaaaa'}]
f['smatchet_field_catalog_cache.json'] = {'schema_version': 1, 'Linear|http://127.0.0.1:1|team#ffffffffffff.aaaaaaaaaaaa|': {'fields': ['title']},
    'entries': [{'cacheKey': 'Linear|http://127.0.0.1:1|team#ffffffffffff.aaaaaaaaaaaa|', 'at': 'k$hash'}]}
r['database']['writes']['tables']['lookup_cache'] = {'key': ['backend_key', 'kind', 'cache_key'], 'rows': [
    {'backend_key': 'Linear', 'kind': 'x', 'cache_key': 'team#k$hash', 'payload_json': '{}'}]}"
    done
    # Stored before the account was known, in one of the two runs.
    _edit new "c = r['files']['writes']['json']['smatchet_field_catalog_cache.json']
c['Linear|http://127.0.0.1:1|team#k$hash|'] = {'fields': []}
c['entries'].insert(0, {'cacheKey': 'Linear|http://127.0.0.1:1|team#k$hash|'})"
    _compare
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _edit new "f = r['files']['writes']['json']
f['smatchet_config.json']['linear_accounts'][0]['user_hash'] = 'bbbbbbbbbbbb'
f['smatchet_field_catalog_cache.json']['Linear|http://127.0.0.1:1|team#ffffffffffff.aaaaaaaaaaaa|']['fields'] = ['title', 'state']
f['smatchet_field_catalog_cache.json']['Linear|http://127.0.0.1:1|team#kcccccccccccc|'] = {'fields': []}
f['smatchet_config.json']['other'] = 'x${hash}0'"
    _compare
    _fails "linear_accounts / 0 / user_hash: aaaaaaaaaaaa -> bbbbbbbbbbbb" "team#ffffffffffff.aaaaaaaaaaaa| / fields" \
        "team#kcccccccccccc|: <absent> ->" "smatchet_config.json / other: <absent> -> xba98765432100" "4 not approved"
    # A build that stores another value as the key's hash has lost the user's accounts.
    _records
    for side in old new; do
        _edit "$side" "r['meta']['api_key_sha256'] = '0123456789ab' + 'c' * 52
r['files']['writes']['json']['smatchet_config.json']['linear_accounts'] = [{'key_hash': '0123456789ab'}]"
    done
    _edit new "r['files']['writes']['json']['smatchet_config.json']['linear_accounts'][0]['key_hash'] = 'e3b0c44298fc'"
    _compare
    _fails "linear_accounts / 0 / key_hash: <api key hash> -> e3b0c44298fc" "1 not approved"
}

@test "floor: a session without stored tickets, or without a write, is named for every tracker" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import differential
problems = differential.floor_problems({"meta": {"tag": "x"}, "surface": {}, "steps": []}, (), 2)
for tracker in ("", "github-", "plane-", "linear-"):
    assert "x: no cache database with stored tickets was found after the session `%sreads`" % tracker in problems, (tracker, problems)
    for session in ("writes", "replay"):
        assert "x sent the tracker no write in the session `%s%s`" % (tracker, session) in problems, (tracker, session, problems)
PY
}

@test "rule connect-time: how long a refused connection took is not a difference, the rest of the text is" {
    _records
    # The port is one of the run's own: its placeholder must not keep the time from being found.
    _edit old 'r["meta"]["ports"] = {"tracker": 43001}
r["files"]["writes"]["json"]["smatchet_config.json"].update(
    a="lost: Failed to connect to 127.0.0.1:43001 after 0 ms: refused", b="Failed to connect to h port 7 after 1 ms: x", c="after 0 ms")'
    _edit new 'r["meta"]["ports"] = {"tracker": 43001}
r["files"]["writes"]["json"]["smatchet_config.json"].update(
    a="lost: Failed to connect to 127.0.0.1:43001 after 2031 ms: refused", b="Failed to connect to h port 7 after 40 ms: x", c="after 0 ms")'
    _compare
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _edit new 'c = r["files"]["writes"]["json"]["smatchet_config.json"]
c["a"], c["b"], c["c"] = c["a"].replace("refused", "timed out"), c["b"].replace("to h", "to other"), "after 3 ms"'
    _compare
    _fails "smatchet_config.json / a: " "smatchet_config.json / b: " "smatchet_config.json / c: after 0 ms -> after 3 ms" "3 not approved"
}

@test "compare: files, a build that names no usable key hash is compared as it is" {
    _records
    # Too short to be one: only the first digits of the key's hash.
    _edit old 'r["meta"]["api_key_sha256"] = "abc" + "d" * 61
r["files"]["writes"]["json"]["smatchet_config.json"]["linear_accounts"] = [{"key_hash": "secret"}]'
    _edit new 'r["meta"]["api_key_sha256"] = "abc" + "d" * 61
r["files"]["writes"]["json"]["smatchet_config.json"]["linear_accounts"] = [{"key_hash": "abc"}]'
    _compare
    _fails "linear_accounts / 0 / key_hash: secret -> abc"
}

@test "compare: files, a setting changed, a file added, a layout key changed" {
    _records
    _edit new 'f = r["files"]["writes"]
f["json"]["smatchet_config.json"]["theme"] = "light"
f["names"]["extra.json"] = True
f["ini"]["imgui.ini"] = {"[Window][Log]": {"DockId": "0x2"}}'
    _edit old 'r["files"]["writes"]["ini"]["imgui.ini"] = {"[Window][Log]": {"DockId": "0x1"}}'
    _compare
    _fails "files / writes / json / smatchet_config.json / theme: dark -> light" \
        "files / writes / names / extra.json: <absent> -> true" \
        "files / writes / ini / imgui.ini / [Window][Log] / DockId: 0x1 -> 0x2"
}

@test "compare: a difference that stays in the files after every session is one difference, and names the sessions" {
    _records
    for side in old new; do
        _edit "$side" 'r["files"]["later"] = json.loads(json.dumps(r["files"]["writes"]))
r["steps"].append(dict(r["steps"][4], session="writes"))
r["steps"].append(dict(r["steps"][4], session="later"))'
    done
    _edit new 'r["files"]["writes"]["json"]["smatchet_config.json"]["theme"] = "light"
r["files"]["later"]["json"]["smatchet_config.json"]["theme"] = "light"'
    _compare
    _fails "files / writes / json / smatchet_config.json / theme: dark -> light (and after: later)" "1 difference(s)"
    # The later sessions are part of what an entry approves: without them it names another difference.
    _approve '[{"where": ["files", "writes", "json", "smatchet_config.json", "theme"], "from": "dark", "to": "light",
                "kind": "intended", "why": "the default theme changed", "ref": "#12"}]'
    _compare
    _fails "NOT APPROVED  files / writes / json / smatchet_config.json / theme" "matches no difference"
    _approve '[{"where": ["files", "writes", "json", "smatchet_config.json", "theme"], "from": "dark", "to": "light",
                "also_in": ["later"], "kind": "intended", "why": "the default theme changed", "ref": "#12"}]'
    _compare
    _passes
    # The same key with ANOTHER value after the later session is a second difference.
    _edit new 'r["files"]["later"]["json"]["smatchet_config.json"]["theme"] = "blue"'
    _compare
    _fails "files / later / json / smatchet_config.json / theme: dark -> blue"
}

@test "compare: the two builds were not sent the same steps" {
    _records
    _edit new 'r["steps"][0]["arguments"] = {"full": True}'
    _compare
    _fails "were not sent the same steps in the same order"
    _records
    _edit new 'del r["steps"][1]'
    _compare
    _fails "were not sent the same steps in the same order"
}

@test "compare: a candidate step that does not come to what the script expects fails, though both builds agree" {
    _records
    for side in old new; do
        _edit "$side" 'r["steps"][0]["answer"] = {"ok": False, "error": {"code": "handler-error", "message": "no"}}'
    done
    _compare
    _fails "0 difference(s)" "step app.version#1 of session reads came to 'handler-error' in candidate" "COULD NOT BE DRIVEN"
}

@test "compare: a step with no answer, and a step the candidate alone was sent that failed" {
    _records
    for side in old new; do _edit "$side" 'r["steps"][0]["answer"] = {"no_answer": "timeout"}'; done
    _compare
    _fails "came to 'no-answer' in candidate"
    _records
    _edit new 'r["candidate_only_steps"] = [dict(r["steps"][0], id="new.command#1", answer={"ok": False, "error": {"code": "handler-error"}})]'
    _compare
    _fails "step new.command#1 of session reads came to 'handler-error'"
}

@test "compare: a step that names no expected outcome is refused" {
    _records
    _edit new 'del r["steps"][0]["expect"]'
    _compare
    [ "$status" -ne 0 ] || { echo "$output"; false; }
    [[ "$output" == *"names no expected outcome"* ]] || { echo "$output"; false; }
}

@test "compare: a record that is not one, or holds a key twice, is refused" {
    _records
    printf '{"schema": 1}' > "$W/new/record.json"
    _compare
    [ "$status" -eq 1 ]
    [[ "$output" == *"meta must hold tag, version and window"* ]] || { echo "$output"; false; }
    _records
    # A valid record with one key written twice: only the duplicate is wrong with it.
    "$PY" - "$W/new/record.json" <<'PY'
import sys
text = open(sys.argv[1], encoding="utf-8").read()
assert text.startswith('{"schema": 1, ')
open(sys.argv[1], "w", encoding="utf-8").write('{"schema": 1, "schema": 1, ' + text[len('{"schema": 1, '):])
PY
    _compare
    [ "$status" -eq 1 ]
    [[ "$output" == *"duplicate key"* ]] || { echo "$output"; false; }
    _records
    rm "$W/old/record.json"
    _compare
    [ "$status" -eq 1 ]
    [[ "$output" != *"Traceback"* && "$output" == *"record.json"* ]] || { echo "$output"; false; }
}

# ============================================================================= compare: the normalisation rules

@test "rule run-clock: a time outside the run is not replaced" {
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["startedAt"] = "2020-02-02T02:02:02.000Z"'
    _compare
    _fails "answers / reads / app.version#1 / data / startedAt: <now dddd-dd-ddTdd:dd:dd.dddZ> -> 2020-02-02T02:02:02.000Z"
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["epoch"] = 1500000000'
    _compare
    _fails "answers / reads / app.version#1 / data / epoch: <now epoch-s> -> 1500000000"
}

@test "rule run-clock: a time in another format is a difference, and so is a time where there was none" {
    _records
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["startedAt"] = d["startedAt"].replace(".000Z", "Z")'
    _compare
    _fails "startedAt: <now dddd-dd-ddTdd:dd:dd.dddZ> -> <now dddd-dd-ddTdd:dd:ddZ>"
    _records
    _edit new 'r["database"]["writes"]["tables"]["tickets_v2"]["rows"][0]["fetched_at"] = None'
    _compare
    _fails "database / writes / rows / tickets_v2 / UPG-1 / fetched_at: <now"
}

@test "rule build-version: another version than the build's own is not replaced" {
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["version"] = "0.7.0"'
    _compare
    _fails "answers / reads / app.version#1 / data / version: <version> -> 0.7.0"
}

@test "rule build-identity: the commit and build time a build reports about itself are not differences; its branch is printed" {
    _records
    _edit old 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "84799bf62ceaf92f65e086ded99738fe71b3c397", "shaShort": "84799bf62cea", "branch": "develop"}
d["build"] = {"dateTime": "Aug  5 2026 18:24:23"}
d["origin"] = "built from 84799bf62cea on develop"'
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "dd8c2a3e20f973cdace8c637efd80bc60d7b0f0e", "shaShort": "dd8c2a3e20f9", "branch": "v1.0.0"}
d["build"] = {"dateTime": "Aug 18 2026 16:22:48"}
d["origin"] = "built from dd8c2a3e20f9 on develop"'
    _compare
    # A draft build is stamped with its branch and the release build of the same commit with its tag: printed.
    _passes
    [[ "$output" == *'built from: the old build reports the branch "develop", the candidate "v1.0.0" (printed, not compared)'* ]]
    # Only the build's own branch, and only as the value of a member named `branch`.
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["git"]["branch"] = "v1.0.0"; d["default"] = "v1.0.0"; d["branch"] = "main"'
    _edit old 'd = r["steps"][0]["answer"]["data"]; d["default"] = "develop"; d["branch"] = "trunk"'
    _compare
    _fails "2 difference(s)" "data / branch: trunk -> main" "data / default: develop -> v<version>"
    # A member named `branch` anywhere else keeps its value, also when it is the build's own branch.
    _edit old 'd = r["steps"][0]["answer"]["data"]; d["default"] = "x"; d["branch"] = "develop"'
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["default"] = "x"; d["branch"] = "v1.0.0"'
    _compare
    _fails "1 difference(s)" "data / branch: develop -> v<version>"
    _edit old 'd = r["steps"][0]["answer"]["data"]; d["default"] = "develop"; d["branch"] = "trunk"'
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["default"] = "v1.0.0"; d["branch"] = "main"'
    # What a build writes when it could not ask git is not a ref, and stays.
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["git"]["branch"] = "unknown"; d["default"] = "develop"; d["branch"] = "trunk"'
    _compare
    _fails "1 difference(s)" "data / git / branch: <build branch> -> unknown"
    _edit new 'r["steps"][0]["answer"]["data"]["git"]["branch"] = "(detached)"'
    _compare
    _fails "1 difference(s)" "data / git / branch: <build branch> -> (detached)"
}

@test "draft to release: entries completed from a draft run on a branch build approve the tag build of the same code" {
    _records
    local pretty='import json
d = r["steps"][0]["answer"]["data"]
r["steps"].append({"id": "cli one line", "session": "cli", "command": None, "class": "call",
                   "arguments": {"argv": ["cmd", "app.version", "--spawn"]}, "expect": "exit 0",
                   "answer": {"exit_code": 0, "stdout": {"data": dict(d)}, "stderr": ""}})
r["steps"].append({"id": "cli on lines", "session": "cli", "command": None, "class": "call", "layout": "cli one line",
                   "arguments": {"argv": ["cmd", "app.version", "--spawn", "--pretty"]}, "expect": "exit 0",
                   "answer": {"exit_code": 0, "stdout": json.dumps({"data": d}, indent=2, sort_keys=True) + "\n", "stderr": ""}})'
    _edit old 'd = r["steps"][0]["answer"]["data"]; d["git"] = {"branch": "v0.7.0"}; d["sqlite"] = "3.3.1"
d["build"] = {"compilerVersion": "19.44.35222.0", "cmakeVersion": "3.31.6"}'
    _edit old "$pretty"
    local pretty_again='import json
r["steps"][-1]["answer"]["stdout"] = json.dumps({"data": r["steps"][0]["answer"]["data"]}, indent=2, sort_keys=True) + chr(10)'
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["git"] = {"branch": "develop"}; d["sqlite"] = "3.4.0"; d["agentDebug"] = False
d["build"] = {"compilerVersion": "19.44.35230.0", "cmakeVersion": "3.31.8"}'
    _edit new "$pretty"
    _compare --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"5 difference(s)"* && "$output" == *"layout: 1 pretty-printed answer(s)"* ]] || { echo "$output"; false; }
    "$PY" - "$W/report/proposed-entries.json" "$W/approved.json" <<'PY'
import json, sys
entries = json.load(open(sys.argv[1]))
assert sorted(entry["where"][-1] for entry in entries) == ["agentDebug", "agentDebug", "sqlite", "sqlite", "stdout"], entries
layout = [entry for entry in entries if entry["where"][-1] == "stdout"][0]
assert "3.4.0" not in layout["to"] and "develop" not in layout["to"] and '"agentDebug": <flag>' in layout["to"], layout
for entry in entries:
    entry.update(kind="intended", why="a newer SQLite and the agent debug flag", ref="#77")
json.dump({"baseline": "v0.7.0", "entries": entries}, open(sys.argv[2], "w"))
PY
    # The release run: the same code, stamped with its tag.
    local stamped='import json
d = r["steps"][0]["answer"]["data"]; d["git"]["branch"] = "v1.0.0"
d["build"] = {"compilerVersion": "19.44.35231.0", "cmakeVersion": "3.31.9-msvc1"}  # the runner image moved by a patch
r["steps"][-2]["answer"]["stdout"] = {"data": dict(d)}
r["steps"][-1]["answer"]["stdout"] = json.dumps({"data": d}, indent=INDENT, sort_keys=True) + END'
    _edit new "INDENT, END = 2, chr(10); $stamped"
    _compare
    _passes
    # The values of the pretty form are compared nowhere else, so they must be the one-line form's.
    _edit new 'import json
r["steps"][-1]["answer"]["stdout"] = json.dumps({"data": dict(r["steps"][0]["answer"]["data"], sqlite="9.9.9")}, indent=2, sort_keys=True) + chr(10)'
    _compare
    _fails "candidate: step cli on lines prints other values than step cli one line" "COULD NOT BE DRIVEN"
    _edit old 'import json
r["steps"][-1]["answer"]["stdout"] = json.dumps({"data": dict(r["steps"][0]["answer"]["data"], sqlite="9.9.9")}, indent=2, sort_keys=True) + chr(10)'
    _compare
    _fails "v0.7.0: step cli on lines prints other values than step cli one line"
    _edit old "$pretty_again"
    # A final newline that is gone is a change of the layout.
    _edit new "INDENT, END = 2, str(); $stamped"
    _compare
    _fails "NOT APPROVED  answers / cli / cli on lines / stdout"
    [[ "$output" == *'built with: the old build {"cmakeVersion": "3.31.6", "compilerVersion": "19.44.35222.0"}, the candidate {"cmakeVersion": "3.31.9-msvc1", "compilerVersion": "19.44.35231.0"}'* ]] || { echo "$output"; false; }
    # A new minor version of the compiler is a difference; so is the same member anywhere but under `build`.
    _edit new 'd = r["steps"][0]["answer"]["data"]; d["build"]["compilerVersion"] = "19.45.1.0"; d["compilerVersion"] = "1.2.3"
r["steps"][-2]["answer"]["stdout"] = {"data": dict(d)}'
    _edit old 'r["steps"][0]["answer"]["data"]["compilerVersion"] = "1.2.4"'
    _compare
    [[ "$output" == *"app.version#1 / data / build / compilerVersion: 19.44.<patch> -> 19.45.<patch>"* && "$output" == *"app.version#1 / data / compilerVersion: 1.2.4 -> 1.2.3"* ]] || { echo "$output"; false; }
    _edit old 'del r["steps"][0]["answer"]["data"]["compilerVersion"]'
    _edit new "INDENT, END = 2, chr(10); del r['steps'][0]['answer']['data']['compilerVersion']; $stamped"
    # The layout itself is still compared: another indentation is a difference.
    _edit new "INDENT, END = 4, chr(10); $stamped"
    _compare
    _fails "NOT APPROVED  answers / cli / cli on lines / stdout" "matches no difference"
}

@test "the committed approved-changes files load, and the one release.yml reads names a release" {
    run "$PY" - "$REPO_ROOT" <<'PY'
import os, re, sys
sys.path.insert(0, os.path.join(sys.argv[1], "scripts", "publish", "lib"))
import differential
for name in ("scripts/publish/differential-approved.json", "tests/fixtures/differential/approved-v0.6.9-to-v0.7.0.json"):
    baseline, entries = differential.load_approved(os.path.join(sys.argv[1], name))
    assert re.match(r"^v\d+\.\d+\.\d+$", baseline), (name, baseline)
    print(name, baseline, len(entries))
# The frame v0.6.9 draws before the scenario's settings are applied: both desktop user-info entries name it, with
# its own measurement each. Any other draw of the old build stays an unapproved difference.
separate = [entry for entry in entries if entry["where"] == ["images", "user-info-desktop-separate", "pixels"]]
assert len(separate) == 1 and separate[0]["other_draws"] == [{"region": [0, 95, 1027, 673], "pixels": 205709}], separate
# Which other draws nobody has looked at: exactly these, and the explanation of each says so. A draw is taken off
# this list in the pull request that writes what its pictures show.
unseen = sorted(entry["where"][1] for entry in entries if entry["where"][0] == "images"
                and any(drawn.get("not_seen") for drawn in entry.get("other_draws", [])))
assert unseen == ["code-syntax-coloring", "command-palette-fuzzy", "user-info-narrow-separate", "user-info-narrow-unified"], unseen
for entry in entries:
    if entry["where"][0] == "images" and entry["where"][1] in unseen:
        assert "nobody has opened its pictures" in entry["why"], entry["where"]
syntax = [entry for entry in entries if entry["where"] == ["images", "code-syntax-coloring", "pixels"]][0]
assert (syntax["kind"], syntax["ref"]) == ("intended", "#1952") and "Scripting window" in syntax["why"], syntax
drawn = lambda region, count: differential.matched_draw(  # noqa: E731
    separate[0], [{"where": ["images", "user-info-desktop-separate", "pixels"], "region": region, "count": count}])
assert drawn([125, 248, 997, 270], 3697) == "the entry's own measurement, 3697 pixels in [125, 248, 997, 270]"
assert drawn([0, 95, 1027, 673], 205709) == "other draw 1, 205709 pixels in [0, 95, 1027, 673]"
for region, count in (([0, 95, 1027, 584], 155112), ([0, 95, 1027, 673], 150000), ([0, 0, 1027, 748], 205709), ([125, 248, 997, 270], 9000)):
    assert drawn(region, count) is None, (region, count)
assert all("first-start frame" in entry["why"] and "wrong docked tab" not in entry["why"] for entry in entries
           if entry["where"][0] == "images" and entry["where"][1].startswith("user-info-desktop-")), "the two explanations"
# The field-list race of both published builds, seen with Jira, Linear and GitHub (which lists the
# comments field anyway): each place in both directions, every one `sometimes`.
race = sorted((entry["where"][1], entry["where"][-1], entry["kind"], differential.canonical(entry["from"]), differential.canonical(entry["to"]))
              for entry in entries if entry["ref"] == "#3482")
assert all("sometimes" in entry for entry in entries if entry["ref"] == "#3482")
history = differential.canonical({"id": "history", "name": "History", "type": ""})
comments = differential.canonical({"id": "comments", "name": "Comments", "type": "number"})
assert race == sorted([(session,) + place for session in ("reads", "linear-reads") for place in [
    ("history", "regression", history, '"<absent>"'), ("history", "old-build-defect", '"<absent>"', history),
    ("comments", "regression", comments, '"<absent>"'), ("comments", "old-build-defect", '"<absent>"', comments),
    ("total", "regression", "7", "5"), ("total", "old-build-defect", "5", "7")]] + [("github-reads",) + place for place in [
    ("history", "regression", history, '"<absent>"'), ("history", "old-build-defect", '"<absent>"', history),
    ("total", "regression", "25", "24"), ("total", "old-build-defect", "24", "25")]]), race
# The toolchain rule: the patch and what follows it, only in a version of three parts or more, only under `build`.
context = differential.Context({"meta": {"window": [1000.0, 2000.0], "version": "9.9.9"}, "steps": []})
versions = {"compilerVersion": "19.44.35228.0", "cmakeVersion": "3.31.6-msvc6"}
assert differential.normalise({"build": dict(versions)}, context) == {"build": {"compilerVersion": "19.44.<patch>", "cmakeVersion": "3.31.<patch>"}}
for kept in ("3.31", "19", "3.31.x", "v3.31.6", "3.31.6 (preview)", ""):
    assert differential.normalise({"build": {"cmakeVersion": kept}}, context) == {"build": {"cmakeVersion": kept}}, kept
assert differential.normalise({"other": dict(versions)}, context) == {"other": versions}
assert differential.normalise({"build": {"version": "3.31.6"}}, context) == {"build": {"version": "3.31.6"}}
# A list of events (the audit file's lines): one event more is one difference, and nothing after it moves.
line = lambda action, **more: dict({"action": action}, **more)  # noqa: E731
def differences(old, new):
    found = []
    differential.diff_values(old, new, [], [], found)
    return [(d["where"], d["from"], d["to"]) for d in found]
events = [line("create", n=1), line("replay", n=2), line("create", n=3)]
assert differences(events, [line("create", n=1), line("edit", n=9), line("replay", n=2), line("create", n=3)]) == [
    (["edit#1"], differential.ABSENT, line("edit", n=9))]
# What the keys must not hide: an event that is gone, one that changed, and two that changed places.
assert differences(events, events[:1] + events[2:]) == [(["replay#1"], line("replay", n=2), differential.ABSENT)]
assert differences(events, events[:2]) == [(["create#2"], line("create", n=3), differential.ABSENT)]
assert differences(events, [line("create", n=1), line("replay", n=7), line("create", n=3)]) == [(["replay#1", "n"], 2, 7)]
assert differences(events, [line("replay", n=2), line("create", n=1), line("create", n=3)]) == [
    ([differential.ORDER], ["create#1", "replay#1", "create#2"], ["replay#1", "create#1", "create#2"])]
assert differences(events, [line("create", n=3), line("replay", n=2), line("create", n=1)]) == [
    (["create#1", "n"], 1, 3), (["create#2", "n"], 3, 1)]
# Events without a kind in either build are found by position, as before.
assert differences([{"action": ""}, {"n": 1}], [{"action": ""}, {"n": 2}]) == [(["1", "n"], 1, 2)]
assert differences([line("a"), "text"], [line("b"), "text"]) == [(["0", "action"], "a", "b")]
# Key bindings are told apart by their command. One added in the middle is one difference; one that is gone, one
# moved to another chord, and a chord that now belongs to another command are each named.
bind = lambda command, key: {"command_id": command, "hotkey": key}  # noqa: E731
keys = [bind("a", "F1"), bind("c", "F3")]
assert differences(keys, [bind("a", "F1"), bind("b", "F2"), bind("c", "F3")]) == [(["b"], differential.ABSENT, bind("b", "F2"))]
assert differences(keys, [bind("c", "F3")]) == [(["a"], bind("a", "F1"), differential.ABSENT)]
assert differences(keys, [bind("a", "F9"), bind("c", "F3")]) == [(["a", "hotkey"], "F1", "F9")]
assert differences(keys, [bind("a", "F3"), bind("c", "F1")]) == [(["a", "hotkey"], "F1", "F3"), (["c", "hotkey"], "F3", "F1")]
assert differences(keys, [bind("d", "F1"), bind("c", "F3")]) == [(["a"], bind("a", "F1"), differential.ABSENT), (["d"], differential.ABSENT, bind("d", "F1"))]
# One command bound several times is told apart by its arguments, as the product tells bindings apart.
focus = lambda index, key: {"command_id": "pane.focus", "args_json": '{"index":%d}' % index, "hotkey": key}  # noqa: E731
table = [bind("a", "F1"), focus(1, "Alt+1"), focus(2, "Alt+2"), dict(bind("c", "F3"), args_json="{}")]
assert differences(table, table[:1] + [bind("b", "F2")] + table[1:2] + [focus(2, "Alt+9")] + table[3:]) == [
    (['pane.focus {"index":2}', "hotkey"], "Alt+2", "Alt+9"), (["b"], differential.ABSENT, bind("b", "F2"))]
# The same command with the same arguments twice, or an element without a command (a toolbar's separator): by
# position, nothing is guessed and no key is empty.
assert differences([bind("a", "F1"), bind("a", "F2")], [bind("a", "F2"), bind("a", "F1")]) == [(["0", "hotkey"], "F1", "F2"), (["1", "hotkey"], "F2", "F1")]
assert differences([bind("a", "F1"), bind("", "")], [bind("a", "F1"), bind("", "x")]) == [(["1", "hotkey"], "", "x")]
# A write is recorded when it begins and with its result: a begin line more does not move the results.
phase = lambda action, name, n: {"action": action, "phase": name, "n": n}  # noqa: E731
assert differences([phase("edit", "result", 1), phase("edit", "result", 2)],
                   [phase("edit", "begin", 0), phase("edit", "result", 1), phase("edit", "result", 2)]) == [
    (["edit.begin#1"], differential.ABSENT, phase("edit", "begin", 0))]
# A line found by its kind can still be written as `*` in an entry: it is an element of a list.
found = []
differential.diff_values([line("create", n=1)], [line("create", n=2)], [], [], found)
assert found[0]["keyed"] == [True, False], found
# Where an unmatched old-build-defect entry is read in the candidate's answer: by the names a difference has.
answers = {"s": {"step": {"rows": [{"id": "A", "v": 1}, {"id": "B", "v": 2}], "twice": ["x", "x", "y"], "*": 3, "1": [{"id": "1", "v": 9}, {"id": "0", "v": 8}]}}}
at = lambda *path: differential.value_at(answers, ["s", "step"] + list(path))  # noqa: E731
assert at("rows", "B", "v") == 2 and at("rows", "1", "v") == 2 and at("rows", "<order>") == ["A", "B"]
assert at("twice", "1") == "x" and at("\\*") == 3 and at("*") == "<absent>"
assert at("1", "1", "v") == 9 and at("1", "0", "v") == 8  # a key wins over a position
assert at("rows", "C") == "<absent>" and at("rows", "C", "v") is differential.NO_PLACE
assert differential.value_at(answers, ["s", "other", "rows"]) is differential.NO_PLACE and at("rows", "A", "v", "deeper") is differential.NO_PLACE
entry = {"where": ["answers", "s", "step", "rows", "<order>"], "from": ["B", "A"], "to": ["A", "B"], "kind": "old-build-defect", "sometimes": "a race"}
assert differential.unmatched_old_defect(entry, [entry], answers, False) == ("the candidate holds the entry's new value", None)
assert differential.unmatched_old_defect(dict(entry, to=["B", "A"], **{"from": ["A", "B"]}), [], answers, False)[0] is None
# One more element in the candidate is its own difference: the order entry names the elements both builds hold.
wider = {"s": {"step": {"rows": answers["s"]["step"]["rows"] + [{"id": "C", "v": 3}]}}}
assert differential.unmatched_old_defect(entry, [entry], wider, False)[1] is None
position = {"where": ["answers", "s", "step", "twice", "2"], "from": "z", "to": "y", "kind": "old-build-defect", "sometimes": "a race"}
assert differential.unmatched_old_defect(position, [position], answers, False)[1] is None
assert differential.unmatched_old_defect(dict(position, to="q"), [], answers, False)[0] is None
PY
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"approved-v0.6.9-to-v0.7.0.json v0.6.9 86"* ]] || { echo "$output"; false; }
}

@test "rule build-identity: a commit that is not the build's own, and the branch as a word in a sentence, stay" {
    _records
    _edit old 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "84799bf62ceaf92f65e086ded99738fe71b3c397", "shaShort": "84799bf62cea", "branch": "develop"}
d["origin"] = "synced from develop at 1111111111111111"'
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "dd8c2a3e20f973cdace8c637efd80bc60d7b0f0e", "shaShort": "dd8c2a3e20f9", "branch": "main"}
d["origin"] = "synced from main at 2222222222222222"'
    _compare
    _fails "answers / reads / app.version#1 / data / origin: synced from develop at 1111111111111111 -> synced from main at 2222222222222222"
}

@test "rule build-identity: unknown, a cut commit, a short form of another commit and another time format stay" {
    _records
    _edit old 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "84799bf62ceaf92f65e086ded99738fe71b3c397", "shaShort": "84799bf62cea"}
d["build"] = {"dateTime": "Aug  5 2026 18:24:23"}'
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "unknown", "shaShort": "unknown"}
d["build"] = {"dateTime": "2026-08-18 16:22"}
d["state"] = "unknown"'
    _compare
    _fails "data / git / sha: <build commit> -> unknown" "data / git / shaShort: <build commit, short> -> unknown" \
        "data / build / dateTime: <build time> -> 2026-08-18 16:22" "data / state: <absent> -> unknown"
    _edit new 'd = r["steps"][0]["answer"]["data"]
d["git"] = {"sha": "dd8c2a3e20f973cdace8c637efd80bc60d7b0f0e", "shaShort": "84799bf62cea"}
d["build"] = {"dateTime": "Aug 18 2026 16:22:48"}; del d["state"]'
    _compare
    _fails "1 difference(s)" "data / git / shaShort: <build commit, short> -> 84799bf62cea"
    _edit new 'r["steps"][0]["answer"]["data"]["git"] = {"sha": "dd8c2a3e", "shaShort": "dd8c2a3e"}'
    _compare
    _fails "data / git / sha: <build commit> -> dd8c2a3e"
}

@test "rule build-identity: two builds that report one commit are one build, and the run fails" {
    _records
    _edit old 'r["steps"][0]["answer"]["data"]["git"] = {"sha": "84799bf62ceaf92f65e086ded99738fe71b3c397"}'
    _edit new 'r["steps"][0]["answer"]["data"]["git"] = {"sha": "84799bf62ceaf92f65e086ded99738fe71b3c397"}'
    _compare
    _fails "both builds report the commit 84799bf62ceaf92f65e086ded99738fe71b3c397" "COULD NOT BE DRIVEN"
}

@test "rule run-port: the ports a run picked are not part of a difference, in a value, a key or a row's identity" {
    # Two runs of the same two builds must print the same lines, or an approved entry of one run matches nothing
    # in the next: the ports are picked anew for each run. Both spellings: host:port, and libcurl's "port N".
    _records
    _edit new 'r["meta"]["ports"] = {"tracker": 56394, "endpoint": 56395, "cli": 56396}
c = r["files"]["writes"]["json"]["smatchet_config.json"]
c["token_site"] = "http://127.0.0.1:56394"
c["sites"] = {"Jira|http://127.0.0.1:56394|": {"kindKeyed": True}}
d = r["steps"][0]["answer"]["data"]
d["warning"] = "Failed to connect to 127.0.0.1 port 56394 after 0 ms"
d["endpoint"] = "http://127.0.0.1:56395/mcp, client on 127.0.0.1:56396"'
    _compare
    _fails "4 difference(s)" \
        "files / writes / json / smatchet_config.json / token_site: <absent> -> http://127.0.0.1:<tracker port>" \
        "files / writes / json / smatchet_config.json / sites: <absent> -> {\"Jira|http://127.0.0.1:<tracker port>|\":{\"kindKeyed\":true}}" \
        "answers / reads / app.version#1 / data / warning: <absent> -> Failed to connect to 127.0.0.1 port <tracker port> after <n> ms" \
        "data / endpoint: <absent> -> http://127.0.0.1:<endpoint port>/mcp, client on 127.0.0.1:<cli port>"
    [[ "$output" != *"5639"* ]] || { echo "$output"; false; }
    # The same values on both sides, each record with its own run's ports, are no difference at all.
    _edit old 'r["meta"]["ports"] = {"tracker": 60946, "endpoint": 60947, "cli": 60948}
c = r["files"]["writes"]["json"]["smatchet_config.json"]
c["token_site"] = "http://127.0.0.1:60946"
c["sites"] = {"Jira|http://127.0.0.1:60946|": {"kindKeyed": True}}
d = r["steps"][0]["answer"]["data"]
d["warning"] = "Failed to connect to 127.0.0.1 port 60946 after 0 ms"
d["endpoint"] = "http://127.0.0.1:60947/mcp, client on 127.0.0.1:60948"'
    _compare
    _passes
    # A row whose identity holds the port is the same row in both records.
    _edit old 'r["database"]["writes"]["tables"]["tickets_v2"]["rows"][0]["backend_key"] = "Jira@127.0.0.1:60946"'
    _edit new 'r["database"]["writes"]["tables"]["tickets_v2"]["rows"][0]["backend_key"] = "Jira@127.0.0.1:56394"'
    _compare
    _passes
}

@test "rule run-port: two rows that become one identity are both kept, and the run draws three different ports" {
    "$PY" - "$RUN" <<'PY'
import importlib.util, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(sys.argv[1]), "lib"))
import differential
context = differential.Context({"meta": {"window": [1000.0, 2000.0], "version": "9.9.9",
                                         "ports": {"tracker": 56394}}, "steps": []})
table = {"key": ["id"], "columns": ["id", "v"],
         "rows": [{"id": "127.0.0.1:56394", "v": 1}, {"id": "127.0.0.1:<tracker port>", "v": 2}]}
rows = differential._rows("some_table", table, context)
assert sorted(rows) == ["127.0.0.1:<tracker port>", "127.0.0.1:<tracker port>#2"], rows
assert sorted(row["v"] for row in rows.values()) == [1, 2], rows
spec = importlib.util.spec_from_file_location("differential_run", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
handed = iter([5, 5, 5, 7, 8, 9])
assert run.distinct_ports(lambda: next(handed)) == {"tracker": 7, "endpoint": 8, "cli": 9}
assert run.distinct_ports(lambda: 5, tries=3) is None
PY
}

@test "rule run-port: a port that is not the run's own, another host and a record without ports stay as they are" {
    _records
    _edit old 'r["meta"]["ports"] = {"tracker": 60946, "endpoint": 60947, "cli": 60948}
r["files"]["writes"]["json"]["smatchet_config.json"]["token_site"] = "http://127.0.0.1:60946"'
    # The candidate stores the endpoint's port where the tracker's belongs, a port nobody picked, a longer
    # number that only starts like its port, and another host with its port.
    _edit new 'r["meta"]["ports"] = {"tracker": 56394, "endpoint": 56395, "cli": 56396}
c = r["files"]["writes"]["json"]["smatchet_config.json"]
c["token_site"] = "http://127.0.0.1:56395"; c["sink"] = "127.0.0.1:9"; c["long"] = "127.0.0.1:563940"
c["proxy"] = "http://10.0.0.7:56394"; c["other"] = "1127.0.0.1:56394"'
    _compare
    _fails "5 difference(s)" "token_site: http://127.0.0.1:<tracker port> -> http://127.0.0.1:<endpoint port>" \
        "sink: <absent> -> 127.0.0.1:9" "long: <absent> -> 127.0.0.1:563940" \
        "proxy: <absent> -> http://10.0.0.7:56394" "other: <absent> -> 1127.0.0.1:56394"
    # A record that names no ports (one made before this rule) has none replaced.
    _records
    _edit new 'r["files"]["writes"]["json"]["smatchet_config.json"]["token_site"] = "http://127.0.0.1:56394"'
    _compare
    _fails "token_site: <absent> -> http://127.0.0.1:56394"
    # What meta.ports may hold is checked: a role nobody knows, a value that is no port, one port for two roles.
    local bad
    for bad in '{"tracker": 1, "other": 2}' '{"tracker": "56394"}' '{"tracker": 70000}' '{"tracker": true}' \
        '{"tracker": 5, "cli": 5}' '[1, 2]'; do
        _records
        _edit new "import json; r['meta']['ports'] = json.loads('$bad')"
        _compare
        [ "$status" -eq 1 ] || { echo "$bad: status $status"; echo "$output"; false; }
        [[ "$output" == *"meta.ports"* && "$output" != *"Traceback"* ]] || { echo "$bad"; echo "$output"; false; }
    done
}

@test "rule run-identity-name: a process id, a clock time and an address in a name are not differences" {
    _records
    _edit old 'n = r["files"]["writes"]["names"]
n["Smatchet-1532.log"] = True; n["Smatchet-808.log"] = True; n["perf/perf-snapshot-20261228-202514.json"] = True
r["surface"]["lua_main"]["sol.gc@140703053967989"] = "userdata"'
    _edit new 'n = r["files"]["writes"]["names"]
n["Smatchet-1284.log"] = True; n["Smatchet-77.log"] = True; n["perf/perf-snapshot-20261228-202902.json"] = True
r["surface"]["lua_main"]["sol.gc@140700056772322"] = "userdata"'
    _compare
    _passes
}

@test "rule run-identity-name: one log fewer, another file name, one address key more, an address in another key" {
    _records
    _edit old 'n = r["files"]["writes"]["names"]
n["Smatchet-1532.log"] = True; n["Smatchet-808.log"] = True; n["Smatchet-notes.log"] = True
r["surface"]["lua_main"]["sol.gc@140703053967989"] = "userdata"
r["surface"]["lua_main"]["handle@1234567"] = "userdata"'
    _edit new 'n = r["files"]["writes"]["names"]
n["Smatchet-1284.log"] = True; n["Smatchet-other.log"] = True
r["surface"]["lua_main"]["sol.gc@140700056772322"] = "userdata"
r["surface"]["lua_main"]["sol.gc@140700056772328"] = "userdata"
r["surface"]["lua_main"]["handle@7654321"] = "userdata"'
    _compare
    # The logs are not counted (Windows may give two processes one id): 2 against 1 is printed, not a difference.
    [[ "$output" != *"Smatchet-<pid>.log"* ]] || { echo "$output"; false; }
    [[ "$output" == *"logs: 2 per-process log file(s) from the old build, 1 from the candidate"* ]] || { echo "$output"; false; }
    _fails "6 difference(s)" "files / writes / names / Smatchet-notes.log: true -> <absent>" \
        "files / writes / names / Smatchet-other.log: <absent> -> true" \
        "surface / lua_main / sol.gc@<address>: userdata -> <absent>" \
        "surface / lua_main / sol.gc@<address> x2: <absent> -> userdata" \
        "surface / lua_main / handle@1234567: userdata -> <absent>"
}

@test "rule run-identity-name: only the digits are replaced, and merged names keep every distinct value" {
    _records
    _edit old 'n = r["files"]["writes"]["names"]
n["Smatchet-1532.log"] = True; n["perf/perf-snapshot-20261228-202514.json"] = True
r["surface"]["lua_main"]["sol.gc@1"] = "userdata"; r["surface"]["lua_main"]["sol.gc@2"] = "userdata"'
    _edit new 'n = r["files"]["writes"]["names"]
n["Smatchet-12abc.log"] = True; n["perf/perf-snapshot-notes.json"] = True
r["surface"]["lua_main"]["sol.gc@3"] = "userdata"; r["surface"]["lua_main"]["sol.gc@4"] = "function"'
    _compare
    _fails "files / writes / names / Smatchet-<pid>.log: true -> <absent>" \
        "files / writes / names / Smatchet-12abc.log: <absent> -> true" \
        "files / writes / names / perf/perf-snapshot-<time>.json: true -> <absent>" \
        "files / writes / names / perf/perf-snapshot-notes.json: <absent> -> true" \
        "surface / lua_main / sol.gc@<address> x2"
    # Merged names keep how many of each value there were.
    _records
    _edit old 'm = r["surface"]["lua_main"]
m["sol.gc@1"] = "userdata"; m["sol.gc@2"] = "userdata"; m["sol.gc@3"] = "userdata"; m["sol.gc@4"] = "function"'
    _edit new 'm = r["surface"]["lua_main"]
m["sol.gc@1"] = "userdata"; m["sol.gc@2"] = "function"; m["sol.gc@3"] = "function"; m["sol.gc@4"] = "function"'
    _compare
    _fails "surface / lua_main / sol.gc@<address> x4"
}

@test "a list of text with a repeated element is compared by position, element by element" {
    _records
    _edit old 'r["steps"][0]["answer"]["data"]["labels"] = ["bug", "bug", "ui"]'
    _edit new 'r["steps"][0]["answer"]["data"]["labels"] = ["bug", "ui", "ui"]'
    _compare
    _fails "1 difference(s)" "data / labels / 1: bug -> ui"
}

@test "compare: surface, a file the installer no longer ships is a difference" {
    _records
    _edit old 'r["surface"]["installed"] = {"Smatchet.exe": True, "Scripts/SmatchetHooks.lua": True}'
    _edit new 'r["surface"]["installed"] = {"Smatchet.exe": True}'
    _compare
    _fails "surface / installed / Scripts/SmatchetHooks.lua: true -> <absent>"
}

@test "limit timings: a step's measured durations are compared by type, every other member exactly" {
    _records
    _edit old 's = r["steps"][0]; s["timings"] = ["wall_clock_ms"]
s["answer"]["data"]["wall_clock_ms"] = 0.096; s["answer"]["data"]["edits"] = 1'
    _edit new 's = r["steps"][0]; s["timings"] = ["wall_clock_ms"]
s["answer"]["data"]["wall_clock_ms"] = 0.1223; s["answer"]["data"]["edits"] = 1'
    _compare
    _passes
    [[ "$output" == *"1 step(s) with measured durations compared by type"* ]] || { echo "$output"; false; }
    _edit new 's = r["steps"][0]; s["answer"]["data"]["wall_clock_ms"] = "slow"; s["answer"]["data"]["edits"] = 2'
    _compare
    _fails "app.version#1 / data / wall_clock_ms: <number> -> slow" "app.version#1 / data / edits: 1 -> 2"
    # A flag under a duration's name is not a duration: it is compared as it is.
    _edit old 'r["steps"][0]["answer"]["data"]["wall_clock_ms"] = True'
    _edit new 's = r["steps"][0]; s["answer"]["data"]["wall_clock_ms"] = False; s["answer"]["data"]["edits"] = 1'
    _compare
    _fails "app.version#1 / data / wall_clock_ms: true -> false"
    # Whether a duration met its target is timing too, once the step says so: a flag, and no other value under its name.
    _edit old 's = r["steps"][0]; s["timed_flags"] = ["ok_mean"]; s["answer"]["data"].update(wall_clock_ms=1.0, ok_mean=True, ok_p99=True)'
    _edit new 's = r["steps"][0]; s["timed_flags"] = ["ok_mean"]; s["answer"]["data"].update(wall_clock_ms=2.0, ok_mean=False, ok_p99=True)'
    _compare
    _passes
    _edit new 's = r["steps"][0]; s["answer"]["data"].update(ok_mean=1, ok_p99=False)'
    _compare
    _fails "app.version#1 / data / ok_mean: <bool> -> 1" "app.version#1 / data / ok_p99: true -> false" "2 not approved"
}

@test "rule secret-setting: a secret stored in clear, a key gone, a value emptied; and no value is ever printed" {
    _records
    _edit new 'c = r["files"]["writes"]["json"]["smatchet_config.json"]
c["token_enc"] = "c2VjcmV0LXZhbHVlLW5ldmVyLXByaW50ZWQ="
c["github_pat"] = "secret-value-never-printed"
c["plane_api_key_enc"] = ""'
    _edit old 'r["files"]["writes"]["json"]["smatchet_config.json"]["plane_api_key_enc"] = "AQAAANCMnd8old"'
    _compare
    _fails "files / writes / json / smatchet_config.json / token_enc: <encrypted> -> <not encrypted>" \
        "files / writes / json / smatchet_config.json / github_pat: <absent> -> <secret>" \
        "files / writes / json / smatchet_config.json / plane_api_key_enc: <encrypted> ->"
    [[ "$output" != *"never-printed"* && "$output" != *"c2VjcmV0"* && "$output" != *"AQAAANCMnd8"* ]]
    run grep -rlE "never-printed|c2VjcmV0|AQAAANCMnd8" "$W/report"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
}

@test "rule volatile-column: the tick columns are left out, the error column and the payload are not" {
    _records
    _edit new 'row = r["database"]["writes"]["tables"]["pending_creates"]["rows"][0]
row["attempts"] = 0
row["claimed_by"] = None
row["last_error"] = "HTTP 400"'
    _compare
    _fails "database / writes / rows / pending_creates / 1 / last_error: <none> -> <an error>" "1 not approved"
    [[ "$output" != *"attempts"* && "$output" != *"claimed_by"* ]]
    _records
    _edit new 'r["database"]["writes"]["tables"]["pending_creates"]["rows"][0]["payload"] = json.dumps({"summary": "other"})'
    _compare
    _fails "database / writes / rows / pending_creates / 1 / payload / summary: queued -> other"
}

@test "rule volatile-column: two different error texts are a difference; the same column in another table is compared whole" {
    _records
    _edit old 'r["database"]["writes"]["tables"]["pending_creates"]["rows"][0]["last_error"] = "HTTP 500"'
    _edit new 'r["database"]["writes"]["tables"]["pending_creates"]["rows"][0]["last_error"] = "HTTP 400"'
    _compare
    _fails "database / writes / rows / pending_creates / 1 / last_error: HTTP 500 -> HTTP 400"
    _records
    _edit old 'r["database"]["writes"]["tables"]["tickets_v2"]["rows"][0]["attempts"] = 1'
    _edit new 'r["database"]["writes"]["tables"]["tickets_v2"]["rows"][0]["attempts"] = 2'
    _compare
    _fails "database / writes / rows / tickets_v2 / UPG-1 / attempts: 1 -> 2"
}

@test "rule spawn-chatter: only the port and the log path of the [spawn] lines are replaced; a warning stays" {
    _records
    _edit new 'r["steps"][3]["answer"]["stderr"] = r["steps"][3]["answer"]["stderr"].replace("warning: kept", "warning: changed")'
    _compare
    # The port and the path differ between the two records and are not in the difference: one changed line is.
    _fails 'answers / cli / cli version / stderr: lines only before ["warning: kept"] -> lines only after ["warning: changed"]'
    "$PY" -c "
import json, sys
entry = json.load(open(sys.argv[1]))[0]
assert 'on port <port> ...' in entry['from'] and '<log file>' in entry['from'] and 'C:' not in entry['from'], entry
" "$W/report/proposed-entries.json"
    # A [spawn] line the candidate adds is a difference: the client warns there when its instance does not stop.
    _records
    _edit new 'r["steps"][3]["answer"]["stderr"] += "[spawn] WARN: ephemeral instance is still shutting down after 10 s\n"'
    _compare
    _fails "answers / cli / cli version / stderr: " "still shutting down after 10 s"
    _records
    _edit new 'r["steps"][3]["answer"]["stdout"] = {"ok": True, "note": "[spawn] in stdout is output"}'
    _compare
    _fails "answers / cli / cli version / stdout / note: <absent> ->"
}

@test "class shape: values are not compared, keys and types are" {
    _records
    _edit new 'r["steps"][1]["answer"]["data"]["frameMs"] = "fast"'
    _compare
    _fails "answers / reads / perf.snapshot#1 / data / frameMs: <number> -> <string>"
    _records
    _edit new 'del r["steps"][1]["answer"]["data"]["threads"]'
    _compare
    _fails "answers / reads / perf.snapshot#1 / data / threads"
}

# ============================================================================= compare: the approved-changes file

_one_difference() {
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "TWO"'
}
ENTRY='{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two", "to": "TWO", "kind": "intended", "why": "summaries are upper-cased now", "ref": "#3466"}'

@test "approved: an entry that names the difference exactly approves it" {
    _one_difference
    _approve "[$ENTRY]"
    _compare
    _passes
    [[ "$output" == *"1 difference(s), 1 approved by 1 entry, 0 not approved"* ]]
    [[ "$output" == *"(intended, #3466): 1 difference(s) -- summaries are upper-cased now"* ]]
}

@test "approved: an entry that matches nothing fails (stale)" {
    _records
    _approve "[$ENTRY]"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #3466) matches no difference: remove it"
}

@test "approved: an entry with another 'to' or another 'from' does not approve" {
    _one_difference
    _approve "[${ENTRY/\"TWO\"/\"Two\"}]"
    _compare
    _fails "NOT APPROVED  answers / reads / app.version#1 / data / items / UPG-2 / summary: two -> TWO" "matches no difference"
    _approve "[${ENTRY/\"two\"/\"2\"}]"
    _compare
    _fails "NOT APPROVED" "matches no difference"
}

@test "approved: an entry for a shorter path does not swallow what is below it" {
    _one_difference
    _approve '[{"where": ["answers", "reads", "app.version#1", "data"], "from": "two", "to": "TWO", "kind": "intended", "why": "everything in this answer", "ref": "#1"}]'
    _compare
    _fails "NOT APPROVED" "matches no difference"
}

@test "approved: '*' stands for a row key only, needs a count, and the count must be exact" {
    _records
    _edit new 'for item in r["steps"][0]["answer"]["data"]["items"]: item["summary"] = item["summary"].upper()
for row in r["database"]["writes"]["tables"]["tickets_v2"]["rows"]: row["backend_key"] = "Jira@site"'
    rows='{"where": ["database", "writes", "rows", "tickets_v2", "*", "backend_key"], "from": "Jira", "to": "Jira@site", "kind": "intended", "why": "rows are filed per site now", "ref": "#2000"'
    one='{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-1", "summary"], "from": "one", "to": "ONE", "kind": "intended", "why": "upper-cased now", "ref": "#1"}'
    two='{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two", "to": "TWO", "kind": "intended", "why": "upper-cased now", "ref": "#1"}'
    _approve "[$rows, \"count\": 2}, $one, $two]"
    _compare
    _passes
    _approve "[$rows, \"count\": 3}, $one, $two]"
    _compare
    _fails "approves 3 difference(s) and matched 2"
    _approve "[$rows}, $one, $two]"
    _compare
    _fails "must have exactly the keys"
    # A segment that is not a row key or a list position: the member name, the table, the step.
    _approve "[${rows/\"backend_key\"]/\"*\"]}, \"count\": 2}, $one, $two]"
    _compare
    _fails "NOT APPROVED  database / writes / rows / tickets_v2 / UPG-1 / backend_key" "matches no difference"
    _approve "[${rows/\"tickets_v2\"/\"*\"}, \"count\": 2}, $one, $two]"
    _compare
    _fails "NOT APPROVED  database" "matches no difference"
}

@test "approved: '*' for a stream or a session is refused before anything is compared" {
    _one_difference
    _approve '[{"where": ["*", "reads", "x"], "from": 1, "to": 2, "kind": "intended", "why": "everything at once", "ref": "#1", "count": 1}]'
    _compare
    _fails "must be a list of text that starts with a stream"
    _approve '[{"where": ["answers", "*", "x"], "from": 1, "to": 2, "kind": "intended", "why": "everything at once", "ref": "#1", "count": 1}]'
    _compare
    _fails "cannot stand for a stream or the segment after it"
}

@test "approved: a malformed file is refused; unknown key, no reason, no reference, equal values, a repeat, a key twice" {
    _one_difference
    _approve "[${ENTRY/\"kind\"/\"note\": \"x\", \"kind\"}]"
    _compare
    _fails "must have exactly the keys"
    _approve "[${ENTRY/summaries are upper-cased now/yes}]"
    _compare
    _fails "must say what changed and why"
    _approve "[${ENTRY/\#3466/later}]"
    _compare
    _fails "must be the pull request or issue"
    _approve "[${ENTRY/\"intended\"/\"fine\"}]"
    _compare
    _fails "must be one of intended, regression"
    _approve "[${ENTRY/\"TWO\"/\"two\"}]"
    _compare
    _fails "are equal, so it names no change"
    _approve "[$ENTRY, $ENTRY]"
    _compare
    _fails "repeats an earlier entry"
    printf '{"baseline": "v0.7.0", "entries": [], "entries": []}' > "$W/approved.json"
    _compare
    _fails "APPROVED-CHANGES FILE"
    printf '{"baseline": "v0.7.0", "entries": [], "allow": "all"}' > "$W/approved.json"
    _compare
    _fails "must be an object with exactly"
    rm "$W/approved.json"
    _compare
    _fails "APPROVED-CHANGES FILE"
}

@test "approved: the file is for another old release" {
    _one_difference
    printf '{"baseline": "v0.6.9", "entries": [%s]}\n' "$ENTRY" > "$W/approved.json"
    _compare
    _fails "the approved-changes file is for a candidate compared with v0.6.9, but the old build is v0.7.0"
}

@test "approved: a regression can be recorded only between two published releases" {
    _one_difference
    _approve "[${ENTRY/\"intended\"/\"regression\"}]"
    _compare
    _fails "approves a regression (#3466): a candidate about to be published cannot ship one"
    _compare --candidate-is-published
    _passes
    [[ "$output" == *"(regression, #3466)"* ]]
}

@test "approved: --draft reports and exits 0 on unapproved differences, and writes an entry to complete for each" {
    _one_difference
    _compare --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"NOT APPROVED  answers / reads / app.version#1"* && "$output" == *"differential-run: DRAFT"* ]]
    [[ "$output" != *"differential-run: OK"* ]]
    "$PY" - "$W/report/proposed-entries.json" <<'PY'
import json, sys
entries = json.load(open(sys.argv[1]))
assert entries == [{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two",
                    "to": "TWO", "kind": "", "why": "", "ref": ""}], entries
PY
    # A build that could not be driven is not a draft of anything.
    _edit new 'r["steps"][0]["answer"] = {"no_answer": "timeout"}'
    _compare --draft
    _fails "COULD NOT BE DRIVEN"
}

@test "approved: a draft prints its proposed entries into the log, and they are read back whole or not at all" {
    # Where the report's files cannot be fetched, the job log is what a reviewer has: it cuts a value at 200
    # characters, and an entry needs the whole one.
    _one_difference
    # Text that does not pack small (several pieces), non-ASCII, and half a surrogate pair, which a build's JSON may hold.
    _edit new 'import random; random.seed(7)
r["steps"][0]["answer"]["data"]["long"] = "".join(random.choice("0123456789abcdef") for _ in range(20000)) + " ünïcode " + chr(0xd83d)'
    _compare --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"differential-run: PROPOSED ENTRIES 2 entr"* && "$output" == *"differential-run: PROPOSED END"* ]] || { echo "$output"; false; }
    # As a job log has it: a time before each line, Windows line ends, other text around.
    printf '%s\n' "$output" | sed 's/^/2026-12-30T05:40:11.1234567Z /; s/$/\r/' > "$W/job.log"
    run "$PY" "$RUN" proposed --log "$W/job.log" --out "$W/read-back.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"2 proposed entr"* ]] || { echo "$output"; false; }
    "$PY" - "$W/report/proposed-entries.json" "$W/read-back.json" <<'PY'
import json, sys
written, read = (json.load(open(path, encoding="utf-8")) for path in sys.argv[1:3])
assert written == read and len(read) == 2, read
assert any(len(entry["to"]) > 20000 and entry["to"].endswith(" ünïcode " + chr(0xd83d)) for entry in read), read
PY
    # Each way a block can be damaged fails for its own reason and writes nothing.
    "$PY" - "$RUN" "$W/job.log" "$W" <<'PY'
import os, re, subprocess, sys
run, log, work = sys.argv[1:4]
lines = open(log, encoding="utf-8", newline="").read().split("\n")
head = next(i for i, line in enumerate(lines) if "PROPOSED ENTRIES" in line)
pieces = [i for i, line in enumerate(lines) if re.search(r"  PE \d+/\d+ ", line)]
end = next(i for i, line in enumerate(lines) if "PROPOSED END" in line)
assert len(pieces) >= 3, len(pieces)  # the random text below does not pack into one piece

def changed(index, old, new):
    out = list(lines)
    assert re.search(old, out[index]), (old, out[index])
    out[index] = re.sub(old, new, out[index], count=1)
    return out

def swapped():
    out = list(lines)
    out[pieces[0]], out[pieces[1]] = out[pieces[1]], out[pieces[0]]
    return out

digit = re.search(r"sha256 ([0-9a-f])", lines[head]).group(1)
letter = re.search(r"  PE 2/\d+ (.)", lines[pieces[1]]).group(1)
cases = {
    "a lost piece": ([l for i, l in enumerate(lines) if i != pieces[1]], "stands where piece 2/"),
    "two pieces in the wrong order": (swapped(), "stands where piece 1/"),
    "a changed character": (changed(pieces[1], r"(  PE 2/\d+ ).", r"\g<1>" + ("B" if letter != "B" else "C")), ("checksum", "unpack")),
    "another checksum": (changed(head, r"sha256 .", "sha256 " + ("0" if digit != "0" else "1")), "checksum"),
    "another number of entries": (changed(head, r"ENTRIES \d+", "ENTRIES 7"), "states 7 entries"),
    "no end line": ([l for i, l in enumerate(lines) if i != end], "cut off"),
    "no block": (lines[:head] + lines[end + 1:], "holds no block"),
    "two blocks": (lines[:end + 1] + lines[head:], "more than one block"),
}
for name, (text, wanted) in cases.items():
    broken, out = os.path.join(work, "broken.log"), os.path.join(work, "none.json")
    open(broken, "w", encoding="utf-8", newline="").write("\n".join(text))
    done = subprocess.run([sys.executable, run, "proposed", "--log", broken, "--out", out], capture_output=True, text=True, timeout=60)
    said = done.stdout + done.stderr
    assert done.returncode == 1 and "Traceback" not in said, (name, done.returncode, said)
    assert any(part in said for part in ([wanted] if isinstance(wanted, str) else wanted)), (name, said)
    assert not os.path.exists(out), name
# A place that cannot be written is said in one line.
done = subprocess.run([sys.executable, run, "proposed", "--log", log, "--out", os.path.join(work, "no-such-dir", "o.json")],
                      capture_output=True, text=True, timeout=60)
assert done.returncode == 1 and "cannot write" in done.stderr and "Traceback" not in done.stderr, done.stderr
PY
    # A run that is not a draft, and a draft with nothing to propose, print no block.
    _compare
    [[ "$output" != *"PROPOSED"* ]] || { echo "$output"; false; }
    _records
    _compare --draft
    [[ "$output" != *"PROPOSED"* ]] || { echo "$output"; false; }
}

@test "approved: proposed entries too large for a log are not printed, and the log says so" {
    "$PY" - "$RUN" <<'PY'
import importlib.util, io, contextlib, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(sys.argv[1]), "lib"))
spec = importlib.util.spec_from_file_location("differential_run", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
entries = [{"where": ["answers", "reads", "x"], "from": os.urandom(4000).hex(), "to": "", "kind": "", "why": "", "ref": ""}]
out = io.StringIO()
with contextlib.redirect_stdout(out):
    run.print_proposed(entries, limit=1000)
text = out.getvalue()
assert "not printed" in text and " PE " not in text and "PROPOSED END" not in text, text
out = io.StringIO()
with contextlib.redirect_stdout(out):
    run.print_proposed(entries)
lines = out.getvalue().splitlines()
assert all(len(line) <= run.PROPOSED_LINE + 40 for line in lines) and len(lines) > 3, [len(line) for line in lines]
assert run.read_proposed(lines) == entries
PY
}

# _annotate <proposed entries as JSON list> <rules as JSON list> [more arguments ...] : the listing, or the list for --read
_annotate() {
    printf '%s\n' "$1" > "$W/proposed.json"
    printf '{"baseline": "v0.7.0", "rules": %s}\n' "$2" > "$W/rules.json"
    shift 2
    rm -f "$W/annotated.json"
    run "$PY" "$RUN" annotate --entries "$W/proposed.json" --rules "$W/rules.json" --out "$W/annotated.json" "$@"
    [[ "$output" != *"Traceback"* ]] || { echo "$output"; false; }
}
# _annotate_read <the same> : asks for the listing, then names its checksum, as somebody who has read it
_annotate_read() {
    _annotate "$@"
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    [[ "$output" =~ NOTHING\ WRITTEN.*--read\ ([0-9a-f]{16}) ]] || { echo "$output"; false; }
    LISTING="$output"
    _annotate "$@" --read "${BASH_REMATCH[1]}"
}
_entries() { grep -c '"where"' "$W/annotated.json" || true; }
SUMMARY='{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two", "to": "TWO", "kind": "", "why": "", "ref": ""}'
SUMMARY_RULE='{"name": "upper", "kind": "intended", "ref": "#3466", "why": "summaries are upper-cased now", "match": "/ summary: two"}'
WIDE_RULE='{"name": "wide", "kind": "intended", "ref": "#2", "why": "a rule for something else", "match": "."}'
SOMETIMES_ENTRY='{"where": ["answers", "reads", "a#1", "b"], "from": "x", "to": "y", "kind": "old-build-defect", "why": "the old build lists fewer fields", "ref": "#3482", "sometimes": "depends on which answer comes last"}'

@test "rules: a rule completes the entries it matches, and the gate accepts the result" {
    _one_difference
    _compare --draft
    _annotate_read "$(cat "$W/report/proposed-entries.json")" "[$SUMMARY_RULE]"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$LISTING" == *"upper (intended, #3466), 1 new: summaries are upper-cased now"*"UPG-2 / summary: two -> TWO"* ]] || { echo "$LISTING"; false; }
    cp "$W/annotated.json" "$W/approved.json"
    _compare
    _passes
}

@test "rules: a log is read directly" {
    _one_difference
    _compare --draft
    printf '%s\n' "$output" > "$W/job.log"
    printf '{"baseline": "v0.7.0", "rules": [%s]}\n' "$SUMMARY_RULE" > "$W/rules.json"
    run "$PY" "$RUN" annotate --log "$W/job.log" --rules "$W/rules.json" --out "$W/annotated.json"
    [ "$status" -eq 1 ] && [[ "$output" == *"1 proposed: 1 new with a rule"* ]] || { echo "$output"; false; }
}

@test "rules: nothing new is written until the listing that shows it was read" {
    _annotate "[$SUMMARY]" "[$SUMMARY_RULE]" --read 0123456789abcdef
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    [[ "$output" =~ --read\ ([0-9a-f]{16}) ]]
    sum="${BASH_REMATCH[1]}"
    # Another value, another reason, one line more: the checksum no longer fits.
    _annotate "[${SUMMARY/TWO/TOO}]" "[$SUMMARY_RULE]" --read "$sum"
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    _annotate "[$SUMMARY]" "[${SUMMARY_RULE/upper-cased/spelled}]" --read "$sum"
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    _annotate "[$SUMMARY, ${SUMMARY/UPG-2/UPG-3}]" "[$SUMMARY_RULE]" --read "$sum"
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    # So does the previous list: the listing is another one.
    _approve "[${ENTRY/\"TWO\"/\"Two\"}]"
    _annotate "[$SUMMARY]" "[$SUMMARY_RULE]" --read "$sum" --previous "$W/approved.json"
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
    # A difference behind the cut of the printed line counts too.
    long="$(printf 'x%.0s' $(seq 300))"
    _annotate "[${SUMMARY/TWO/${long}1}]" "[$SUMMARY_RULE]"
    [[ "$output" =~ --read\ ([0-9a-f]{16}) ]]
    _annotate "[${SUMMARY/TWO/${long}2}]" "[$SUMMARY_RULE]" --read "${BASH_REMATCH[1]}"
    [[ "$output" == *"from character 0: \"two\" -> \"xxx"*" more character(s)"* ]] || { echo "$output"; false; }
    [ "$status" -eq 1 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
}

@test "rules: what no rule matches, and what a hold rule matches, gets no entry and fails" {
    other='{"where": ["answers", "reads", "x#1", "data"], "from": 1, "to": 2, "kind": "", "why": "", "ref": ""}'
    _annotate_read "[$SUMMARY, $other]" "[$SUMMARY_RULE]"
    [ "$status" -eq 1 ] && [ "$(_entries)" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"NO RULE  answers / reads / x#1 / data: 1 -> 2"* ]] || { echo "$output"; false; }
    # The first rule that matches decides, so a hold rule before a wider one keeps its entries out.
    hold='{"name": "asked", "kind": "hold", "ref": "#1", "why": "the owner has not answered yet", "match": "x#1|sends_data"}'
    _annotate_read "[$SUMMARY, $other]" "[$hold, $WIDE_RULE]"
    [ "$status" -eq 1 ] && [ "$(_entries)" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"HELD (asked, #1: the owner has not answered yet)  answers / reads / x#1"* ]] || { echo "$output"; false; }
    # It also sees what the printed line cuts off.
    long="$(printf 'x%.0s' $(seq 300))"
    _annotate '[{"where": ["answers", "reads", "y#1", "data"], "from": "<absent>", "to": {"aaa": "'"$long"'", "sends_data": true}, "kind": "", "why": "", "ref": ""}]' "[$hold, $WIDE_RULE]"
    [ "$status" -eq 1 ] && [[ "$output" == *"HELD (asked"* ]] && [ "$(_entries)" -eq 0 ] || { echo "$output"; false; }
}

@test "rules: the listing marks what is gone, a setting that is on, and a place approved with another value" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import differential_rules as rules
config = ["files", "setup", "json", "smatchet_config.json"]
cases = [
    (config + ["x"], "<absent>", True, "SETTING"), (config + ["x"], "a", "b", "SETTING"), (config + ["x"], False, True, "SETTING"),
    (config + ["x"], "<absent>", False, ""), (config + ["x"], True, False, "GONE"), (config + ["x"], False, 0, ""),
    (["files", "setup", "json", "views.json", "x"], "<absent>", True, ""), (["answers", "s", "smatchet_config.json"], 1, 2, ""),
    (["database", "x", "summary"], "Title", "", "GONE"), (["requests", "s", "writes", "3"], "x", "<absent>", "GONE"),
    (["database", "x", "summary"], "<absent>", "", ""),
]
rule = rules.Rule("r", "intended", "#1", "a reason long enough", __import__("re").compile("."), None)
for where, before, after, mark in cases:
    (_, entry, got, _), = rules.annotate([{"where": where, "from": before, "to": after}], [rule]).new
    assert got == mark, (where, before, after, got)
approved = dict(where=config + ["x"], **{"from": "a", "to": "b"}, kind="intended", ref="#1", why="a reason long enough")
result = rules.annotate([{"where": config + ["x"], "from": "a", "to": "c"}], [rule], [approved])
assert [new[2] for new in result.new] == ["CHANGED SETTING"] and result.gone == [approved] and not result.kept, result
result = rules.annotate([{"where": config + ["x"], "from": "a", "to": "<absent>"}], [rule], [approved])
assert [new[2] for new in result.new] == ["CHANGED GONE"], result
# The same difference in one session more is another entry.
result = rules.annotate([{"where": config + ["x"], "from": "a", "to": "b", "also_in": ["queue"]}], [rule], [approved])
assert [new[2] for new in result.new] == ["CHANGED SETTING"], result
# A picture that differs in another place by the same number of pixels is another entry.
picture = {"where": ["images", "one", "pixels"], "region": [1, 2, 3, 4], "pixels": 10}
result = rules.annotate([dict(picture, region=[5, 6, 7, 8])], [rule], [dict(picture, kind="intended", ref="#1", why="a reason long enough")])
assert [new[2] for new in result.new] == ["CHANGED"], result
# What the line does not show is shown below it: a difference behind the cut, and a changed order of lines.
parting = lambda before, after: rules.parting({"where": ["answers", "x"], "from": before, "to": after})
assert parting("a", "b") == ""
assert '1"' in parting("x" * 300 + "1", "x" * 300 + "2") and '2"' in parting("x" * 300 + "1", "x" * 300 + "2")
got = parting("x" * 100 + "1" * 200, "x" * 100 + "2" * 300)
assert "and 80 more" in got and "and 180 more" in got, got
assert parting("true", True) == "another type: str -> bool" and parting("x" * 300, "<absent>") == ""
# Each part of the listing is in the checksum: a mark, a dropped entry, an open line.
entry = {"where": ["answers", "s", "x"], "from": "a", "to": "b"}
say = dict(kind="old-build-defect", ref="#1", why="a reason long enough", sometimes="seen now and then")
plain = rules.annotate([entry], [rule])
marked = rules.annotate([entry], [rule], [dict(entry, to="c", **say)])
assert [new[2] for new in marked.new] == ["CHANGED"] and not marked.gone and marked.checksum != plain.checksum, marked
hold = rules.Rule("h", "hold", "#1", "a reason long enough", __import__("re").compile("/ held"), None)
held = {"where": ["answers", "s", "held"], "from": "a", "to": "b"}
opened = rules.annotate([entry, held], [hold, rule])
dropped = rules.annotate([entry, held], [hold, rule], [dict(held, **say)])
assert opened.checksum != plain.checksum and dropped.gone and not opened.gone and dropped.checksum != opened.checksum
assert parting("one\ntwo", "two\none") == 'from character 0: "one\\ntwo" -> "two\\none"', parting("one\ntwo", "two\none")
PY
}

@test "rules: the previous list stays, except for an entry whose place this run shows differently" {
    steady="${ENTRY/UPG-2/UPG-9}"
    stale="${ENTRY/\"to\": \"TWO\"/\"to\": \"Two\"}"
    _approve "[$SOMETIMES_ENTRY, $steady, $stale]"
    _annotate_read "[$SUMMARY]" "[$SUMMARY_RULE]" --previous "$W/approved.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$LISTING" == *"CHANGED  answers"* && "$output" == *"2 kept from the previous list"* && "$output" == *"DROPPED from the previous list"*"two -> Two"* ]] || { echo "$output"; false; }
    "$PY" - "$W/annotated.json" <<'PY'
import json, sys
got = sorted((entry["where"][-2], entry["to"]) for entry in json.load(open(sys.argv[1]))["entries"])
assert got == [("UPG-2", "TWO"), ("UPG-9", "TWO"), ("a#1", "y")], got
PY
    # What the list approves already is not new: it keeps its words, and nothing is to be read.
    _approve "[${ENTRY/upper-cased/written large}]"
    _annotate "[$SUMMARY]" "[$SUMMARY_RULE]" --previous "$W/approved.json"
    [ "$status" -eq 0 ] && [ "$(_entries)" -eq 1 ] && grep -q "written large" "$W/annotated.json" || { echo "$output"; false; }
    [[ "$output" != *"DROPPED"* ]] || { echo "$output"; false; }
    # Also when no rule knows it any more.
    _annotate "[$SUMMARY]" "[]" --previous "$W/approved.json"
    [ "$status" -eq 0 ] && [ "$(_entries)" -eq 1 ] || { echo "$output"; false; }
    # A list for another release is not mixed in.
    sed -i 's/v0.7.0/v0.6.9/' "$W/approved.json"
    _annotate "[$SUMMARY]" "[$SUMMARY_RULE]" --previous "$W/approved.json"
    [ "$status" -eq 2 ] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
}

@test "rules: a hold rule takes an entry out of the previous list, and a sometimes entry stays beside another value" {
    again='{"where": ["answers", "reads", "a#1", "b"], "from": "x", "to": "y", "kind": "", "why": "", "ref": ""}'
    hold='{"name": "asked", "kind": "hold", "ref": "#1", "why": "the owner has not answered yet", "match": "a#1"}'
    _approve "[$SOMETIMES_ENTRY]"
    _annotate "[$again]" "[$hold]" --previous "$W/approved.json"
    [ "$status" -eq 1 ] && [ "$(_entries)" -eq 0 ] && [[ "$output" == *"HELD (asked"* ]] || { echo "$output"; false; }
    _approve "[${ENTRY/UPG-2/a#1}]"
    _annotate "[${SUMMARY/UPG-2/a#1}]" "[$hold]" --previous "$W/approved.json"
    [ "$status" -eq 1 ] && [ "$(_entries)" -eq 0 ] || { echo "$output"; false; }
    _approve "[$SOMETIMES_ENTRY]"
    _annotate_read "[${again/\"y\"/\"z\"}]" "[$WIDE_RULE]" --previous "$W/approved.json"
    [ "$status" -eq 0 ] && [ "$(_entries)" -eq 2 ] || { echo "$output"; false; }
}

@test "rules: a rule for the old build's defect carries its sometimes text" {
    defect='{"name": "race", "kind": "old-build-defect", "ref": "#3482", "why": "the old build lists fewer fields", "sometimes": "depends on which answer comes last", "match": "UPG-2"}'
    _annotate_read "[$SUMMARY]" "[$defect]"
    [ "$status" -eq 0 ] && grep -q '"sometimes": "depends on which answer comes last"' "$W/annotated.json" || { echo "$output"; false; }
}

@test "rules: a picture is matched and listed with the size of its difference" {
    image='{"where": ["images", "one", "pixels"], "region": [1, 2, 3, 4], "pixels": 10, "kind": "", "why": "", "ref": ""}'
    rule='{"name": "edge", "kind": "intended", "ref": "#2", "why": "ten pixels at an edge", "match": "^images / one / pixels: 10 pixel"}'
    _annotate_read "[$image]" "[$rule]"
    [ "$status" -eq 0 ] && [[ "$LISTING" == *"images / one / pixels: 10 pixel(s) differ, inside [1, 2, 3, 4]"* ]] || { echo "$output"; false; }
    cp "$W/annotated.json" "$W/approved.json"
    _annotate "[${image/: 10/: 90000}]" "[$rule]" --previous "$W/approved.json"
    [ "$status" -eq 1 ] && [[ "$output" == *"NO RULE  images / one / pixels: 90000 pixel(s)"* ]] || { echo "$output"; false; }
    _annotate "[${image/: 10/: 90000}]" "[$WIDE_RULE]" --previous "$W/approved.json"
    [ "$status" -eq 1 ] && [[ "$output" == *"CHANGED  images / one"* ]] && [ ! -e "$W/annotated.json" ] || { echo "$output"; false; }
}

@test "rules: half a surrogate pair in a value does not stop the list" {
    _annotate_read "[$(sed 's/TWO/TWO\\ud83d/' <<< "$SUMMARY")]" "[$SUMMARY_RULE]"
    [ "$status" -eq 0 ] && grep -qF '"TWO\ud83d"' "$W/annotated.json" || { echo "$output"; false; }
}

@test "rules: a broken rules file or a broken list of entries stops before anything is written" {
    "$PY" - "$RUN" "$W" "$SUMMARY" "$SUMMARY_RULE" <<'PY'
import json, os, subprocess, sys
run, work, entry, rule = sys.argv[1], sys.argv[2], json.loads(sys.argv[3]), json.loads(sys.argv[4])
entries, rules, out = (os.path.join(work, name) for name in ("e.json", "r.json", "o.json"))
good = {"baseline": "v0.7.0", "rules": [rule]}

def without(key): return {k: v for k, v in rule.items() if k != key}

cases = {
    "unknown key": (dict(good, rules=[dict(rule, note="x")]), [entry], "exactly"),
    "no why": (dict(good, rules=[without("why")]), [entry], "exactly"),
    "short why": (dict(good, rules=[dict(rule, why="x")]), [entry], "`why`"),
    "bad ref": (dict(good, rules=[dict(rule, ref="3466")]), [entry], "`ref`"),
    "bad kind": (dict(good, rules=[dict(rule, kind="fine")]), [entry], "`kind`"),
    "bad pattern": (dict(good, rules=[dict(rule, match="(")]), [entry], "`match`"),
    "empty pattern": (dict(good, rules=[dict(rule, match="")]), [entry], "`match`"),
    "same name twice": (dict(good, rules=[rule, rule]), [entry], "repeats"),
    "defect without sometimes": (dict(good, rules=[dict(rule, kind="old-build-defect")]), [entry], "`sometimes`"),
    "intended with sometimes": (dict(good, rules=[dict(rule, sometimes="now and then it does")]), [entry], "`sometimes`"),
    "no rules": ({"baseline": "v0.7.0"}, [entry], "exactly"),
    "bad baseline": (dict(good, baseline="0.7.0"), [entry], "baseline"),
    "entries are no list": (good, {"entries": [entry]}, "list"),
    "an entry without a place": (good, [{"from": 1, "to": 2}], "where"),
    "a place with a number": (good, [dict(entry, where=["answers", 1, "a"])], "where"),
    "also_in is a number": (good, [dict(entry, also_in=5)], "draft run"),
    "the same entry twice": (good, [entry, entry], "repeats"),
    "a defect rule outside the answers": (dict(good, rules=[dict(rule, match=".", kind="old-build-defect", sometimes="now and then it does")]),
                                          [dict(entry, where=["files", "a"])], "answers only"),
    "a picture with an unknown key": (good, [{"where": ["images", "a", "pixels"], "region": [0, 0, 1, 1], "pixels": 1, "other_draws": []}], "draft run"),
    "a region on an answer": (good, [dict(entry, region=[0, 0, 1, 1])], "draft run"),
    "an entry without a value": (good, [{"where": entry["where"], "from": 1}], "draft run"),
}
for name, (rule_file, entry_file, wanted) in cases.items():
    json.dump(rule_file, open(rules, "w")); json.dump(entry_file, open(entries, "w"))
    done = subprocess.run([sys.executable, run, "annotate", "--entries", entries, "--rules", rules, "--out", out],
                          capture_output=True, text=True, timeout=60)
    said = done.stdout + done.stderr
    assert done.returncode == 2 and wanted in said and "Traceback" not in said, (name, done.returncode, said)
    assert not os.path.exists(out) and not os.path.exists(out + ".tmp"), name
# Nested too deep, in the file and in one value.
for name, text in (("the whole file", "[" * 200000), ("one value", json.dumps([dict(entry, to="@")]).replace('"@"', "[" * 5000 + "]" * 5000))):
    json.dump(good, open(rules, "w")); open(entries, "w").write(text)
    done = subprocess.run([sys.executable, run, "annotate", "--entries", entries, "--rules", rules, "--out", out],
                          capture_output=True, text=True, timeout=60)
    assert done.returncode == 2 and "Traceback" not in done.stderr and not os.path.exists(out), (name, done.returncode, done.stderr[-300:])
PY
}

@test "rules: the repository's rules are valid and are for the baseline of the approved file" {
    "$PY" - "$REPO_ROOT/scripts/publish" <<'PY'
import os, sys
sys.path.insert(0, os.path.join(sys.argv[1], "lib"))
import differential, differential_rules
baseline, rules = differential_rules.load_rules(os.path.join(sys.argv[1], "differential-rules.json"))
assert baseline == differential.load_approved(os.path.join(sys.argv[1], "differential-approved.json"))[0], baseline
PY
}

@test "approved: a sometimes entry may match nothing, is printed either way, and approves nothing else" {
    _one_difference
    local entry='{"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two", "to": "TWO", "kind": "old-build-defect", "why": "the old build loses the capital letters in some runs", "ref": "#77", "sometimes": "two fetches race in the old build"}'
    _approve "[$entry]"
    export GITHUB_STEP_SUMMARY="$W/summary.md"
    _compare
    _passes
    [[ "$output" == *"SOMETIMES  answers / reads / app.version#1 / data / items / UPG-2 / summary (old-build-defect, #77): matched -- two fetches race"* ]] || { echo "$output"; false; }
    grep -q "1 entry that may match nothing" "$W/summary.md"
    grep -q '\*\*matched\*\*' "$W/summary.md"
    # The run in which the old build behaves: the entry matches nothing, and that is not a stale entry.
    _records
    _edit old 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "TWO"'
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "TWO"'
    _approve "[$entry]"
    _compare
    _passes
    [[ "$output" == *"(old-build-defect, #77): matched nothing (the candidate holds the entry's new value) -- two fetches race"* ]] || { echo "$output"; false; }
    grep -q '\*\*matched nothing\*\*' "$W/summary.md"
    # The run in which BOTH builds have the defect shows no difference either, and must not pass as that one.
    _records
    _approve "[$entry]"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference, and the candidate answers two there and the entry says TWO: both builds have the defect, or the entry is stale"
    # Nor an entry for a place the candidate does not answer at all: a missing parent, a missing step, and
    # not even with a `to` that says "gone", which a missing place would otherwise satisfy.
    _approve "[${entry/\"UPG-2\", \"summary\"/\"UPG-9\", \"summary\"}]"
    _compare
    _fails "matches no difference, and it names no place in the candidate's answers"
    local gone="${entry/\"to\": \"TWO\"/\"to\": \"<absent>\"}"
    _approve "[${gone/app.version#1/app.version#9}]"
    _compare
    _fails "it names no place in the candidate's answers"
    _approve "[${gone/\"UPG-2\", \"summary\"/\"UPG-9\", \"summary\"}]"
    _compare
    _fails "it names no place in the candidate's answers"
    _approve "[$gone]"
    _compare
    _fails "the candidate answers two there and the entry says <absent>"
    # The reverse entry is what lets a published candidate show the defect: not without it, not at another
    # place, not with other values, not as another kind.
    local back="${entry/\"from\": \"two\", \"to\": \"TWO\", \"kind\": \"old-build-defect\"/\"from\": \"TWO\", \"to\": \"two\", \"kind\": \"regression\"}"
    _approve "[$entry]"
    _compare --candidate-is-published
    _fails "both builds have the defect, or the entry is stale"
    _approve "[$entry, ${back/\"UPG-2\", \"summary\"/\"UPG-1\", \"summary\"}]"
    _compare --candidate-is-published
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference, and the candidate answers two"
    _approve "[$entry, ${back/\"from\": \"TWO\"/\"from\": \"Two\"}]"
    _compare --candidate-is-published
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference, and the candidate answers two"
    _approve "[$entry, ${back/\"to\": \"two\"/\"to\": \"tw\"}]"
    _compare --candidate-is-published
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference, and the candidate answers two"
    # Between two published releases the candidate may have the same defect: with the reverse entry recorded as
    # a regression, the run in which both builds show it passes and says so.
    local reverse="${entry/\"from\": \"two\", \"to\": \"TWO\", \"kind\": \"old-build-defect\"/\"from\": \"TWO\", \"to\": \"two\", \"kind\": \"regression\"}"
    _approve "[$entry, $reverse]"
    _compare --candidate-is-published
    _passes
    [[ "$output" == *"matched nothing (the candidate shows the defect the reverse entry records)"* ]] || { echo "$output"; false; }
    # The reverse entry does not excuse a third value, and a release run takes neither.
    _edit old 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "Two"'
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "Two"'
    _compare --candidate-is-published
    _fails "the candidate answers Two there and the entry says TWO"
    _records
    _compare
    _fails "approves a regression (#77)" "both builds have the defect, or the entry is stale"
    # It is checked against the candidate's answer, so it is accepted in the answers only.
    _approve '[{"where": ["database", "reads", "tickets", "UPG-2", "summary"], "from": "two", "to": "TWO", "kind": "old-build-defect", "why": "the old build loses the capital letters in some runs", "ref": "#77", "sometimes": "two fetches race in the old build"}]'
    _compare
    _fails "is accepted in the answers only"
    # It lifts the stale check only: another value at the same place is not approved by it.
    _one_difference
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "Two"'
    _approve "[$entry]"
    _compare
    _fails "NOT APPROVED  answers / reads / app.version#1 / data / items / UPG-2 / summary: two -> Two"
}

@test "approved: an intended change at a place where the old build answers in two ways passes in both kinds of run" {
    local where='"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"]'
    local entries="[{$where, \"from\": \"two\", \"to\": \"THREE\", \"kind\": \"intended\", \"why\": \"the summary is renamed on purpose\", \"ref\": \"#77\"},
      {$where, \"from\": \"tw\", \"to\": \"THREE\", \"kind\": \"old-build-defect\", \"why\": \"the old build cuts the summary in some runs\", \"ref\": \"#78\", \"sometimes\": \"a race in the old build\"}]"
    # The run in which the old build behaves: the intended entry matches, the other is printed.
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "THREE"'
    _approve "$entries"
    _compare
    _passes
    # The run in which it does not: the same change shows from the other value, and the intended entry is not stale.
    _edit old 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "tw"'
    _compare
    _passes
    # Not when the other entry is an ordinary one, and not when the sometimes entry did not match either.
    local plain="${entries/, \"sometimes\": \"a race in the old build\"/}"
    _approve "${plain/old-build-defect/intended}"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference"
    _approve "${entries/\"from\": \"tw\"/\"from\": \"t\"}"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference" "NOT APPROVED"
    # Not for another place.
    _approve "${entries/\"UPG-2\", \"summary\"], \"from\": \"two\"/\"UPG-1\", \"summary\"], \"from\": \"two\"}"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-1 / summary, #77) matches no difference"
    # An intended change inside an element the old build sometimes loses whole.
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "THREE"'
    _edit old 'del r["steps"][0]["answer"]["data"]["items"][1]'
    "$PY" - "$W/new" "$W/approved.json" <<'PY'
import json, os, sys
item = json.load(open(os.path.join(sys.argv[1], "record.json")))["steps"][0]["answer"]["data"]["items"][1]
where = ["answers", "reads", "app.version#1", "data", "items", "UPG-2"]
json.dump({"baseline": "v0.7.0", "entries": [
    {"where": where + ["summary"], "from": "two", "to": "THREE", "kind": "intended", "why": "the summary is renamed on purpose", "ref": "#77"},
    {"where": where, "from": "<absent>", "to": item, "kind": "old-build-defect", "why": "the old build loses the ticket in some runs",
     "ref": "#78", "sometimes": "a race in the old build"}]}, open(sys.argv[2], "w"))
PY
    _compare
    _passes
    # The value inside the element is compared: an entry for another new value is stale, and so is one for a
    # member the element does not have; one that says the member is gone is not.
    "$PY" - "$W/approved.json" <<'PY'
import copy, json, sys
document = json.load(open(sys.argv[1]))
first = document["entries"][0]
for name, change in (("four", {"to": "FOUR"}), ("other", {"where": first["where"][:-1] + ["colour"]}),
                     ("gone", {"where": first["where"][:-1] + ["colour"], "from": "red", "to": "<absent>"})):
    variant = copy.deepcopy(document)
    variant["entries"][0].update(change)
    json.dump(variant, open(sys.argv[1] + "." + name, "w"))
PY
    cp "$W/approved.json.four" "$W/approved.json"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference"
    cp "$W/approved.json.other" "$W/approved.json"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / colour, #77) matches no difference"
    cp "$W/approved.json.gone" "$W/approved.json"
    _compare
    _passes
    # Only at the entry's own place: a member gone higher up is another change. A list inside the element is not
    # followed, and a `*` entry is checked by its count in every run.
    "$PY" - "$W/approved.json" <<'PY'
import copy, json, sys
document = json.load(open(sys.argv[1]))
first = document["entries"][0]
base = first["where"][:-1]
for name, change in (("higher", {"where": base + ["colour", "shade"], "from": "red", "to": "<absent>"}),
                     ("list", {"where": base + ["labels", "0"], "from": "a", "to": "b"}),
                     ("star", {"where": base + ["*"], "from": "red", "to": "<absent>", "count": 1})):
    variant = copy.deepcopy(document)
    variant["entries"][0].update(change)
    variant["entries"][1]["to"]["labels"] = ["b", "b"]
    json.dump(variant, open(sys.argv[1] + "." + name, "w"))
PY
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["labels"] = ["b", "b"]'
    cp "$W/approved.json.higher" "$W/approved.json"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / colour / shade, #77) matches no difference"
    cp "$W/approved.json.list" "$W/approved.json"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / labels / 0, #77) matches no difference"
    cp "$W/approved.json.star" "$W/approved.json"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / *, #77) matches no difference"
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "THREE"'
    _edit old 'r["steps"][0]["answer"]["data"]["items"][1]["summary"] = "tw"'
    # It stands in only for the same place and the same new value.
    _approve "${entries/\"to\": \"THREE\", \"kind\": \"intended\"/\"to\": \"FOUR\", \"kind\": \"intended\"}"
    _compare
    _fails "entry 1 (answers / reads / app.version#1 / data / items / UPG-2 / summary, #77) matches no difference"
}

@test "approved: sometimes is refused on an intended change, needs a reason, and old-build-defect needs it" {
    _one_difference
    local base='"where": ["answers", "reads", "app.version#1", "data", "items", "UPG-2", "summary"], "from": "two", "to": "TWO", "why": "the summary is now in capital letters", "ref": "#77"'
    _approve "[{$base, \"kind\": \"intended\", \"sometimes\": \"it shows in some runs only\"}]"
    _compare
    _fails "never for an intended change"
    _approve "[{$base, \"kind\": \"old-build-defect\", \"sometimes\": \"race\"}]"
    _compare
    _fails "must say why the difference shows in some runs only"
    _approve "[{$base, \"kind\": \"old-build-defect\"}]"
    _compare
    _fails "kind old-build-defect needs \`sometimes\`"
    _approve "[{\"where\": [\"answers\", \"reads\", \"app.version#1\", \"data\", \"items\", \"*\", \"summary\"], \"from\": \"two\", \"to\": \"TWO\", \"count\": 1, \"why\": \"the summary is now in capital letters\", \"ref\": \"#77\", \"kind\": \"old-build-defect\", \"sometimes\": \"it shows in some runs only\"}]"
    _compare
    _fails "names one difference; \`*\` is not accepted with it"
    # A regression entry with it is still a regression: not in a run that decides a release.
    _approve "[{$base, \"kind\": \"regression\", \"sometimes\": \"it shows in some runs only\"}]"
    _compare
    _fails "approves a regression"
    _compare --candidate-is-published
    _passes
}

@test "the run's settings switch the ticket-change monitor off, and the installer lane checks out the whole history" {
    grep -q '"ticket_change_monitor_enabled": False' "$RUN"
    run "$PY" - "$REPO_ROOT/.github/workflows/build-and-test.yml" <<'PY'
import sys, yaml
job = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["windows-x64-installer"]
checkout = [step for step in job["steps"] if str(step.get("uses", "")).startswith("actions/checkout@")]
assert len(checkout) == 1 and checkout[0]["with"]["fetch-depth"] == 0, checkout
# The draft runs whenever the installer was built, also after a red step between the two; nothing may
# mask its own result, and the steps between keep their default (they fail the job).
names = [step.get("name", "") for step in job["steps"]]
build = [index for index, step in enumerate(job["steps"]) if step.get("id") == "build_installer"]
draft = [index for index, name in enumerate(names) if name.startswith("Differential run against the newest published release")]
assert len(build) == 1 and len(draft) == 1 and build[0] < draft[0], (build, draft)
assert names[build[0]].startswith("Build x64 installer"), names[build[0]]
step = job["steps"][draft[0]]
assert step["if"] == "${{ !cancelled() && steps.build_installer.outcome == 'success' }}", step.get("if")
assert "continue-on-error" not in step and "--draft" in step["run"] and "--repeat-candidate" in step["run"]
assert step["timeout-minutes"] == 45, step.get("timeout-minutes")
assert not any("continue-on-error" in other or "if" in other for other in job["steps"][build[0]:draft[0]])
assert "continue-on-error" not in job
assert not any("||" in str(other.get("run", "")) for other in job["steps"][build[0]:draft[0] + 1])
# The steps after it still wait for a green job; only the upload of the reports runs always.
after = job["steps"][draft[0] + 1:]
assert [other.get("if") for other in after if "if" in other] == ["always()"] and str(after[-1].get("uses", "")).startswith("actions/upload-artifact@"), after
PY
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

# ============================================================================= compare: images

# _dot <old|new> <capture 1|2> <x,y,r,g,b> ...
_dot() {
    local side="$1" number="$2"
    shift 2
    "$PY" "$RECORDS" png "$W/$side/images/dock-$number.png" 80 60 "$@"
}

@test "images: a pixel that flickers in the OLD build is left out; a change beside it is found" {
    _records
    _dot old 2 10,10,255,0,0
    _dot new 1 10,10,0,255,0
    _dot new 2 10,10,0,255,0
    _compare
    _passes
    _dot new 1 10,10,0,255,0 30,20,255,255,255 31,20,255,255,255
    _dot new 2 10,10,0,255,0 30,20,255,255,255 31,20,255,255,255
    _compare
    _fails "images / dock / pixels: 2 pixel(s) differ, inside [30, 20, 31, 20]"
    [ -s "$W/report/image-differences/dock-difference.png" ]
}

@test "images: an unapproved difference says where its pixels are, and which of them no entry expects" {
    _records
    # Two places: a pair at the top left, one pixel far below it.
    _dot new 1 10,8,255,255,255 11,8,255,255,255 12,50,255,255,255
    _dot new 2 10,8,255,255,255 11,8,255,255,255 12,50,255,255,255
    _compare
    _fails "3 pixel(s) differ, inside [10, 8, 12, 50]: 2 in [10, 8, 11, 8]; 1 in [12, 50, 12, 50]"
    [[ "$output" != *"outside the approved region"* ]] || { echo "$output"; false; }
    # The entry knows the pair only: the report names the pixel that is new, as in #3528.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [8, 6, 13, 10], "pixels": 2, "kind": "intended", "why": "the pair at the top left", "ref": "#77"}]'
    _compare
    _fails "2 in [10, 8, 11, 8]; 1 in [12, 50, 12, 50]; outside the approved region: 1 in [12, 50, 12, 50]"
}

@test "images: many places are listed largest first and the rest are counted" {
    _records
    local dots=() x
    for x in 0 1 2 3 4 5; do dots+=("$((x % 3 * 32)),$((x / 3 * 40)),255,255,255"); done
    _dot new 1 "${dots[@]}" 1,40,255,255,255
    _dot new 2 "${dots[@]}" 1,40,255,255,255
    _compare
    _fails "7 pixel(s) differ, inside [0, 0, 64, 40]: 2 in [0, 40, 1, 40]; 1 in [0, 0, 0, 0]; 1 in [32, 0, 32, 0]; 1 in [64, 0, 64, 0]; 2 in 2 more places"
}

@test "images: a difference within the tolerance is none; one step over it is" {
    _records
    _dot new 1 5,5,94,90,90
    _dot new 2 5,5,94,90,90
    _compare
    _passes
    _dot new 1 5,5,95,90,90
    _dot new 2 5,5,95,90,90
    _compare
    _fails "images / dock / pixels: 1 pixel(s) differ, inside [5, 5, 5, 5]"
}

@test "images: a pixel that flickers in the candidate alone is a difference" {
    _records
    _dot new 2 40,40,255,0,0
    _compare
    _fails "images / dock / pixels: 1 pixel(s) differ, inside [40, 40, 40, 40]"
}

@test "images: a build whose own captures disagree widely cannot be compared, and that is a failure" {
    _records
    dots=()
    for x in $(seq 0 39); do dots+=("$x,3,255,0,0"); done
    _dot old 2 "${dots[@]}"
    _compare
    _fails "screenshot dock: unstable: the old build's own captures differ in 40 of 4800 pixels"
}

@test "images: another size, a scenario only one build drew, one capture where two are needed" {
    _records
    "$PY" "$RECORDS" png "$W/new/images/dock-1.png" 60 60
    "$PY" "$RECORDS" png "$W/new/images/dock-2.png" 60 60
    _compare
    _fails "images / dock / size: [80,60] -> [60,60]"
    _records
    _edit new 'r["images"] = {}'
    _compare
    _fails "images / dock: <drawn> -> <absent>"
    _records
    _edit new 'r["images"]["dock"] = ["dock-1.png"]'
    _compare
    _fails "needs two captures from each build"
}

@test "images: a file that is not a readable PNG fails; it is never treated as equal" {
    _records
    printf 'not a png' > "$W/new/images/dock-1.png"
    _compare
    _fails "screenshot dock"
    _records
    rm "$W/new/images/dock-2.png"
    _compare
    _fails "screenshot dock"
    _records
    _edit new 'r["images"]["dock"] = ["../dock-1.png", "dock-2.png"]'
    _compare
    _fails "must be a list of file names"
}

@test "images: an entry approves a change inside its region; a region far wider than the change does not" {
    _records
    _dot new 1 30,20,255,255,255 33,22,255,255,255
    _dot new 2 30,20,255,255,255 33,22,255,255,255
    _approve '[{"where": ["images", "dock", "pixels"], "region": [28, 18, 36, 24], "pixels": 2, "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _passes
    _approve '[{"where": ["images", "dock", "pixels"], "region": [0, 0, 79, 59], "pixels": 2, "kind": "intended", "why": "the whole picture", "ref": "#77"}]'
    _compare
    _fails "NOT APPROVED  images / dock / pixels" "matches no difference"
    _approve '[{"where": ["images", "dock", "pixels"], "region": [31, 18, 36, 24], "pixels": 2, "kind": "intended", "why": "part of the change", "ref": "#77"}]'
    _compare
    _fails "NOT APPROVED  images / dock / pixels"
    # A region is not a blank cheque: the entry says how many pixels differ, and far more inside it is another change.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [28, 18, 36, 24], "kind": "intended", "why": "no pixel count", "ref": "#77"}]'
    _compare
    _fails "must have exactly the keys kind, pixels, ref, region, where, why"
    _approve '[{"where": ["images", "dock", "pixels"], "region": [28, 18, 36, 24], "pixels": 2, "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _dot new 1 30,20,255,255,255 31,20,255,255,255 32,20,255,255,255 33,20,255,255,255 30,21,255,255,255 31,21,255,255,255 32,21,255,255,255 33,21,255,255,255 30,22,255,255,255 31,22,255,255,255 32,22,255,255,255 33,22,255,255,255
    _dot new 2 30,20,255,255,255 31,20,255,255,255 32,20,255,255,255 33,20,255,255,255 30,21,255,255,255 31,21,255,255,255 32,21,255,255,255 33,21,255,255,255 30,22,255,255,255 31,22,255,255,255 32,22,255,255,255 33,22,255,255,255
    _compare
    _fails "NOT APPROVED  images / dock / pixels: 12 pixel(s) differ, inside [30, 20, 33, 22]" "matches no difference"
    _approve '[{"where": ["images", "*", "pixels"], "region": [28, 18, 36, 24], "pixels": 2, "kind": "intended", "why": "any scenario", "ref": "#77", "count": 1}]'
    _compare
    _fails "cannot stand for a stream or the segment after it"
}

@test "images: an entry may list another way the old build draws the scenario; a third way is still a difference" {
    _records
    _dot new 1 30,20,255,255,255 33,22,255,255,255
    _dot new 2 30,20,255,255,255 33,22,255,255,255
    # The entry's own measurement is of another run; the one listed beside it is this run's.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 18, 36, 24], "pixels": 2}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _passes
    # The report says which of the two it was.
    [[ "$output" == *"DRAWN AS  images / dock / pixels (#77): other draw 1, 2 pixels in [28, 18, 36, 24]"* ]] || { echo "$output"; false; }
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [50, 40, 56, 46], "pixels": 2}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "NOT APPROVED  images / dock / pixels" "matches no difference"
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [0, 0, 79, 59]}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "must list up to four {region, pixels} objects"
    # The listed draw is held to the same measure: the right corner with ten times the pixels is another change.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 18, 36, 24], "pixels": 40}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "NOT APPROVED  images / dock / pixels" "matches no difference"
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 2, 79, 59], "pixels": 2}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "NOT APPROVED  images / dock / pixels" "matches no difference"
    # A draw nobody has looked at is entered as that, and the report says so each time it is the one that matched.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 18, 36, 24], "pixels": 2, "not_seen": true}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "approves a draw nobody has looked at (#77): a candidate about to be published needs its pictures opened first"
    # Between two published releases it can hide nothing about a candidate: accepted, and said in both reports.
    _compare --candidate-is-published
    _passes
    [[ "$output" == *"DRAWN AS  images / dock / pixels (#77): other draw 1, 2 pixels in [28, 18, 36, 24] (not seen by anyone)"* ]] || { echo "$output"; false; }
    "$PY" - "$W/report/differential-report.json" <<'PY'
import json, sys
report = json.load(open(sys.argv[1], encoding="utf-8"))
assert report["drawn_as"] == [{"where": ["images", "dock", "pixels"], "ref": "#77",
                               "drawn": "other draw 1, 2 pixels in [28, 18, 36, 24] (not seen by anyone)"}], report["drawn_as"]
# The stub records hold neither save command: the report says that, not that they were driven.
assert report["refusal_only"] == [{"command": name, "driven": False, "uncovered": "the saving path is not covered"}
                                  for name in ("view.save_active", "view.save_as_new")], report["refusal_only"]
PY
    [[ "$output" == *"REFUSAL ONLY  view.save_active: not in the candidate; where it exists it is driven to the refusal only"* ]] || { echo "$output"; false; }
    # The same draw listed once unseen and once seen is a seen one, in the verdict and in the line.
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 18, 36, 24], "pixels": 2, "not_seen": true}, {"region": [28, 18, 36, 24], "pixels": 2}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _passes
    [[ "$output" == *"DRAWN AS  images / dock / pixels (#77): other draw 2, 2 pixels in [28, 18, 36, 24]"* ]] || { echo "$output"; false; }
    [[ "$output" != *"(not seen by anyone)"* ]] || { echo "$output"; false; }
    _approve '[{"where": ["images", "dock", "pixels"], "region": [2, 2, 6, 6], "pixels": 2, "other_draws": [{"region": [28, 18, 36, 24], "pixels": 2, "not_seen": false}], "kind": "intended", "why": "the dock marker moved", "ref": "#77"}]'
    _compare
    _fails "must list up to four {region, pixels} objects"
    _approve '[{"where": ["answers", "reads", "app.version#1", "data", "note"], "from": "a", "to": "b", "other_draws": [], "kind": "intended", "why": "not an image entry", "ref": "#77"}]'
    _compare
    _fails "must have exactly the keys"
}

# ============================================================================= the script table

@test "coverage: every command and every Lua binding of the frozen surfaces is classified" {
    run "$PY" "$RUN" coverage --commands-snap "$REPO_ROOT/tests/contracts/commands.snap" --lua-snap "$REPO_ROOT/tests/contracts/lua-api.snap"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"excluded: app.check_updates -- "* ]]
    [[ "$output" =~ commands\ in\ commands.snap:\ [0-9]+\;\ sent:\ [0-9]+\;\ excluded:\ [0-9]+ ]]
}

@test "coverage: whether the grid edit met its time target is declared as timing" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import differential_script as script
burst = [entry for _, entry in script.all_steps() if entry["command"] == "debug.grid.edit-burst" and entry["expect"] == "ok"]
assert burst and all(entry["timed_flags"] == ["ok_mean", "ok_p99"] for entry in burst), burst
PY
}

@test "coverage: a dry run is sent only to a command that has one" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" "$REPO_ROOT/tests/contracts/commands.snap" <<'PY'
import re, sys
sys.path.insert(0, sys.argv[1])
import differential_script as script
with open(sys.argv[2], encoding="utf-8") as snapshot:
    flags = dict(re.findall(r"^command (\S+) => .*flags=\[([^\]]*)\]", snapshot.read(), re.M))
sent = [entry for _, entry in script.all_steps() if entry["class"] == "dry-run" and entry["expect"] == "ok"]
assert sent
refused = sorted({entry["command"] for entry in sent if entry["command"] in flags and "dryRun" not in flags[entry["command"]].split(",")})
assert not refused, refused
PY
}

@test "coverage: a replay session syncs before it lists what the queue delivered" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import differential_script as script
for session in ("replay", "github-replay", "plane-replay", "linear-replay"):
    first = script.SEQUENCES[session][0]
    assert first["command"] == "sync.incremental" and first["settle"], session
PY
}

@test "coverage: a command or a Lua binding the script does not know fails" {
    cp "$REPO_ROOT/tests/contracts/commands.snap" "$W/commands.snap"
    grep -m1 '^command ' "$W/commands.snap" | sed -E 's/^command [^ ]+/command zz.brand_new/' >> "$W/commands.snap"
    run "$PY" "$RUN" coverage --commands-snap "$W/commands.snap" --lua-snap "$REPO_ROOT/tests/contracts/lua-api.snap"
    [ "$status" -eq 1 ]
    [[ "$output" == *"command zz.brand_new is not classified"* ]] || { echo "$output"; false; }
    cp "$REPO_ROOT/tests/contracts/lua-api.snap" "$W/lua.snap"
    printf 'member smatchet.brand_new function\n' >> "$W/lua.snap"
    run "$PY" "$RUN" coverage --commands-snap "$REPO_ROOT/tests/contracts/commands.snap" --lua-snap "$W/lua.snap"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Lua binding smatchet.brand_new is not classified"* ]] || { echo "$output"; false; }
}

# ============================================================================= the whole run, against stub builds

@test "run: two builds that behave the same pass, every stream recorded, nothing left installed" {
    _builds
    _run --expect-latest --candidate-commit "$(_stub_commit)" --candidate-ref v1.0.0
    _passes
    [[ "$output" == *"v0.7.0 (old) against the candidate"* && "$output" == *"0 difference(s)"* ]]
    # Printed with every report, so nobody reads the list as covering a save.
    # The stub build has neither save command, and the report does not claim to have driven them.
    [[ "$output" == *"REFUSAL ONLY  view.save_active: not in the candidate; where it exists it is driven to the refusal only; the saving path is not covered"* ]]
    [[ "$output" == *"REFUSAL ONLY  view.save_as_new: not in the candidate; where it exists it is driven to the refusal only; the saving path is not covered"* ]]
    "$PY" - "$W/work" <<'PY'
import json, os, sys
work = sys.argv[1]
report = json.load(open(os.path.join(work, "differential-report.json")))
assert report["ok"] and report["differences"] == 0, report
assert report["coverage"]["commands"]["listed"] == report["coverage"]["commands"]["sent"] == 19, report["coverage"]
assert report["coverage"]["tracker"].startswith("Jira, GitHub, Plane and Linear;"), report["coverage"]
for side in ("old", "new"):
    record = json.load(open(os.path.join(work, side, "record.json")))
    sessions = ["setup", "reads", "writes", "queue", "replay", "interface",
                "github-reads", "github-writes", "github-queue", "github-replay",
                "plane-reads", "plane-writes", "plane-queue", "plane-replay",
                "linear-reads", "linear-writes", "linear-queue", "linear-replay"]
    # Every session, and the command-line runs, leave their requests, their database and their files.
    for stream in ("database", "requests", "files"):
        assert sorted(record[stream]) == sorted(sessions + ["cli"]), (stream, sorted(record[stream]))
    assert len(record["steps"]) >= 70 and len(record["images"]) == 2, (len(record["steps"]), record["images"])
    assert {step["session"] for step in record["steps"]} == set(sessions) | {"cli"}
    # The ports the run picked, the same three for both builds: rule run-port replaces exactly these.
    ports = record["meta"]["ports"]
    assert sorted(ports) == ["cli", "endpoint", "tracker"] and len(set(ports.values())) == 3, ports
    assert all(isinstance(port, int) and not isinstance(port, bool) for port in ports.values()), ports
    assert ports == json.load(open(os.path.join(work, "old", "record.json")))["meta"]["ports"], ports
    # The Jira steps stand first, so a difference both trackers show is listed at the Jira session.
    order = list(dict.fromkeys(step["session"] for step in record["steps"]))
    assert order[0] == "setup" and order[-12:] == sessions[-12:], order
    # The queue session ends with both creates queued, and the replay session sends exactly those two.
    queued = ["Differential queued create one", "Differential queued create two \u2014 \u00e9\u00f1\u00fc \u65e5\u672c"]
    for prefix in ("", "github-", "plane-", "linear-"):
        assert len(record["database"][prefix + "queue"]["tables"]["pending_creates"]["rows"]) == 2
    assert [r["body"]["fields"]["summary"] for r in record["requests"]["replay"] if r["method"] == "POST"] == queued
    assert [r["body"]["title"] for r in record["requests"]["github-replay"] if r["path"].endswith("/issues")] == queued
    assert [r["body"]["name"] for r in record["requests"]["plane-replay"] if r["method"] == "POST"] == queued
    assert [r["body"]["variables"]["input"]["title"] for r in record["requests"]["linear-replay"]
            if "issueCreate" in r["body"]["query"]] == queued
    # Each set ran on a profile of its own.
    plane = record["files"]["plane-reads"]["json"]["smatchet_config.json"]
    assert plane["tracker_type"] == "Plane" and "github_owner" not in plane
    linear = record["files"]["linear-reads"]["json"]["smatchet_config.json"]
    assert linear["tracker_type"] == "Linear" and "plane_workspace_slug" not in linear
    for session in ("interface", "github-reads"):
        assert not {"plane_workspace_slug", "linear_team_key"} & set(record["files"][session]["json"]["smatchet_config.json"])
    assert record["files"]["github-reads"]["json"]["smatchet_config.json"]["tracker_type"] == "GitHub"
    assert "github_owner" not in record["files"]["interface"]["json"]["smatchet_config.json"]
    text = json.dumps(record)
    assert "AQAAANCMnd8" not in text and "differential-run-fixture-token" not in text
    # The Lua listing is whole: past a name of several bytes a character, past the first slice, and with what
    # the state offers by lookup only. A name that holds a comma, a dot or an equals sign stays one name.
    for state in ("lua_main", "lua_core"):
        names = record["surface"][state]
        assert names.get("zz_filler_59") == "function" and names.get("tracker.get_type") == "function", sorted(names)
        assert names.get("sol.\u2622\u2622") == "userdata" and names.get("a,b=c") == "number", sorted(names)
        assert names.get("error") == "function (by lookup, not listed)" and names.get("print") == "function", sorted(names)
        assert len(names) == 71, len(names)
PY
    [ ! -e "$LOCALAPPDATA/Programs/Smatchet/Smatchet.exe" ]
    [ ! -e "$LOCALAPPDATA/Smatchet" ]
    # No secret in anything the run kept, the tracker log included.
    run grep -rlE "AQAAANCMnd8|differential-run-fixture-token|runner-credential" "$W/work"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    # Nothing of a build's own profile is left in the directory a workflow uploads.
    [ ! -e "$W/work/screenshot-profile" ]
}

@test "run: refuses to start without --disposable-machine, with a work directory in use, or as a draft that publishes" {
    _builds
    run "$PY" "$RUN" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --approved "$W/approved.json"
    [ "$status" -eq 2 ]
    [[ "$output" == *"--disposable-machine"* ]]
    mkdir -p "$W/work" && touch "$W/work/kept"
    _run
    [ "$status" -eq 2 ]
    rm -rf "$W/work"
    _run --draft --expect-latest
    [ "$status" -eq 2 ]
    _run --candidate-is-published
    [ "$status" -eq 2 ]
    [ ! -e "$W/work/old" ]
}

@test "run: the old build must be published, and on a publishing run the newest release" {
    _builds
    printf '{"baseline": "v0.6.8", "entries": []}\n' > "$W/approved.json"
    _run
    [ "$status" -ne 0 ]
    [[ "$output" == *"v0.6.8 is not a published release older than the candidate"* ]] || { echo "$output"; false; }
    printf '{"baseline": "v0.6.9", "entries": []}\n' > "$W/approved.json"
    _run --expect-latest --candidate-commit "$(_stub_commit)" --candidate-ref v1.0.0
    [ "$status" -ne 0 ]
    [[ "$output" == *"the newest published release is v0.7.0, but the approved-changes file is for v0.6.9"* ]] || { echo "$output"; false; }
}

@test "run: an unreadable approved-changes file ends the run before a build is installed" {
    _builds
    printf '{"baseline": "v0.7.0"}' > "$W/approved.json"
    _run
    [ "$status" -eq 1 ]
    [[ "$output" == *"must be an object with exactly"* ]]
    [ ! -e "$W/work/surface" ]
}

@test "run: one published release against the one before it, as the pull-request lane runs it" {
    _builds
    printf '{"baseline": "v0.6.9", "entries": []}\n' > "$W/approved.json"
    run "$PY" "$RUN" run --candidate-installer "$W/published/Smatchet-v0.7.0-windows-setup.exe" --repo o/r --work "$W/work" \
        --approved "$W/approved.json" --candidate-tag v0.7.0 --candidate-version 0.7.0 --candidate-is-published \
        --renderer '' --disposable-machine
    _passes
    [[ "$output" == *"v0.6.9 (old) against v0.7.0"* ]]
}

@test "run: --candidate-is-published is checked against the published list" {
    _builds
    run "$PY" "$RUN" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --approved "$W/approved.json" \
        --candidate-tag v9.9.9 --candidate-is-published --renderer '' --disposable-machine
    [ "$status" -ne 0 ]
    [[ "$output" == *"'v9.9.9' is not a published release"* ]] || { echo "$output"; false; }
}

@test "run: a candidate that reports another version than it was handed in as" {
    _builds
    _run --candidate-version 1.0.1
    _fails "candidate reports version '1.0.0', and was handed in as 1.0.1"
}

@test "run: a candidate that was built from another commit or ref than the run was told" {
    _builds
    local commit
    commit="$("$PY" -c 'import hashlib; print(hashlib.sha1(b"stub 1.0.0").hexdigest())')"
    _run --candidate-commit "$commit" --candidate-ref v1.0.0
    _passes
    # The pretty-printed answer went through the layout comparison in a real run.
    [[ "$output" == *"layout: 1 pretty-printed answer(s)"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _run --candidate-commit 0000000000000000000000000000000000000000 --candidate-ref v1.0.0
    _fails "candidate reports that it was built from the commit '$commit', and this run was told 0000000000000000000000000000000000000000"
    rm -rf "$W/work"
    _run --candidate-commit "$commit" --candidate-ref v1.0.1
    _fails "candidate reports that it was built from the ref 'v1.0.0', and this run was told v1.0.1"
    rm -rf "$W/work"
    _run --candidate-commit abc123
    [ "$status" -eq 2 ]
}

@test "run: --draft lists the differences, exits 0 and proposes the entries" {
    _builds
    DIFF_STUB_FAULT=answer-changed _run --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"NOT APPROVED  answers / reads / app.version#1 / data / build: stub -> stub-changed"* ]]
    [[ "$output" == *"differential-run: DRAFT"* ]]
    [ "$(grep -c '"where"' "$W/work/proposed-entries.json")" -ge 1 ]
}

@test "run: a race of the candidate is found by driving it twice, and is not seen by driving it once" {
    _builds
    export DIFF_STUB_FAULT=lists-before-the-sync DIFFERENTIAL_SETTLE=0.2
    _run
    _passes
    [[ "$output" != *"driven twice"* ]]
    rm -rf "$W/work"
    _run --repeat-candidate
    _fails "DIFFERS FROM ITSELF  answers / replay / " "0 difference(s), 0 approved" "the candidate, driven twice, differs from itself"
    # On a develop commit it is a warning: the draft decides nothing.
    "$PY" - "$RUN" "$W/work" "$W/approved.json" <<'PY'
import contextlib, importlib.util, io, os, sys, types
spec = importlib.util.spec_from_file_location("run", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
old, new, again = (run.differential.load_record(os.path.join(sys.argv[2], name)) for name in ("old", "new", "again"))
said = io.StringIO()
with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
    code = run.verdict(old, new, sys.argv[3], False, "", True, again=again)
said = said.getvalue()
assert code == 0 and "::warning title=Differential run::The candidate, driven twice, differs from itself in " in said, said
assert "DRAFT. Nothing to approve" in said, said
# A build that waits for a held answer is not quiet, however long the wait.
driver = object.__new__(run.Driver)
held = [True] * 8
driver.tracker = types.SimpleNamespace(request_count=lambda: 1, holding=lambda: held.pop() if held else False)
driver.session, driver.build, driver.notes = "replay", types.SimpleNamespace(tag="candidate"), []
assert driver.settle(quiet=0.2) and not held
PY
}

@test "run: a printed line reaches the log when it is printed, not when the run ends" {
    PYTHONUNBUFFERED='' "$PY" - "$RUN" <<'PY'
import subprocess, sys, threading
child = """
import importlib.util, sys
spec = importlib.util.spec_from_file_location('run', sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
try:
    run.main(['no-such-mode'])
except SystemExit:
    pass
print('first line')
sys.stdin.read()
"""
process = subprocess.Popen([sys.executable, "-c", child, sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL)
try:
    # The child waits for its input to close, so a line that is still in its buffer never comes.
    got = []
    reader = threading.Thread(target=lambda: got.append(process.stdout.readline()), daemon=True)
    reader.start()
    reader.join(30)
    assert got and got[0].strip() == b"first line", got
finally:
    process.stdin.close()
    process.wait(30)
PY
}

@test "run: a steady candidate driven twice passes; a second run that could not be driven fails, a draft too" {
    _builds
    _run --repeat-candidate
    _passes
    [[ "$output" == *"v0.7.0 driven in "*"candidate driven in "*"candidate driven again in "*"both builds, the candidate twice, driven in"* ]]
    [[ "$output" == *"differs from itself in 0 place(s)"* ]]
    "$PY" - "$RUN" "$W/work" "$W/approved.json" <<'PY'
import contextlib, importlib.util, io, os, sys, types
spec = importlib.util.spec_from_file_location("run", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
old, new, again = (run.differential.load_record(os.path.join(sys.argv[2], name)) for name in ("old", "new", "again"))
def verdict(**given):
    said = io.StringIO()
    with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
        code = run.verdict(old, new, sys.argv[3], False, "", True, **given)
    return code, said.getvalue()
assert verdict(again=again)[0] == 0
again["meta"]["failures"] = ["it did not start"]
code, said = verdict(again=again)
assert code == 1 and "COULD NOT BE DRIVEN  candidate, driven again: it did not start" in said, said
again["meta"]["failures"] = []
step = next(step for step in again["steps"] if step["expect"] == "ok" and step["command"] and step["class"] == "call")
step["answer"] = {"ok": False, "error": {"code": "internal", "message": "no"}}
code, said = verdict(again=again)
assert code == 1 and "candidate, driven again: step %s" % step["id"] in said, said
# Only the second record is empty of what it must hold; a run without pictures owes none.
again = run.differential.load_record(os.path.join(sys.argv[2], "again"))
assert run.differential.floor_problems(again, None, 0) == []
again["requests"], again["database"] = {}, {}
work = os.path.join(sys.argv[2], "emptied")
os.makedirs(work)
driver = types.SimpleNamespace(work=work, failures=["a step"], install=lambda: None, drive=lambda plan, only: None, record=lambda window: again)
failures = run.drive_again(driver, [])["meta"]["failures"]
assert driver.hold_searches and failures[0] == "a step" and len(failures) == 13, failures
PY
}

@test "run: a second drive that ends early fails the run, and keeps the comparison of the two builds" {
    _builds
    cat > "$W/break.py" <<'PY'
import importlib.util, os, subprocess, sys
spec = importlib.util.spec_from_file_location("run", os.environ["REAL_RUN"])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
def broken(driver, plan):
    raise {"drive": run.DriveError("the tool list cannot be read"), "uninstaller": subprocess.TimeoutExpired("unins000.exe", 5)}[os.environ["BREAK"]]
run.drive_again = broken
sys.exit(run.main(sys.argv[1:]))
PY
    BREAK=drive REAL_RUN="$RUN" RUN="$W/break.py" DIFF_STUB_FAULT=answer-changed _run --repeat-candidate --draft
    _fails "COULD NOT BE DRIVEN  candidate, driven again: DriveError: the tool list cannot be read" "NOT APPROVED  answers / reads / app.version#1"
    [ -s "$W/work/differential-report.json" ]
    [ "$(grep -c '"where"' "$W/work/proposed-entries.json")" -ge 1 ]
    # The comparison is whole, so its entries are in the log too, and read back the same.
    printf '%s\n' "$output" > "$W/draft.log"
    "$PY" "$RUN" proposed --log "$W/draft.log" --out "$W/read-back.json"
    "$PY" -c 'import json, sys; a, b = (json.load(open(p, encoding="utf-8")) for p in sys.argv[1:]); sys.exit(a != b)' \
        "$W/read-back.json" "$W/work/proposed-entries.json"
    rm -rf "$W/work"
    BREAK=uninstaller REAL_RUN="$RUN" RUN="$W/break.py" DIFF_STUB_FAULT=answer-changed _run --repeat-candidate --draft
    _fails "COULD NOT BE DRIVEN  candidate, driven again: TimeoutExpired" "NOT APPROVED  answers / reads / app.version#1"
}

@test "every stand-in: a write moves the issue's updated time on, a read and another issue's write do not; one search can be held" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" "$W" <<'PY'
import sys, threading, time
sys.path.insert(0, sys.argv[1])
import differential_github, differential_jira, differential_linear, differential_plane
def check(tracker, search, updated, edits):
    """`search`, `edits`: (method, path, body); `updated`: the two issues' times from the search's answer."""
    ask = lambda request: tracker._answer(request[0], request[1], {}, request[2])
    first, second = updated(ask(search)[1])
    assert updated(ask(search)[1]) == [first, second] and "T00:00:00" in first and first == second, (first, second)
    for count, edit in enumerate(edits, 1):
        status, answer = ask(edit)
        assert status < 300 and not (isinstance(answer, dict) and answer.get("errors")), (edit, status, answer)
        assert updated(ask(search)[1]) == [first.replace("T00:00:00", "T00:00:%02d" % count), second], (edit, updated(ask(search)[1]))
    # Held once, and only a search.
    tracker.hold_next_search(0.2)
    begun = time.time()
    tracker._hold("GET", "/something-else", None)
    assert time.time() - begun < 0.15
    waiting = threading.Thread(target=tracker._hold, args=search)
    waiting.start()
    time.sleep(0.05)
    assert tracker.holding()
    waiting.join()
    assert time.time() - begun >= 0.2 and not tracker.holding()
    begun = time.time()
    tracker._hold(*search)
    assert time.time() - begun < 0.15
    tracker.close()
log = sys.argv[2] + "/stand-in-%s.jsonl"
port = lambda module: module.recording_jira.free_port()
jira = "/rest/api/3/issue/UPG-1"
check(differential_jira.DifferentialJira(log % "jira", port(differential_jira), "t"), ("GET", "/rest/api/3/search/jql", None),
      lambda answer: [issue["fields"]["updated"] for issue in answer["issues"][:2]],
      [("PUT", jira, {"fields": {"summary": "x"}}), ("POST", jira + "/transitions", {"transition": {"id": "31"}}),
       ("POST", jira + "/comment", {}), ("POST", jira + "/worklog", {})])
github = "/repos/fixture/differential/issues/1"
check(differential_github.DifferentialGitHub(log % "github", port(differential_github), "t"),
      ("POST", "/graphql", {"query": "query { search(x) }", "variables": {"q": "is:issue"}}),
      lambda answer: [node["updatedAt"] for node in answer["data"]["search"]["nodes"][:2]],
      [("PATCH", github, {"title": "x"}), ("POST", github + "/labels", {"labels": ["new"]}), ("DELETE", github + "/labels/new", None),
       ("POST", github + "/comments", {"body": "x"})])
items = differential_plane.PROJECT_ROOT + "/work-items"
plane = items + "/22222222-aaaa-4bbb-8ccc-000000000001"
check(differential_plane.DifferentialPlane(log % "plane", port(differential_plane), "t"), ("GET", items, None),
      lambda answer: [item["updated_at"] for item in answer["results"][:2]],
      [("PATCH", plane, {"name": "x"}), ("POST", plane + "/comments", {"comment_html": "x"})])
linear = lambda document, **variables: ("POST", "/graphql", {"query": document, "variables": variables})
check(differential_linear.DifferentialLinear(log % "linear", port(differential_linear), "t"), linear("query { issues(first: 9) }"),
      lambda answer: [node["updatedAt"] for node in answer["data"]["issues"]["nodes"][:2]],
      [linear("mutation { issueUpdate(x) }", id="DIF-1", input={"title": "x"}),
       linear("mutation { issueBatchUpdate(x) }", ids=["DIF-1"], input={"title": "y"}),
       linear("mutation { commentCreate(x) }", input={"issueId": "DIF-1", "body": "x"})])
PY
}

@test "run: an approved difference passes, and the same file fails once the difference is gone" {
    _builds
    _approve '[{"where": ["answers", "cli", "cli argument", "stdout", "data", "note"], "from": "<absent>", "to": "added by the candidate",
                "kind": "intended", "why": "the search answer carries a note now", "ref": "#42"}]'
    DIFF_STUB_FAULT=cli-output-changed _run
    _passes
    rm -rf "$W/work"
    _run
    _fails "matches no difference: remove it"
}

@test "run: a step both builds fail the same way fails the run" {
    _builds
    DIFF_STUB_BOTH=step-fails _run
    _fails "step app.version#1 of session reads came to 'handler-error' in candidate" "COULD NOT BE DRIVEN"
}

@test "run: a command only the candidate has is one surface difference, and its steps run on the candidate alone" {
    _builds
    DIFF_STUB_FAULT=command-added _run
    _fails "surface / commands / sync.tracker_status: <absent> ->" "surface / tools / sync.tracker_status: <absent> ->" "2 not approved"
    "$PY" - "$W/work" <<'PY'
import json, os, sys
new = json.load(open(os.path.join(sys.argv[1], "new", "record.json")))
only = [(step["command"], step["answer"].get("ok")) for step in new["candidate_only_steps"]]
assert ("sync.tracker_status", True) in only and only[-1][0] is None, only
assert not [step for step in new["steps"] if step["command"] == "sync.tracker_status"]
report = json.load(open(os.path.join(sys.argv[1], "differential-report.json")))
assert report["coverage"]["commands"]["sent_to_the_candidate_only"] == ["sync.tracker_status"], report["coverage"]
PY
}

@test "run: the grid column and save-view steps, sent to the candidate alone, come to what the script expects" {
    _builds
    DIFF_STUB_FAULT=grid-commands-added _run --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" != *"COULD NOT BE DRIVEN"* ]] || { echo "$output"; false; }
    [[ "$output" == *"REFUSAL ONLY  view.save_active: driven to the refusal only; the saving path is not covered"* ]] || { echo "$output"; false; }
    [[ "$output" == *"REFUSAL ONLY  view.save_as_new: driven to the refusal only; the saving path is not covered"* ]] || { echo "$output"; false; }
    "$PY" - "$W/work" <<'PY'
import json, os, sys
new = json.load(open(os.path.join(sys.argv[1], "new", "record.json")))
came_to = {step["command"]: step["answer"].get("ok") for step in new["candidate_only_steps"]}
for name in ("move_left", "move_right", "narrow", "widen"):
    assert came_to["grid.column." + name] is True, came_to
assert came_to["view.save_active"] is False and came_to["view.save_as_new"] is False, came_to
PY
}

@test "run fault: a command the candidate no longer has" {
    _fault command-removed "surface / commands / commands.search: " "answers / cli / cli argument / exit_code: 0 -> 2"
}

@test "run fault: a command the script does not classify ends the run" {
    _fault command-unclassified "the candidate lists commands the script does not classify: zz.not_in_the_script"
}

@test "run fault: a parameter added to a command, and a tool schema changed" {
    _fault param-added "surface / commands / tickets.get / params / expand: <absent> ->"
    rm -rf "$W/work"
    _fault tool-schema-changed "surface / tools / tickets.get / properties / id / type: string -> integer"
}

@test "run fault: an answer changed, over the endpoint, JSON-RPC and the command line" {
    _fault answer-changed "answers / reads / app.version#1 / data / build: stub -> stub-changed" \
        "answers / reads / rpc call app.version#1 / result / content / 0 / text / data / build: stub -> stub-changed" \
        "answers / cli / cli version / stdout / data / build: stub -> stub-changed"
}

@test "run fault: a key added to an answer" {
    _fault answer-key-added "answers / reads / app.version#1 / data / channel: <absent> -> stable"
}

@test "run fault: the JSON-RPC envelope changed" {
    _fault rpc-changed "answers / reads / rpc initialize#1 / result / protocolVersion: 2024-11-05 -> 2025-01-01"
}

@test "run fault: the command-line client's exit code and output" {
    _fault cli-exit-changed "answers / cli / cli unconfirmed / exit_code: 5 -> 4" "came to 'exit 4' in candidate"
    rm -rf "$W/work"
    _fault cli-output-changed "answers / cli / cli argument / stdout / data / note: <absent> -> added by the candidate"
}

@test "run fault: the body of a write sent to the tracker" {
    _fault request-body-changed "requests / writes / writes / 0 / body / fields / labels: <absent> ->" \
        "requests / replay / writes / 0 / body / fields / labels: <absent> ->"
}

@test "run fault, GitHub: a request body, a query document, a stored value, a write that is not sent" {
    _fault github-body-changed "requests / github-writes / writes / 0 / body / labels: <absent> ->" \
        "requests / github-replay / writes / 0 / body / labels: <absent> ->"
    rm -rf "$W/work"
    # A query is a read, like a GET: compared as a set, so it can never shift the writes behind it.
    _fault github-read-changed "requests / github-reads / reads / "
    [[ "$output" != *"/ writes /"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _fault github-value-changed "database / github-reads / rows / tickets_v2 / fixture/differential#1 / summary:"
    rm -rf "$W/work"
    _fault github-write-not-sent "requests / github-writes / writes / 0: " "-> <absent>"
}

@test "run fault, Plane: a request body, a read, a stored value, a write that is not sent" {
    _fault plane-body-changed "requests / plane-writes / writes / 0 / body / priority: <absent> ->" \
        "requests / plane-replay / writes / 0 / body / priority: <absent> ->"
    rm -rf "$W/work"
    _fault plane-read-changed "requests / plane-reads / reads / "
    [[ "$output" != *"/ writes /"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _fault plane-value-changed "database / plane-reads / rows / tickets_v2 / DIF-1 / summary:"
    rm -rf "$W/work"
    _fault plane-write-not-sent "requests / plane-writes / writes / 0: " "-> <absent>" \
        'sent the tracker no write in the session `plane-writes`'
}

@test "run fault, Linear: a request body, a query document, a stored value, a write that is not sent" {
    _fault linear-body-changed "requests / linear-writes / writes / 0 / body / variables / input / priority: <absent> ->" \
        "requests / linear-replay / writes / 0 / body / variables / input / priority: <absent> ->"
    rm -rf "$W/work"
    _fault linear-read-changed "requests / linear-reads / reads / "
    [[ "$output" != *"/ writes /"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _fault linear-value-changed "database / linear-reads / rows / tickets_v2 / DIF-1 / summary:"
    rm -rf "$W/work"
    _fault linear-write-not-sent "requests / linear-writes / writes / 0: " "-> <absent>" \
        'sent the tracker no write in the session `linear-writes`'
}

@test "compare: a GraphQL query is a read; a mutation, and a document that cannot be read as a query, is a write" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
from differential import is_read
post = lambda body, path="/graphql": {"method": "POST", "path": path, "body": body}
for read in ({"method": "GET", "path": "/x"}, post({"query": "query($q: String!) { search }"}), post({"query": "\n{ viewer { login } }"}),
             post({"query": "query { a }"}, "/api/graphql")):
    assert is_read(read), read
for write in (post({"query": "mutation($id: ID!) { x }"}), post({"query": "query A { a } mutation B { b }"}), post(None), post([]),
              post({"query": 1}), post({"query": "queryish"}), post({"query": "query { a }"}, "/repos/o/r/issues"),
              {"method": "PATCH", "path": "/graphql", "body": {"query": "query { a }"}}):
    assert not is_read(write), write
PY
}

@test "the GitHub stand-in answers its credential only, in the shapes the client reads, and keeps no token" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" "$W/requests.jsonl" <<'PY'
import json, sys, urllib.error, urllib.request
sys.path.insert(0, sys.argv[1])
import differential_github as stand_in, recording_jira
tracker = stand_in.DifferentialGitHub(sys.argv[2], recording_jira.free_port(), "stand-in-token")
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
def ask(method, path, body=None, token="stand-in-token"):
    request = urllib.request.Request(tracker.url + path, method=method, headers={"Authorization": "Bearer " + token},
                                     data=None if body is None else json.dumps(body).encode())
    try:
        with opener.open(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, None
base = "/repos/fixture/differential"
assert ask("GET", "/rate_limit", token="other")[0] == 401
search = lambda q: [n["number"] for n in ask("POST", "/graphql", {"query": "query{ search(x) }", "variables": {"q": q}})[1]["data"]["search"]["nodes"]]
assert search("repo:fixture/differential is:issue") == [1, 2, 3] and search("is:pr") == [4]
assert search("is:issue is:open") == [1, 2] and search("repo:other/one") == []
assert tracker.issue_keys() == ["fixture/differential#1", "fixture/differential#2", "fixture/differential#3"]
mark = tracker.mark()
status, made = ask("POST", base + "/issues", {"title": "new"})
assert status == 201 and made["number"] == 5 and len(tracker.creates_since(mark)) == 1
assert ask("POST", base + "/issues", {})[0] == 422 and len(tracker.creates_since(mark)) == 1
assert ask("POST", base + "/issues/5/labels", {"labels": ["a b"]})[0] == 200
assert ask("GET", base + "/issues/5")[1]["labels"] == [{"name": "a b"}]
assert ask("DELETE", base + "/issues/5/labels/a%20b")[1] == [] and ask("DELETE", base + "/issues/5/labels/a%20b")[0] == 404
assert ask("PATCH", base + "/issues/5", {"state": "closed", "milestone": 1})[1]["milestone"]["title"] == "Milestone one"
for unknown in ("/issues/0", "/issues/99", "/no-such-route"):
    assert ask("GET", base + unknown)[0] == 404
document = "query($o0:String!){ i0:repository(owner:$o0,name:$r0){issueOrPullRequest(number:$n0){... on Issue{title}}} }"
variables = {"o0": "fixture", "r0": "differential", "n0": 5}
assert ask("POST", "/graphql", {"query": document, "variables": variables})[1]["data"]["i0"]["issueOrPullRequest"]["title"] == "new"
gone = ask("POST", "/graphql", {"query": document, "variables": dict(variables, n0=99)})[1]
assert gone["data"]["i0"]["issueOrPullRequest"] is None and gone["errors"][0]["path"] == ["i0", "issueOrPullRequest"]
assert ask("POST", "/graphql", {"query": "query{ nobodyKnows }"})[1]["errors"]
tracker.close()
assert "stand-in-token" not in open(sys.argv[2], encoding="utf-8").read()
PY
}

@test "the Plane stand-in answers its credential only, in the shapes the client reads, and keeps no token" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" "$W/requests.jsonl" <<'PY'
import json, sys, urllib.error, urllib.request
sys.path.insert(0, sys.argv[1])
import differential_plane as stand_in, recording_jira
tracker = stand_in.DifferentialPlane(sys.argv[2], recording_jira.free_port(), "stand-in-token")
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
def ask(method, path, body=None, headers={"X-API-Key": "stand-in-token"}):
    request = urllib.request.Request(tracker.url + path, method=method, headers=headers,
                                     data=None if body is None else json.dumps(body).encode())
    try:
        with opener.open(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, None
base, items = stand_in.PROJECT_ROOT, stand_in.PROJECT_ROOT + "/work-items/"
# Another key, none, and the right one in the header other trackers use.
for wrong in ({"X-API-Key": "other"}, {}, {"Authorization": "stand-in-token"}, {"Authorization": "Bearer stand-in-token"}):
    assert ask("GET", items, headers=wrong)[0] == 401, wrong
assert ask("GET", stand_in.ROOT + "/projects/?per_page=100")[1]["results"][0]["identifier"] == "DIF"
assert tracker.issue_keys() == ["DIF-1", "DIF-2", "DIF-3"]
# An id, or the expanded object: the client reads them on different paths.
plain, expanded = ask("GET", items)[1]["results"][0], ask("GET", items + "?expand=assignees%2Clabels%2Cstate")[1]["results"][0]
assert plain["state"] == stand_in.STATES[0]["id"] and expanded["state"]["name"] == "Todo"
assert [label["name"] for label in expanded["labels"]] == ["bug"] and expanded["assignees"][0]["display_name"] == "fixture-user"
assert "assignee_details" not in plain and expanded["assignee_details"] == expanded["assignees"]
assert [sorted(row) for row in ask("GET", items + "?fields=id,sequence_id")[1]["results"]] == [["id", "sequence_id"]] * 3
assert [row["sequence_id"] for row in ask("GET", items + "?sequence_id__in=1,3")[1]["results"]] == [1, 3]
mark = tracker.mark()
status, made = ask("POST", items, {"name": "new", "description_html": "<p>text</p>"})
assert status == 201 and made["sequence_id"] == 4 and made["description_stripped"] == "text", made
assert ask("POST", items, {})[0] == 400 and len(tracker.creates_since(mark)) == 1
assert tracker.issue_keys()[-1] == "DIF-4"
changed = ask("PATCH", items + made["id"] + "/", {"state": stand_in.STATES[2]["id"], "labels": [], "sequence_id": 9})[1]
assert changed["state"] == stand_in.STATES[2]["id"] and changed["sequence_id"] == 4, changed
assert ask("GET", stand_in.ROOT + "/work-items/DIF-4/?expand=state")[1]["state"]["name"] == "Done"
assert ask("POST", items + made["id"] + "/comments/", {"comment_html": "<p>c</p>"})[1]["comment_html"] == "<p>c</p>"
assert ask("GET", items + made["id"] + "/activities/")[1]["results"] == []
for unknown in (stand_in.ROOT + "/work-items/DIF-0/", stand_in.ROOT + "/work-items/DIF-99/", items + "none/", base + "/no-such-route/",
                items + made["id"] + "/no-such-part/"):
    assert ask("GET", unknown)[0] == 404, unknown
assert ask("PATCH", items + made["id"] + "/", {"labels": None, "assignees": None})[0] == 200
assert ask("GET", items + "?expand=labels,assignees")[0] == 200
# The key in a second header is not kept, and not overlooked.
assert ask("GET", items, headers={"X-API-Key": "stand-in-token", "Authorization": "stand-in-token"})[0] == 200
# A request the stand-in cannot answer is recorded all the same, and says so.
mark = tracker.mark()
tracker._rest_answer = lambda *args: {}["gone"]
assert ask("PATCH", items + made["id"] + "/", {"name": "x"})[0] == 500
assert [(r["status"], r["method"], r["stand_in_fault"]) for r in tracker.requests_since(mark)] == [(500, "PATCH", "KeyError")]
tracker.close()
log = open(sys.argv[2], encoding="utf-8").read()
assert "stand-in-token" not in log
assert [json.loads(line)["headers"]["authorization"] for line in log.splitlines()].count(
    "<fixture credentials>, and an Authorization header") == 1
assert {json.loads(line)["headers"]["authorization"] for line in log.splitlines()} == {
    "<other>", "<fixture credentials>", "<fixture credentials>, and an Authorization header"}
PY
}

@test "the Linear stand-in answers its credential only, evaluates the filter, counts a create, and keeps no token" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib" "$W/requests.jsonl" <<'PY'
import json, sys, urllib.error, urllib.request
sys.path.insert(0, sys.argv[1])
import differential_linear as stand_in, recording_jira
tracker = stand_in.DifferentialLinear(sys.argv[2], recording_jira.free_port(), "stand-in-token")
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
def ask(document, variables=None, token="stand-in-token", address=tracker.address):
    request = urllib.request.Request(address, method="POST", headers={"Authorization": token},
                                     data=json.dumps({"query": document, "variables": variables or {}}).encode())
    try:
        with opener.open(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, None
data = lambda *args: ask(*args)[1]["data"]
refused = lambda *args: ask(*args)[1]["data"] is None and bool(ask(*args)[1]["errors"])
assert ask("query { viewer { id } }", None, "Bearer stand-in-token")[0] == 401
assert ask("query { viewer { id } }", None, "stand-in-token", tracker.url + "/other")[0] == 404
assert data("query { viewer { id } organization { urlKey } }")["organization"]["urlKey"] == "fixture"
team = data("query($key:String!){ teams(first:1, filter:{ key:{ eqIgnoreCase:$key } }){ nodes{ id key } } }", {"key": "dif"})["teams"]["nodes"]
assert [row["key"] for row in team] == ["DIF"]
assert data("query($key:String!){ teams(x){ nodes{ id } } }", {"key": "ENG"})["teams"]["nodes"] == []
assert [s["name"] for s in data("query($id:String!){ team(id:$id){ id } }", {"id": team[0]["id"]})["team"]["states"]["nodes"]] == [
    "Todo", "In Progress", "Done"]
issues = "query($filter: IssueFilter) { issues(filter: $filter) { nodes { identifier } } }"
def listed(wanted):
    return [node["number"] for node in data(issues, {"filter": wanted})["issues"]["nodes"]]
dif = {"team": {"key": {"eq": "DIF"}}}
assert listed(dif) == [1, 2, 3] and listed({"team": {"key": {"eq": "ENG"}}}) == [] and listed({}) == [1, 2, 3]
assert listed(dict(dif, assignee={"isMe": {"eq": True}})) == [1, 2, 3]
assert listed(dict(dif, state={"name": {"eq": "Done"}})) == [3] and listed({"state": {"name": {"neq": "Done"}}}) == [1, 2]
assert listed({"labels": {"name": {"in": ["enhancement"]}}}) == [3] and listed({"project": {"name": {"eq": "Project one"}}}) == [2]
assert listed({"or": [{"number": {"eq": 1}, "team": {"key": {"eq": "DIF"}}}, {"number": {"eq": 3}}]}) == [1, 3]
assert listed({"and": [{"updatedAt": {"gte": "2026-01-02T00:00:00Z"}}]}) == [] and listed({"updatedAt": {"gte": "2025-01-01T00:00:00Z"}}) == [1, 2, 3]
assert listed({"parent": {"or": [{"number": {"eq": 1}}]}}) == [] and listed({"title": {"containsIgnoreCase": "TWO"}}) == [2]
# A filter it cannot evaluate is refused, not taken as "everything".
for unknown in ({"nobodyKnows": {"eq": 1}}, {"title": {"startsWith": "D"}}, {"number": 1}, {"number": {"gte": "x"}}):
    assert refused(issues, {"filter": unknown}), unknown
mark = tracker.mark()
create = "mutation($input: IssueCreateInput!){ issueCreate(input:$input){ success issue{ id identifier } } }"
made = data(create, {"input": {"teamId": team[0]["id"], "title": "new", "priority": 1}})["issueCreate"]["issue"]
assert made["identifier"] == "DIF-4" and made["priorityLabel"] == "Urgent" and tracker.issue_keys()[-1] == "DIF-4"
for wrong in ({"title": "no team"}, {"teamId": team[0]["id"]}, {"teamId": "other", "title": "x"}):
    assert refused(create, {"input": wrong}), wrong
assert len(tracker.creates_since(mark)) == 1 and len(tracker.other_writes_since(mark)) > 1
update = "mutation($id: String!, $input: IssueUpdateInput!){ issueUpdate(id:$id, input:$input){ success } }"
assert data(update, {"id": made["id"], "input": {"stateId": stand_in.STATES[2]["id"], "labelIds": []}})["issueUpdate"]["success"]
assert data("query($id:String!){ issue(id:$id){ id } }", {"id": "DIF-4"})["issue"]["state"]["name"] == "Done"
batch = "mutation($ids: [UUID!]!, $input: IssueUpdateInput!){ issueBatchUpdate(ids:$ids, input:$input){ success } }"
assert data(batch, {"ids": [made["id"]], "input": {"title": "renamed"}})["issueBatchUpdate"]["issues"][0]["title"] == "renamed"
assert data("mutation($input: CommentCreateInput!){ commentCreate(input:$input){ success } }", {"input": {"issueId": made["id"]}})
for unknown in ("mutation { issueDelete(id: 1) { success } }", "query { nobodyKnows }", ""):
    assert refused(unknown), unknown
assert refused(update, {"id": "DIF-99", "input": {}})
tracker.close()
assert "stand-in-token" not in open(sys.argv[2], encoding="utf-8").read()
PY
}

@test "run fault: a write nobody asked for" {
    _fault request-extra-write "requests / writes / writes / 1: <absent> ->"
}

@test "run fault: a write that is no longer sent" {
    _fault write-not-sent "requests / writes / writes / 0: " "-> <absent>"
}

@test "run fault: the queue replayed in another order" {
    _fault replay-reordered "requests / replay / writes / 0 / body / fields / summary: Differential queued create one -> Differential queued create two"
}

@test "run fault: a request header changed" {
    _fault request-header-changed "requests / reads / reads / " '"accept":"*/*"'
}

@test "run fault: a read request only the candidate sends, once for the run and not once per session" {
    _fault request-extra-read "requests / reads / reads / " "/rest/api/3/myself" "1 not approved"
}

@test "run: a request the stand-in could not answer fails the run" {
    "$PY" - "$RUN" <<'PY'
import importlib.util, sys, types
spec = importlib.util.spec_from_file_location("run", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
run.SETTLE = 0
request = {"method": "GET", "path": "/x", "query": "", "body": None, "status": 500, "stand_in_fault": "KeyError"}
failures = []
driver = types.SimpleNamespace(session="reads", requests={}, fail=failures.append,
                               tracker=types.SimpleNamespace(requests_since=lambda mark: [dict(request)]))
run.Driver.keep_requests(driver, 0)
assert len(failures) == 1 and "could not answer 1 request(s), the first: GET /x (KeyError)" in failures[0], failures
assert [kept["status"] for kept in driver.requests["reads"]] == [500], driver.requests
del request["stand_in_fault"]
run.Driver.keep_requests(driver, 0)
assert len(failures) == 1, failures
PY
}

@test "run fault: a request without the run's credential fails the run and is no difference between the builds" {
    _fault stray-request "session reads: the tracker stand-in received " "without this run's credential, the first: DELETE /rest/api/3/myself"
    [[ "$output" != *"requests / "* ]] || { echo "$output"; false; }
    "$PY" - "$W/work/new/$("$PY" -c "import sys; sys.path.insert(0, '$REPO_ROOT/scripts/publish/lib'); import differential; print(differential.RECORD_FILE)")" <<'PY'
import json, sys
record = json.load(open(sys.argv[1], encoding="utf-8"))
assert record["requests"]["reads"], "the requests of the build itself are kept"
assert not [r for rows in record["requests"].values() for r in rows if r["status"] == 401 or r["method"] == "DELETE" and "myself" in r["path"]]
PY
}

@test "the stand-in's credential is a new one in every run" {
    local first second
    first="$("$PY" -c "import importlib.util as u; s = u.spec_from_file_location('r', '$RUN'); m = u.module_from_spec(s); s.loader.exec_module(m); print(m.FIXTURE_TOKEN)")"
    second="$("$PY" -c "import importlib.util as u; s = u.spec_from_file_location('r', '$RUN'); m = u.module_from_spec(s); s.loader.exec_module(m); print(m.FIXTURE_TOKEN)")"
    [ "${#first}" -ge 62 ] && [ "$first" != "$second" ]
}

@test "a screenshot is drawn with the same token in every run, whatever the run's credential is" {
    cat > "$W/tokens.py" <<'PY'
import importlib.util, sys, types
spec = importlib.util.spec_from_file_location("r", sys.argv[1])
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
driver = run.Driver.__new__(run.Driver)
driver.options = types.SimpleNamespace(renderer="dx12")
session, picture = driver.environment(), driver.screenshot_environment("profile")
assert session["SMATCHET_TRACKER_TOKEN"] == run.FIXTURE_TOKEN
assert picture["SMATCHET_USER_DATA"] == "profile" and picture["SMATCHET_RENDERER"] == "dx12"
print(picture["SMATCHET_TRACKER_TOKEN"])
PY
    local first second
    first="$("$PY" "$W/tokens.py" "$RUN")"
    second="$("$PY" "$W/tokens.py" "$RUN")"
    [ -n "$first" ] && [ "$first" = "$second" ]
}

@test "run fault: a read request sent twelve times more often" {
    _fault request-read-storm "requests / reads / read-counts / "
}

@test "run fault: a value in the cache database" {
    _fault db-value-changed "database / reads / rows / tickets_v2 / UPG-2 / summary: Upgrade matrix issue two -> Upgrade matrix issue two (as the candidate stores it)"
}

@test "run fault: a row missing from the cache database" {
    _fault db-row-lost "database / reads / rows / tickets_v2 / UPG-3: " "the build lists the tracker's issues, not within"
}

@test "run fault: the database schema" {
    _fault db-schema-changed "database / setup / schema / table added_by_the_candidate: <absent> ->"
}

@test "run fault: an error left on a queued row" {
    _fault queue-error-set "database / queue / rows / pending_creates / 2 / last_error: <none> -> <an error>"
}

@test "run fault: a queued create that is not tried while the session lasts" {
    _fault queue-not-tried "session queue: the first queued create is tried once, not within" \
        "database / queue / rows / pending_creates / 1 / last_error: <an error> -> <none>"
}

@test "run fault: a setting in the config file, and a file added to the user data" {
    _fault file-setting-changed "files / setup / json / smatchet_config.json / grid_row_height: <absent> -> 30"
    rm -rf "$W/work"
    _fault file-added "files / setup / names / added_by_the_candidate.json: <absent> -> true"
}

@test "run fault: a secret stored in clear, and its value is nowhere in the output or the work directory" {
    _fault secret-in-clear "files / setup / json / smatchet_config.json / token: <absent> -> <secret>" \
        "files / setup / json / smatchet_config.json / token_enc: <encrypted> -> <absent>"
    [[ "$output" != *"differential-run-fixture-token"* ]]
    run grep -rl "differential-run-fixture-token" "$W/work"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
}

@test "run fault: a time that does not come from the run" {
    _fault stale-time "files / setup / json / smatchet_config.json / last_started: <now dddd-dd-ddTdd:dd:dd.dddZ> -> 2020-02-02T02:02:02.000Z"
}

@test "run fault: a screenshot changed, and the picture of the difference is kept" {
    _fault image-changed "images / dock-gap-sentinel / pixels: 40 pixel(s) differ, inside [20, 10, 29, 13]" "1 not approved"
    [ -s "$W/work/image-differences/dock-gap-sentinel-difference.png" ]
}

@test "run fault: a screenshot of another size, and a scenario that is gone" {
    _fault image-size-changed "images / dock-gap-sentinel / size: [64,40] -> [48,40]"
    rm -rf "$W/work"
    _fault scenario-removed "surface / scenarios / dock-gap-sentinel: true -> <absent>" "images / dock-gap-sentinel: <drawn> -> <absent>"
}

@test "run fault: screenshots that flicker in the candidate alone, a little and a lot" {
    _fault image-noise "images / dock-gap-sentinel / pixels: 3 pixel(s) differ, inside [5, 5, 7, 5]"
    rm -rf "$W/work"
    _fault image-unstable "unstable: the new build's own captures differ in"
}

@test "run fault: the candidate exits non-zero, or ends the way the published builds' known defect does" {
    _fault exit-nonzero "answers / setup / exit / exit_code: 0 -> 3" "step exit of session setup came to 'exit 3' in candidate"
    rm -rf "$W/work"
    # 0xC0000409, as #2282 ends 0.6.9 and 0.7.0: accepted for those published builds only, never for a candidate.
    _fault exit-crash "step exit of session setup came to 'exit 9' in candidate" "COULD NOT BE DRIVEN"
}

@test "run: a published build's known exit defect is said aloud and compared, not failed as undrivable" {
    _builds
    printf '{"baseline": "v0.6.9", "entries": []}\n' > "$W/approved.json"
    DIFF_STUB_FAULT=exit-crash DIFF_STUB_FAULT_VERSION=0.7.0 run "$PY" "$RUN" run \
        --candidate-installer "$W/published/Smatchet-v0.7.0-windows-setup.exe" --repo o/r --work "$W/work" \
        --approved "$W/approved.json" --candidate-tag v0.7.0 --candidate-version 0.7.0 --candidate-is-published \
        --renderer '' --disposable-machine
    _fails "answers / setup / exit / exit_code: 0 -> 9" "a known defect of that published release (#2282)"
    [[ "$output" != *"COULD NOT BE DRIVEN"* ]] || { echo "$output"; false; }
}

@test "run fault: a step the candidate fails" {
    _fault step-fails "answers / reads / app.version#1 / ok: true -> false" "came to 'handler-error' in candidate"
}

@test "run fault: the candidate does not install, or does not start" {
    _fault install-fails "the installer of candidate exited with code 3"
    rm -rf "$W/work"
    _fault no-start "the build exited (code 7) before its command endpoint came up" "the candidate did not start"
}

# ============================================================================= cases added by review

@test "compare: a reorder is found although an element was added as well" {
    _records
    _edit old 'r["steps"][0]["answer"]["data"]["columns"] = ["summary", "status", "assignee"]'
    _edit new 'r["steps"][0]["answer"]["data"]["columns"] = ["assignee", "status", "summary", "priority"]'
    _compare
    _fails "answers / reads / app.version#1 / data / columns / priority: <absent> -> priority" \
        'answers / reads / app.version#1 / data / columns / <order>: ["summary","status","assignee"] -> ["assignee","status","summary"]' \
        "2 not approved"
    # Rows found by id behave the same.
    _records
    _edit new 'r["steps"][0]["answer"]["data"]["items"] = [{"id": "UPG-2", "summary": "two"}, {"id": "UPG-1", "summary": "one"}, {"id": "UPG-9", "summary": "nine"}]'
    _compare
    _fails 'data / items / <order>: ["UPG-1","UPG-2"] -> ["UPG-2","UPG-1"]' "data / items / UPG-9: <absent> ->"
}

@test "approved: '*' cannot stand for a read request" {
    _records
    _edit new 'r["requests"]["writes"].append({"method": "GET", "path": "/evil", "query": {}, "status": 200, "headers": {}, "body": None})'
    _compare
    _fails "requests / writes / reads / " "/evil" "1 not approved"
    _approve '[{"where": ["requests", "writes", "reads", "*"], "from": "<absent>", "to": "<sent>", "count": 1,
                "kind": "intended", "why": "some new read request", "ref": "#5"}]'
    _compare
    _fails "NOT APPROVED  requests / writes / reads / " "matches no difference"
}

@test "compare: a table only one build has says how many rows it held" {
    _records
    _edit new 'd = r["database"]["writes"]
d["tables"]["tickets_v3"] = d["tables"].pop("tickets_v2")
d["tables"]["tickets_v3"]["rows"] = []
d["schema"]["table tickets_v3"] = d["schema"].pop("table tickets_v2")'
    _compare
    _fails "database / writes / row-count / tickets_v2: 2 -> <absent>" "database / writes / row-count / tickets_v3: <absent> -> 0"
}

@test "compare: a step of the OLD build that got no answer is a failure of the run, also as a draft" {
    _records
    _edit old 'r["steps"][0]["answer"] = {"no_answer": "the build is not running"}'
    _compare
    _fails "COULD NOT BE DRIVEN  step app.version#1 of session reads in v0.7.0 got no answer"
    _compare --draft
    _fails "COULD NOT BE DRIVEN"
    # "Not sent" excuses one case only: a command the old build does not list as destructive.
    _records
    _edit old 'r["steps"][0]["answer"] = {"no_answer": "not sent: view.create has not answered id yet"}'
    _compare --draft
    _fails "COULD NOT BE DRIVEN  step app.version#1 of session reads in v0.7.0 got no answer"
    _records
    _edit old 'r["steps"][0]["answer"] = {"no_answer": "not sent: this build does not list the command as destructive"}'
    _compare --draft
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    # Another outcome than the script expects of the candidate is said, and is a difference like any other.
    _records
    _edit old 'r["steps"][0]["answer"] = {"ok": False, "error": {"code": "handler-error", "message": "no"}}'
    _compare
    _fails "note: step app.version#1 of session reads in v0.7.0 came to 'handler-error'" "answers / reads / app.version#1 / ok: false -> true"
    [[ "$output" != *"COULD NOT BE DRIVEN"* ]] || { echo "$output"; false; }
    # An old build that did not end with code 0 was not driven to its end.
    _records
    _edit old 'r["steps"][4]["answer"] = {"exit_code": 1}'
    _compare
    _fails "COULD NOT BE DRIVEN  step exit of session reads in v0.7.0: the old build ended with 'exit 1'"
}

@test "compare: a step compared by shape still shows a number that became text" {
    _records
    _edit old 'r["steps"][1]["answer"]["data"]["at"] = r["meta"]["window"][0] + 1'
    _edit new 'r["steps"][1]["answer"]["data"]["at"] = "soon"'
    _compare
    _fails "answers / reads / perf.snapshot#1 / data / at: <number> -> <string>"
}

@test "run fault: a changed dock layout, a client warning, a parameter called summary, a HEAD request" {
    _fault dock-changed "files / setup / ini / imgui.ini / [Docking][Data] / DockNode  ID #2: " "SizeRef=700,1009" "SizeRef=200,1009"
    rm -rf "$W/work"
    _fault cli-warning "answers / cli / cli version / stderr: " "WARN: ephemeral instance is still shutting down"
    rm -rf "$W/work"
    _fault tool-summary-schema "surface / tools / ticket.create / properties / summary / type: string -> integer"
    rm -rf "$W/work"
    _fault request-head "requests / reads / reads / " '"method":"HEAD"'
    rm -rf "$W/work"
    # A file in a folder of the user-data directory is read like one beside the settings.
    _fault nested-file-changed "files / setup / json / layouts/default.json / columns: 3 -> 4"
}

@test "run fault: a Lua binding that is gone; a Lua state that cannot be walked is a failure, not a pass" {
    _fault lua-binding-removed "surface / lua_main / smatchet.get_ticket: function -> <absent>" \
        "surface / lua_core / smatchet.get_ticket: function -> <absent>"
    rm -rf "$W/work"
    # In BOTH builds: nothing differs, and nothing was compared.
    _builds
    DIFF_STUB_FAULT=lua-refused DIFF_STUB_FAULT_VERSION=all _run
    _fails "the Lua state lua_main could not be walked" "the Lua state lua_core could not be walked" "COULD NOT BE DRIVEN"
    rm -rf "$W/work"
    # Listed and reachable are two facts. A function a script can still call but no longer list is not printed as
    # removed; one that is gone by lookup too is.
    _fault lua-listed-now-by-lookup "surface / lua_main / print: function -> function (by lookup, not listed)"
    rm -rf "$W/work"
    _fault lua-lookup-removed "surface / lua_main / error: function (by lookup, not listed) -> <absent>" \
        "surface / lua_core / error: function (by lookup, not listed) -> <absent>"
    rm -rf "$W/work"
    # A listing that is not as long as the build said it is: the run stops, it does not compare what it got.
    _builds
    DIFF_STUB_FAULT=lua-length-wrong _run
    [ "$status" -ne 0 ] || { echo "$output"; false; }
    [[ "$output" == *"the Lua walk through debug.lua_eval gave "*" characters"* ]] || { echo "$output"; false; }
    # Nor one without its length, nor one whose length is another with the next slice.
    local fault
    for fault in lua-no-length lua-length-changes; do
        rm -rf "$W/work"
        _builds
        DIFF_STUB_FAULT="$fault" _run --draft
        [ "$status" -ne 0 ] || { echo "$output"; false; }
        [[ "$output" == *"the Lua walk through debug.lua_eval answered "* ]] || { echo "$output"; false; }
    done
}

@test "run fault: after the replay a build that never goes quiet fails by name, and the script reads the issues back" {
    "$PY" - "$REPO_ROOT" <<'PY'
import os, sys
sys.path.insert(0, os.path.join(sys.argv[1], "scripts", "publish", "lib"))
import differential_script as script
# One mechanism reads the delivered issues back: the session's own sync, sent before anything is listed.
for name in ("replay", "github-replay"):
    first = script.SEQUENCES[name][0]
    assert first["command"] == "sync.incremental" and first.get("settle"), (name, first)
PY
    _builds
    # Waits five times as long as the other cases: a gap between two requests of a busy machine is not quiet.
    DIFF_STUB_FAULT=never-quiet DIFFERENTIAL_SETTLE=0.1 _run --draft
    _fails "session replay of candidate: sync did not go idle within 60 s of the queue being empty"
}

@test "script: the Lua walk asks for every contract global by name, and reads only what a walk can have written" {
    "$PY" - "$REPO_ROOT" <<'PY'
import os, re, sys
sys.path.insert(0, os.path.join(sys.argv[1], "scripts", "publish", "lib"))
import differential_script as script
probed = script.lua_probed_names()
# Every global of the Lua contract is looked up by name: a sandbox offers them without listing them.
contract = [line.split()[1] for line in open(os.path.join(sys.argv[1], "tests", "contracts", "lua-api.snap"), encoding="utf-8")
            if line.startswith("global ")]
assert len(contract) > 30 and not sorted(set(contract) - set(probed)), sorted(set(contract) - set(probed))
code = script.lua_walk_code(701, 1400)
# By name a script gets the sandbox's value, also for a name the state lists with another one.
assert "local v = _ENV[n] if v ~= nil then if g[n] == nil then h[n] = '*' end g[n] = v end" in code, code
assert "'%s'" % " ".join(probed) in code and code.endswith("string.sub(s, 701, 1400)"), code
assert "string.format('%%%02X', string.byte(c))" in code and "'[^%w_]'" in code , code
assert len(code) < 2000, len(code)
names = script.lua_walk_names("a%2Cb%3Dc=number,error=function*,smatchet=table,smatchet.get_ticket=function,sol%2E%E2%98%A2=userdata")
assert names == {"a,b=c": "number", "error": "function (by lookup, not listed)", "smatchet": "table",
                 "smatchet.get_ticket": "function", "sol.\u2622": "userdata"}, names
assert script.lua_walk_names("") == {}
for wrong in ("a", "a=", "=function", "a=Function", "a b=function", "a%2=function", "a%2g=function",
              "\u2622=function", "a=function**", "a=*", "a=function,a=table", "a%2Eb=function,a.b=function"):
    try:
        script.lua_walk_names(wrong)
    except ValueError:
        continue
    raise AssertionError("read as a listing: %r" % wrong)
# A column is named by its key; the two commands that need a typed, unsaved query are driven to their refusal.
steps = {entry["command"]: entry for _, entry in script.all_steps()}
for command in ("grid.column.move_left", "grid.column.move_right", "grid.column.narrow", "grid.column.widen"):
    assert re.match(r"^(id|field:[a-z]+)$", steps[command]["arguments"]["column"]) and steps[command]["expect"] == "ok", steps[command]
for command in ("view.save_active", "view.save_as_new"):
    assert steps[command]["expect"] == "handler-error" and steps[command]["refusal"] == "has no unsaved query change", steps[command]
assert script.refusal_only() == [("view.save_active", "the saving path is not covered"), ("view.save_as_new", "the saving path is not covered")]
# The refusal itself is held: the same code with another message, a success, or another code fails the step.
import differential
def problems(answer):
    record = {"meta": {"tag": "candidate"}, "steps": [{"id": "view.save_active#1", "session": "new-commands", "expect": "handler-error",
                                                       "refusal": "has no unsaved query change", "answer": answer}]}
    return differential.script_problems(record)
refused = lambda code, message: {"ok": False, "command": "view.save_active", "error": {"code": code, "message": message}}  # noqa: E731
assert problems(refused("handler-error", "The active view has no unsaved query change.")) == []
assert "but not with 'has no unsaved query change'" in problems(refused("handler-error", "No grid pane is focused."))[0]
assert "came to 'ok'" in problems({"ok": True, "command": "view.save_active", "data": {"requested": True}})[0]
assert "came to 'validation-error'" in problems(refused("validation-error", "The active view has no unsaved query change."))[0]
assert len(problems({"ok": False, "command": "view.save_active", "error": {"code": "handler-error"}})) == 1
PY
}

@test "run fault: the OLD build fails a session; the run fails as a draft too" {
    _builds
    DIFF_STUB_FAULT=exit-nonzero DIFF_STUB_FAULT_VERSION=0.7.0 _run --draft
    _fails "the old build ended with 'exit 3'" "COULD NOT BE DRIVEN"
    # Its differences are no list to approve: the entries stay out of the log.
    [[ "$output" == *"NOT APPROVED"* && "$output" != *"PROPOSED"* ]] || { echo "$output"; false; }
}

@test "run: the candidate installer handed in is the old release's own; a publishing run without a version" {
    _builds
    cp "$W/published/Smatchet-v0.7.0-windows-setup.exe" "$CANDIDATE"
    _run
    [ "$status" -eq 1 ]
    [[ "$output" == *"the candidate installer IS the installer of v0.7.0"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _builds
    run "$PY" "$RUN" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --approved "$W/approved.json" \
        --renderer '' --disposable-machine --expect-latest
    [ "$status" -eq 2 ]
    [[ "$output" == *"names the version the candidate must report"* ]] || { echo "$output"; false; }
    # Nor without the commit and the ref it was built from: an empty value would switch the check off.
    rm -rf "$W/work"
    _run --expect-latest --candidate-ref v1.0.0
    [ "$status" -eq 2 ]
    [[ "$output" == *"--candidate-commit"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _run --expect-latest --candidate-commit "$(_stub_commit)" --candidate-ref ""
    [ "$status" -eq 2 ]
}

@test "run: an OLD build that draws a scenario two ways is drawn again and said; the candidate doing so fails" {
    _builds
    DIFF_STUB_FAULT=image-first-differs DIFF_STUB_FAULT_VERSION=0.7.0 _run
    _passes
    [[ "$output" == *"v0.7.0 drew it differently from one run to the next"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    _fault image-first-differs "unstable: the new build's own captures differ in" "COULD NOT BE DRIVEN"
    # The other scenario was still compared: one unstable scenario hides nothing else.
    [[ "$output" == *"inside [0, 0, "* ]] || { echo "$output"; false; }
}

