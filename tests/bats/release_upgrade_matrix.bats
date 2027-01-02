#!/usr/bin/env bats
#
# release_upgrade_matrix.bats — release gate R3: the upgrade matrix fails when an upgrade loses data.
#
# System under test: scripts/publish/upgrade-matrix.py (with scripts/publish/lib/recording_jira.py).
# On a release it installs real published installers on a Windows runner. Here it runs, whole,
# against tests/support/upgrade_matrix_stub.py: a stand-in installer, app and uninstaller that
# talk to the same recording tracker over HTTP. The first case is the matrix passing. Every
# other case switches on ONE defect in the stub (or one bad input) and asserts that the matrix
# exits non-zero and names it, so a check that stops checking turns a case red.
#
# selftest: asserts-failure — every weakening case asserts a non-zero exit and the reason.
#
# Bucket A (CLI). Requires: bash, python3, bats.

setup() {
    # "k/N", set by the wrapper script: it runs N copies of this file side by side, and each test runs in
    # exactly one of them. The wrapper fails unless the copies together ran every test.
    if [ -n "${UPGRADE_MATRIX_SHARD:-}" ]; then
        [ $(( BATS_TEST_NUMBER % ${UPGRADE_MATRIX_SHARD#*/} )) -eq "${UPGRADE_MATRIX_SHARD%/*}" ] || skip "runs in another shard"
    fi
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    MATRIX="$REPO_ROOT/scripts/publish/upgrade-matrix.py"
    STUB="$REPO_ROOT/tests/support/upgrade_matrix_stub.py"
    PY="$(command -v python3 || command -v python)"
    W="$BATS_TEST_TMPDIR"
    # Below `home`, and with a space: a build after 0.7.0 writes [user] for that folder's name in its log (#3612).
    export LOCALAPPDATA="$W/home/Ann Lee/Local" APPDATA="$W/home/Ann Lee/Roaming"
    export UPGRADE_MATRIX_REGISTRY_FILE="$W/home/registry.json"
    export UPGRADE_MATRIX_SETTLE=0.02
    # As on a runner: a credential in the environment (the stub refuses to start if it is handed one), and
    # a console that cannot encode the ticket text the matrix prints.
    export GH_TOKEN=runner-credential PYTHONIOENCODING=cp1252
    export PACKAGE_CONTENTS_GH="$W/bin/gh"
    mkdir -p "$LOCALAPPDATA" "$APPDATA" "$W/bin" "$W/published" "$W/candidate"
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

# _installer <path> <version>: an "installer" that installs the stub app of that version.
_installer() {
    printf '#!/bin/sh\nexec "%s" "%s" install --version %s "$@"\n' "$PY" "$STUB" "$2" > "$1"
    chmod +x "$1"
}

_matrix() {
    run "$PY" "$MATRIX" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --releases 3 --min-releases 2 \
        --baseline-tag v0.7.0 --candidate-version 1.0.0 --renderer '' --disposable-machine "$@"
}

# _fails_with <rows> <fault> <text the matrix must print>. The rows are the ones that must catch the defect; the
# others are left out to save time (a whole matrix starts the stand-in 54 times). A downgrade row needs the upgrade
# row of its release. `every` runs the whole matrix, for a case that says something of all rows or of the end of the run.
_fails_with() {
    local only=(--only-rows "$1")
    [ "$1" != every ] || only=()
    STUB_FAULT="$2" _matrix ${only[@]+"${only[@]}"}
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"$3"* ]] || { echo "$output"; false; }
    [[ "$output" == *"upgrade-matrix: FAILED"* ]]
}

@test "the matrix passes: two upgrades, one downgrade, two ways back and forward and a Linear row per release, uninstall clean" {
    _matrix
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"PASS  upgrade from v0.7.0"* ]]
    [[ "$output" == *"PASS  upgrade from v0.6.9"* ]]
    [[ "$output" == *"PASS  downgrade to v0.7.0"* ]]
    [[ "$output" == *"PASS  back to v0.7.0 after the upgrade delivered its queue"* ]]
    [[ "$output" == *"PASS  back to v0.6.9 after the upgrade delivered its queue"* ]]
    [[ "$output" == *"PASS  back to v0.7.0, queue there, upgrade again"* ]]
    [[ "$output" == *"PASS  back to v0.6.9, queue there, upgrade again"* ]]
    [[ "$output" == *"PASS  Linear: upgrade from v0.7.0 with a queue"* ]]
    [[ "$output" == *"PASS  Linear: upgrade from v0.6.9 with a queue"* ]]
    [[ "$output" == *"upgrade-matrix: OK (9 rows)"* ]]
    "$PY" - "$W/work/upgrade-matrix-report.json" <<'PY'
import json, sys
report = json.load(open(sys.argv[1]))
assert report["ok"] and not report["partial"] and len(report["rows"]) == 9, report
for row in report["rows"]:
    least = 15 if row["name"].startswith("back to ") else 30
    assert row["finished"] and len(row["checks"]) >= least, (row["name"], len(row["checks"]))
PY
    # The row whose data the candidate creates carries a draft; the published releases cannot make one.
    [[ "$output" == *"candidate data: the build lists the draft it keeps"* ]]
    # Nothing is left installed, and the tracker log shows the replays went over HTTP.
    [ ! -e "$LOCALAPPDATA/Programs/Smatchet/Smatchet.exe" ]
    grep -q '"path": "/rest/api/3/issue"' "$W/work/row-1-upgrade-from-v0.7.0/tracker-requests.jsonl"
}

@test "the matrix passes between two releases that share a cache file: the downgraded build may send the queue" {
    # What the pull-request workflow runs: the newest published installer stands in as the candidate. Both
    # builds keep the cache beside the program, so the downgraded build finds the queue and delivers it.
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 0.7.0
    _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --releases 3 --min-releases 1 --candidate-is-published
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"PASS  upgrade from v0.6.9"* ]]
    [[ "$output" == *"PASS  downgrade to v0.6.9"* ]]
    [[ "$output" == *"upgrade-matrix: OK (2 rows)"* ]]
    # The old build sent both creates, and the candidate had nothing left to send.
    [ "$(grep -c '"path": "/rest/api/3/issue"' "$W/work/row-2-downgrade-to-v0.6.9/tracker-requests.jsonl")" -eq 3 ]
}

@test "a downgraded build that read its issues just before it sent the queued edit passes: the next sync shows it" {
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 0.7.0
    STUB_FAULT=old-syncs-before-it-sends _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 \
        --releases 3 --min-releases 1 --candidate-is-published
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"PASS  downgrade to v0.6.9"* ]]
    # The case is only made when the old build sent the edit and the candidate then listed the summary from before it.
    [[ "$output" == *"note: v0.6.9 sent the queued edit after it had read its issues"* ]]
}

@test "a published release from before the rollback fix gets no rollback rows, a build to be published always does" {
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 0.7.0
    _matrix --candidate-is-published --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --min-releases 1
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"note: no rollback rows: v0.7.0 was published before the fix of #3454 and #3460"* ]]
    [[ "$output" == *"note: no Linear rows: v0.7.0 was published before #3421 was fixed"* ]]
    [[ "$output" == *"upgrade-matrix: OK (2 rows)"* ]]
}

# ---- a queue for Linear ------------------------------------------------------------------------------

@test "a candidate that sends a Linear create which names no account fails" {
    _fails_with linear-v0.7.0 linear-create-sent "v0.7.0 -> candidate, Linear: nothing is sent to Linear -- 2 request(s): "
    [[ "$output" == *"FAIL  Linear: upgrade from v0.7.0 with a queue"* ]]
}

@test "a candidate that sends the held Linear creates when it is asked to send the queue fails" {
    _fails_with linear-v0.6.9 linear-create-sent-when-asked "v0.6.9 -> candidate, Linear: nothing is sent to Linear -- 2 request(s): "
}

@test "a candidate that holds the Linear creates without a word fails" {
    _fails_with linear-v0.7.0 linear-not-said "asked to send the queue, the candidate says the changes are held -- it answered "
}

@test "a candidate that loses the held Linear creates fails: at the import, and as it quits with the tracker in reach" {
    _fails_with linear-v0.7.0 lose-queued "v0.7.0 -> candidate, Linear: in the offline session every queued create is listed unchanged -- "
    rm -rf "$W/work"
    _fails_with linear-v0.7.0 linear-create-lost-at-quit "Linear: after the online session every queued create is in the cache database, unchanged -- "
    [[ "$output" == *"ok: v0.7.0 -> candidate, Linear: after the offline session every queued create is in the cache database, unchanged"* ]]
}

@test "a candidate that loses the held Linear creates as it quits offline fails, though that session listed them" {
    _fails_with linear-v0.7.0 linear-create-lost-at-offline-quit "Linear: after the offline session every queued create is in the cache database, unchanged -- "
    [[ "$output" == *"ok: v0.7.0 -> candidate, Linear: in the offline session every queued create is listed unchanged"* ]]
}

@test "a candidate that keeps the held Linear creates and does not list them with the tracker in reach fails" {
    _fails_with linear-v0.7.0 linear-create-unlisted-online "Linear: with the tracker in reach every queued create is listed unchanged -- "
    [[ "$output" == *"ok: v0.7.0 -> candidate, Linear: after the online session every queued create is in the cache database, unchanged"* ]]
}

@test "a candidate that queues a held Linear create twice fails: at the import, and as it quits with the tracker in reach" {
    _fails_with linear-v0.7.0 add-queued "Linear: in the offline session no queued create was added to the list -- it lists "
    [[ "$output" == *"Linear: after the offline session no queued row was added to the cache database -- 2 before, 3 now"* ]]
    rm -rf "$W/work"
    _fails_with linear-v0.7.0 linear-create-doubled-at-quit "Linear: after the online session no queued row was added to the cache database -- 2 before, 4 now"
}

@test "a candidate that loses a cached Linear ticket fails" {
    _fails_with linear-v0.7.0 lose-ticket "Linear: every ticket is listed with the same summary and status -- "
}

@test "a candidate that gives a held Linear create up as dead fails" {
    _fails_with linear-v0.7.0 dead-on-import "Linear: after the offline session no queued row was given up as dead -- 1 dead row(s)"
}

@test "a candidate that never asks whose Linear API key it has fails: that it holds the creates proves nothing" {
    _fails_with linear-v0.7.0 linear-account-not-asked "candidate online: the build asks Linear whose API key it uses -- no request asked for the viewer"
}

@test "an old build that does not save the Linear API key fails: the row could not show that it is kept" {
    _fails_with linear-v0.7.0 token-not-saved "v0.7.0 saved the Linear API key with its settings -- smatchet_config.json has no API key"
}

@test "a candidate that loses the Linear API key fails" {
    _fails_with linear-v0.7.0 token-lost "[Linear: upgrade from v0.7.0 with a queue] FAIL: candidate online: the build reads the tracker with the token that was saved"
}

@test "Linear creates of a release that names the account are sent, once" {
    # 1.1.0 stands for a later release: the stub's current build, which names the account in what it queues.
    printf 'v1.1.0 2026-12-01T00:00:00Z\nv0.7.0 2026-08-18T00:00:00Z\n' > "$W/published/releases.txt"
    _installer "$W/published/Smatchet-v1.1.0-windows-setup.exe" 1.1.0
    _matrix --only-rows linear-v1.1.0
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"ok: v1.1.0 -> candidate, Linear: each queued create is accepted by Linear once, in order, and nothing else is sent"* ]]
    rm -rf "$W/work"
    _fails_with linear-v1.1.0 linear-known-create-sent-twice "each queued create is accepted by Linear once, in order, and nothing else is sent -- Linear accepted "
    rm -rf "$W/work"
    _fails_with linear-v1.1.0 linear-known-create-also-edits "nothing else is sent -- Linear accepted "
    [[ "$output" == *" of 4 write(s)"* ]]
    rm -rf "$W/work"
    _fails_with linear-v1.1.0 linear-known-create-held "Linear accepts the queued creates and the queue is then empty"
    rm -rf "$W/work"
    # Linear answers a refusal with status 200; a build then gives the row up, and its queue is empty.
    _fails_with linear-v1.1.0 linear-known-create-refused "Linear accepts the queued creates and the queue is then empty"
    rm -rf "$W/work"
    _fails_with linear-v1.1.0 linear-known-create-dead "Linear: after the online session no queued row was given up as dead -- 2 dead row(s)"
}

# ---- going back to an older build and forward again ------------------------------------------------

@test "an older build that sends what the candidate had delivered fails (#3454)" {
    _fails_with delivered-v0.7.0 older-queue-stays "the old build sends no create the candidate had delivered -- "
    [[ "$output" == *"FAIL  back to v0.7.0 after the upgrade delivered its queue"* ]]
}

@test "a candidate that says nothing of the queue in the older cache fails (#3460)" {
    _fails_with queued-v0.6.9 older-queue-not-told "the changes queued during the rollback are listed, or the user is told of the older cache file -- "
    [[ "$output" == *"(it says of older cache files: nothing)"* ]] || { echo "$output"; false; }
    [[ "$output" == *"FAIL  back to v0.6.9, queue there, upgrade again"* ]]
}

@test "a candidate that names the older cache file without its queued creates fails (#3460)" {
    _fails_with queued-v0.7.0 older-queue-unreadable "the changes queued during the rollback are listed, or the user is told of the older cache file -- "
}

@test "a candidate that reports the queue for another file than the older cache fails" {
    _fails_with queued-v0.7.0 older-queue-other-file "the changes queued during the rollback are listed, or the user is told of the older cache file -- "
    # The failure shows what the log said, so that a path spelled in another way is seen at once.
    [[ "$output" == *"(it says of older cache files: "*"/home/[user]/Local/Elsewhere/Smatchet/Smatchet_LocalCache.sqlite: 3)"* ]] || { echo "$output"; false; }
}

@test "a candidate that writes the user's folder name into its log fails (#3612)" {
    _fails_with queued-v0.7.0 user-folder-in-log "the changes queued during the rollback are listed, or the user is told of the older cache file -- "
    [[ "$output" == *"(it says of older cache files: "*"/home/Ann Lee/Local/Programs/Smatchet/Smatchet_LocalCache.sqlite: 3)"* ]] || { echo "$output"; false; }
}

@test "the older cache file is recognised in a log without the user's folder name, and no other file is" {
    "$PY" - "$MATRIX" <<'PY'
import importlib.util, sys
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("upgrade_matrix", sys.argv[1])
matrix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(matrix)
def named(path, line):
    return matrix.name_in_log(path) in matrix._comparable(line)
cache = r"C:\Users\Ann Lee\AppData\Local\Programs\Smatchet\Smatchet_LocalCache.sqlite"
hidden = cache.replace("Ann Lee", "[user]")
for spelled in (hidden, hidden.replace("\\", "/")):
    assert named(cache, "the older cache '%s' holds 3" % spelled), spelled
for other in (cache, hidden.replace("Programs\\", ""), cache.replace("Ann Lee", "Bob")):
    assert not named(cache, "the older cache '%s' holds 3" % other), other
assert named("D:/smatchet/a.sqlite", "the older cache 'D:/smatchet/a.sqlite' holds 3")
assert not named("D:/smatchet/a.sqlite", "the older cache 'D:/[user]/a.sqlite' holds 3")
said = matrix.older_caches_in_log
assert said("x the older cache 'A' cannot be looked at now: private\nthe older cache 'B' holds 3 queued change(s) y") == "A: no count; B: 3"
assert said("a log without one") == "nothing"
PY
}

# ---- the queued field edit -------------------------------------------------------------------------

@test "a build that queues no field edit fails: the row would check nothing of it" {
    _fails_with upgrade-v0.7.0 no-edit-queue "v0.7.0 data: the build queues the edit of UPG-1 -- "
}

@test "an upgrade that loses the queued field edit fails" {
    _fails_with upgrade-v0.7.0 lose-edit "the queued field edit is listed, for the same issue and field -- "
}

@test "an upgrade that changes the value of the queued field edit fails" {
    _fails_with upgrade-v0.7.0 change-edit "every queued row is in the cache database, unchanged -- "
}

@test "an upgrade that takes the queued field edit off the queue without sending it fails" {
    _fails_with upgrade-v0.7.0 edit-not-sent "the tracker receives 2 queued create(s) and the queued field edit and the queue is then empty -- "
}

@test "an upgrade that sends the queued field edit twice fails" {
    _fails_with upgrade-v0.7.0 edit-sent-twice "the queued field edit is sent once, with the value that was queued -- sent 2 time(s)"
}

@test "an upgrade that sends the queued field edit with more than was queued fails" {
    _fails_with upgrade-v0.7.0 edit-differs "the queued field edit is sent once, with the value that was queued -- sent 0 time(s)"
}

@test "a delivered field edit that is queued again at quit, and sent at the next start, fails" {
    _fails_with upgrade-v0.7.0 edit-requeued-at-quit "a second start writes nothing to the tracker but what was queued -- "
}

@test "a delivered field edit that is queued again at quit, and stays queued, fails" {
    _fails_with upgrade-v0.7.0 edit-held-at-quit "after a second start no field edit is queued -- "
}

@test "a build that shows the old summary after it sent the edit fails" {
    _fails_with upgrade-v0.7.0 edit-not-shown "after a second start the edited issue is listed with the new summary -- "
}

@test "a downgraded build that sends the candidate's queued field edit twice fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-sends-newer-edit-twice "the old build did not send the candidate's queued field edit twice -- "
}

@test "an older build that sends the field edit the candidate had delivered fails" {
    _fails_with delivered-v0.7.0 older-edit-stays "the old build's online session writes nothing to the tracker but what was queued -- "
}

@test "a candidate that leaves the queued field edit out of its report of the older cache fails" {
    _fails_with queued-v0.7.0 older-edit-not-counted "the changes queued during the rollback are listed, or the user is told of the older cache file -- "
}

@test "a candidate that sends a field edit it did not list fails" {
    _fails_with queued-v0.6.9 older-edit-sent-unlisted "the candidate sends the field edit once if it listed it, and not otherwise -- it listed 0 and sent 1"
}

# ---- an update taken back: the old build works, and the next update sends nothing again ------------

@test "an older build that sends a create queued after the way back twice fails" {
    _fails_with delivered-v0.6.9 old-rollback-create-twice "a create queued in the old build now is sent once, as before the update -- "
}

@test "an older build that empties the candidate's cache fails, also for a release that is not the newest" {
    _fails_with delivered-v0.6.9 old-empties-newer-cache "the candidate's cache holds what the candidate left in it -- tickets gone: "
}

@test "a candidate that sends a delivered create again when it is installed once more fails" {
    _fails_with delivered-v0.6.9 resends-after-rollback "the candidate sends no create again -- "
}

@test "a candidate that sends a delivered field edit again when it is installed once more fails" {
    _fails_with delivered-v0.6.9 edits-after-rollback "the candidate's online session writes nothing to the tracker but what was queued -- "
}

# ---- what an upgrade must not do to the user's data ------------------------------------------------

@test "an upgrade that loses a cached ticket fails" {
    _fails_with upgrade-v0.7.0 lose-ticket "every ticket is listed with the same summary and status -- the old build's data differs: UPG-1 is gone"
    [[ "$output" == *"every cached ticket is still in the cache database -- the old build's data differs: UPG-1 is gone"* ]]
}

@test "an upgrade that loses a queued create fails" {
    _fails_with upgrade-v0.7.0 lose-queued "every queued create is listed with the same payload -- the old build's data differs"
    [[ "$output" == *"every queued row is in the cache database, unchanged -- "* ]]
}

@test "an upgrade that rewrites a queued payload fails" {
    _fails_with upgrade-v0.7.0 change-payload "every queued row is in the cache database, unchanged -- the old build's data differs: pending_creates#"
}

@test "an upgrade that gives a queued create up as dead fails" {
    _fails_with upgrade-v0.7.0 dead-on-import "no queued row was given up as dead -- 0 dead row(s) before, 1 now"
}

@test "an upgrade that leaves the queue under the old tracker key fails" {
    _fails_with upgrade-v0.7.0 split-keys "the tickets are filed under the queue's tracker key -- "
    [[ "$output" == *"every queued row is filed under one tracker key -- keys: ['Jira', 'Jira@127.0.0.1']"* ]]
}

@test "a replay that sends another request than the old build fails" {
    _fails_with upgrade-v0.7.0 replay-differs "each replayed request equals the one the old build sends -- "
    [[ "$output" == *"added-by-the-new-build"* ]]
}

@test "a replay that sends a queued create twice fails" {
    _fails_with upgrade-v0.7.0 replay-twice "each queued create is sent once -- 2 queued, 4 create request(s) received"
}

@test "a replay that sends a create again while the build quits fails" {
    _fails_with upgrade-v0.7.0 replay-again-at-quit "each queued create is sent once -- 2 queued, 3 create request(s) received"
}

@test "a build that puts delivered creates back as it quits fails: the next start would send them again" {
    _fails_with upgrade-v0.7.0 requeue-at-quit "a second start sends no create again -- 2 create request(s) received"
}

@test "an upgrade that resets the layout fails" {
    _fails_with upgrade-v0.7.0 reset-layout "the build did not reset the layout -- its log says the layout was reset"
    [[ "$output" == *"every docked window is still docked -- "* ]]
    [[ "$output" == *"every pane is listed with the same title and view -- "* ]]
}

@test "an upgrade that loses a saved view fails" {
    _fails_with upgrade-v0.7.0 lose-view "every view is listed with the same name, query and fields -- the old build's data differs: upgrade_matrix_view is gone"
}

@test "an upgrade that binds every pane to one view fails" {
    _fails_with upgrade-v0.7.0 rebind-panes "every pane is listed with the same title and view -- the old build's data differs: main changed from"
}

@test "an upgrade after which the stored query is not the focused view's fails" {
    _fails_with upgrade-v0.7.0 stale-query "the stored query is the query of the focused pane's view -- the setting is 'assignee=currentUser()'"
}

@test "an upgrade that loses a setting fails" {
    _fails_with upgrade-v0.7.0 lose-config "every setting keeps its value -- the old build's data differs: logMinLevel changed from debug to info"
}

@test "a published build whose new pane goes back to its first view gets the view selected again, and the matrix passes" {
    STUB_FAULT=old-pane-goes-back _matrix
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"note: v0.7.0: the new pane went back to its first view; the new view is selected again"* ]] || { echo "$output"; false; }
}

@test "a build whose pane does not take the new view when it is selected either fails" {
    _fails_with upgrade-v0.7.0 pane-never-follows "the new pane shows the new view and \`main\` keeps another view -- not within"
}

@test "a candidate that cannot read the saved tracker token fails: only the first build of a row is handed one" {
    _fails_with upgrade-v0.7.0 token-lost "it answered 0 request(s) of this session, and refused 0 without the user's token"
    [[ "$output" == *"[upgrade from v0.7.0] FAIL: candidate replay: the tracker receives 2 queued create(s)"* ]] || { echo "$output"; false; }
}

@test "a candidate that sends a wrong token fails, and the token is not printed" {
    _fails_with upgrade-v0.7.0 token-garbled "[upgrade from v0.7.0] FAIL: no request was sent without the user's tracker token -- "
    [[ "$output" != *"upgrade-matrix-fixture-token"* ]]
    ! grep -q "upgrade-matrix-fixture-token" "$W/work/upgrade-matrix-report.json"
}

@test "a candidate that drops the saved tracker token as its replay session quits fails, though it lists its cached issues" {
    _fails_with upgrade-v0.7.0 token-lost-at-replay-quit "[upgrade from v0.7.0] FAIL: candidate second start: the build reads the tracker with the token that was saved"
    [[ "$output" == *"[upgrade from v0.7.0] ok: candidate second start: the build syncs the tracker's issues"* ]] || { echo "$output"; false; }
    [[ "$output" == *"[upgrade from v0.7.0] ok: candidate: each queued create is sent once"* ]] || { echo "$output"; false; }
}

@test "a candidate that saves its token for another site as its replay session quits fails" {
    _fails_with upgrade-v0.7.0 token-site-lost-at-replay-quit "[upgrade from v0.7.0] FAIL: candidate second start: the build reads the tracker with the token that was saved"
}

@test "a candidate that drops the saved tracker token at its last quit fails" {
    _fails_with upgrade-v0.7.0 token-lost-at-last-quit "[upgrade from v0.7.0] FAIL: candidate: the last quit left the tracker token in the settings file"
    [[ "$output" == *"[upgrade from v0.7.0] ok: candidate: the last quit left every saved setting as it was"* ]] || { echo "$output"; false; }
}

@test "an older build that loses the token the candidate saved fails the downgrade" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-loses-token "[downgrade to v0.7.0] FAIL: v0.7.0 online: the build syncs the tracker's issues"
}

@test "a row whose first build saves no tracker token fails: it could not show that one is kept" {
    _fails_with every token-not-saved "v0.7.0 saved the tracker token with its settings -- smatchet_config.json has no token"
    [[ "$output" != *"PASS  "* ]]
}

@test "a candidate that saves the token for another site than the one in use fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 token-of-other-site "candidate saved the token for the site in use -- it is saved for 'http://other.invalid'"
}

# _published_after_0_7: v1.1.0 stands for a release after 0.7.0. It uses the token of the variable for one run only.
_published_after_0_7() {
    printf 'v1.1.0 2026-12-01T00:00:00Z\nv0.7.0 2026-08-18T00:00:00Z\n' > "$W/published/releases.txt"
    _installer "$W/published/Smatchet-v1.1.0-windows-setup.exe" 1.1.0
}

@test "a first build that does not save the variable's token gets a stored one, encrypts it, and the older release reads that" {
    _matrix --only-rows upgrade-v0.7.0,downgrade-v0.7.0
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"[downgrade to v0.7.0] ok: candidate keeps the token it was handed for one run out of its settings file"* ]]
    [[ "$output" == *"[downgrade to v0.7.0] ok: candidate saved the tracker token encrypted only"* ]]
    [[ "$output" == *"[downgrade to v0.7.0] ok: v0.7.0 online: the build reads the tracker with the token that was saved"* ]]
    # 0.7.0 saves the variable's token, and is not given a stored one.
    [[ "$output" == *"[upgrade from v0.7.0] ok: v0.7.0 saved the tracker token encrypted only"* ]]
    if [[ "$output" == *"v0.7.0 keeps the token it was handed"* ]]; then false; fi
}

@test "every row passes from a published release that does not save the variable's token, and from one that does" {
    _published_after_0_7
    _matrix --baseline-tag v1.1.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"upgrade-matrix: OK (9 rows)"* ]]
    local row
    for row in "upgrade from v1.1.0" "back to v1.1.0 after the upgrade delivered its queue" "back to v1.1.0, queue there, upgrade again"; do
        [[ "$output" == *"[$row] ok: v1.1.0 keeps the token it was handed for one run out of its settings file"* ]] || { echo "$row: $output"; false; }
        [[ "$output" == *"[$row] ok: v1.1.0 saved the tracker token encrypted only"* ]] || { echo "$row: $output"; false; }
    done
    [[ "$output" == *"[Linear: upgrade from v1.1.0 with a queue] ok: v1.1.0 saved the Linear API key encrypted only"* ]]
    [[ "$output" == *"[upgrade from v0.7.0] ok: v0.7.0 saved the tracker token with its settings"* ]]
}

@test "a candidate that stores the token it was handed for one run fails (#3600)" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 token-of-variable-saved "[downgrade to v0.7.0] FAIL: candidate keeps the token it was handed for one run out of its settings file -- smatchet_config.json has a token"
}

@test "a build that leaves a stored token in plain fails: whether the older release reads the encrypted one would stay unseen" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 token-left-plain "[downgrade to v0.7.0] FAIL: candidate saved the tracker token encrypted only -- smatchet_config.json holds it in plain"
    rm -rf "$W/work"
    _published_after_0_7
    _fails_with linear-v1.1.0 token-left-plain "FAIL: v1.1.0 saved the Linear API key encrypted only -- smatchet_config.json holds it in plain"
}

@test "a first build that loses the stored token fails, in a release and in the candidate, for Jira and for Linear" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 token-lost-at-sync-quit "[downgrade to v0.7.0] FAIL: candidate saved the tracker token with its settings -- smatchet_config.json has no token"
    [[ "$output" == *"[downgrade to v0.7.0] ok: candidate keeps the token it was handed for one run out of its settings file"* ]] || { echo "$output"; false; }
    rm -rf "$W/work"
    # Its second session delivers the control create, so the same fault hits the quit of that one.
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 token-lost-at-replay-quit "[downgrade to v0.7.0] FAIL: candidate data saved the tracker token with its settings -- smatchet_config.json has no token"
    rm -rf "$W/work"
    _published_after_0_7
    _fails_with upgrade-v1.1.0 token-lost-at-sync-quit "[upgrade from v1.1.0] FAIL: v1.1.0 saved the tracker token with its settings -- smatchet_config.json has no token"
    rm -rf "$W/work"
    _fails_with linear-v1.1.0 token-not-saved "FAIL: v1.1.0 saved the Linear API key with its settings -- smatchet_config.json has no API key"
}

@test "a first build that sends a wrong token in place of the stored one fails, in its first session too" {
    _published_after_0_7
    _fails_with upgrade-v1.1.0 token-garbled "[upgrade from v1.1.0] FAIL: no request was sent without the user's tracker token -- "
    [[ "$output" == *"[upgrade from v1.1.0] FAIL: v1.1.0 sync: the build syncs the tracker's issues"* ]] || { echo "$output"; false; }
    if [[ "$output" == *"upgrade-matrix-fixture-token"* ]]; then false; fi
}

@test "a build that does not exit with code 0 fails, whatever else it got right" {
    _fails_with upgrade-v0.7.0 exit-nonzero "the build exits with code 0 -- the build exited with code 3"
    [[ "$output" == *"did not run to its end"* ]]
}

@test "a build that cannot queue the data fails: no data is not a pass" {
    _fails_with every no-queue "sync: ticket.create -- required step 'ticket.create' failed"
    [[ "$output" != *"PASS  "* ]]
}

@test "a build with a draft command the data set does not use fails" {
    _fails_with upgrade-v0.7.0 draft-command-unknown "no draft command the data set leaves out -- this build has the draft commands draft.discard and the data set uses draft.list, draft.save"
}

@test "a candidate that lost the draft commands fails: comparing no drafts proves nothing" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-commands-gone "candidate: the build has the commands that keep a draft -- without them no row carries a draft"
}

@test "a build that can save a draft and not list it fails: nothing could be compared" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-save-only "no draft command the data set leaves out -- this build has the draft commands draft.save and"
}

@test "a build that says it saved a draft and keeps none fails: no data is not a pass" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-not-kept "candidate data: the build lists the draft it keeps -- it lists {}"
}

@test "an upgrade that loses a kept draft fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-lost "candidate -> v0.7.0 -> candidate: every draft is listed with the same size -- the old build's data differs: quickcreate.summary / popup is gone"
    [[ "$output" == *"every draft is in the drafts file with the same text -- the old build's data differs: quickcreate.summary / popup is gone"* ]]
}

@test "an upgrade that changes the text of a kept draft and not its size fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-changed "candidate -> v0.7.0 -> candidate: every draft is in the drafts file with the same text -- the old build's data differs: quickcreate.description / popup changed from"
    [[ "$output" != *"FAIL: candidate -> v0.7.0 -> candidate: every draft is listed with the same size"* ]]
}

@test "a downgrade after which the candidate's drafts are gone fails, though the file is still there" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-empties-drafts "candidate -> v0.7.0: every draft is in the drafts file with the same text -- the candidate's data differs: quickcreate.description / popup is gone"
    [[ "$output" != *"FAIL: candidate -> v0.7.0: no user-data file is gone"* ]]
}

@test "a candidate that drops the kept drafts as its last session quits fails: no session follows" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 draft-lost-at-last-quit "candidate again: the last quit left every draft in the drafts file with the same text -- the last session's data differs: quickcreate.description / popup is gone"
}

@test "an upgrade that adds a queued create fails" {
    _fails_with upgrade-v0.7.0 add-queued "no queued create was added -- 2 before, 3 now"
}

@test "an upgrade that changes the layout version stamp fails" {
    _fails_with upgrade-v0.7.0 stamp-changed "the layout version stamp is unchanged -- was 10, is 11"
}

@test "an upgrade that moves the focus to another pane fails" {
    _fails_with upgrade-v0.7.0 focus-changed "the same pane has the focus -- was 'pane_2', is 'main'"
}

@test "an upgrade that deletes a user-data file fails" {
    _fails_with upgrade-v0.7.0 lose-user-file "no user-data file is gone -- gone: ['smatchet_field_catalog_cache.json']"
}

@test "an upgrade whose build writes no log fails: the layout check needs it" {
    _fails_with upgrade-v0.7.0 no-log "the build wrote its log -- the log is empty or missing"
}

@test "a replay that sends the queued creates in another order fails" {
    _fails_with upgrade-v0.7.0 replay-reversed "the creates are sent in the order they were queued -- sent: "
}

@test "a candidate installer that rewrites the Lua hooks around the user's edit fails" {
    _fails_with upgrade-v0.6.9 hooks-rewritten-around-edit "the upgrade left Scripts/SmatchetHooks.lua as the user had it -- the installer changed the file around the edit"
}

@test "a candidate that rewrites the Lua hooks while it runs fails" {
    _fails_with upgrade-v0.7.0,upgrade-v0.6.9,downgrade-v0.7.0 hooks-rewritten-at-start "the candidate left Scripts/SmatchetHooks.lua as the user had it -- the file changed while the candidate ran"
    [[ "$output" == *"FAIL: candidate -> v0.7.0 -> candidate: the candidate left Scripts/SmatchetHooks.lua as it found it -- the file changed while the candidate ran"* ]]
}

@test "a candidate installer that replaces the user's Lua hooks fails" {
    _fails_with upgrade-v0.7.0,upgrade-v0.6.9,downgrade-v0.7.0 hooks-overwritten "the upgrade kept the user's edit to Scripts/SmatchetHooks.lua -- the installer replaced the file"
    # On the way back too: the candidate installed again over its own edited script.
    [[ "$output" == *"FAIL: candidate -> v0.7.0 -> candidate: the candidate's installer left Scripts/SmatchetHooks.lua as it found it -- the installer changed or removed the file"* ]]
}

@test "a candidate installer that installs nothing fails" {
    _fails_with upgrade-v0.7.0 install-noop "the candidate replaced Smatchet.exe -- the exe is the old one"
}

# ---- the uninstaller, the downgrade ---------------------------------------------------------------

@test "an uninstaller that deletes user data fails" {
    _fails_with upgrade-v0.7.0 uninstall-deletes-user-data "every user-data file is left untouched -- the user's data differs: "
}

@test "an uninstaller that leaves the program fails" {
    _fails_with upgrade-v0.7.0 uninstall-leaves-exe "Smatchet.exe and unins000.exe are gone -- still on disk"
    [[ "$output" == *"no installed program file is left -- left: ['Smatchet.exe']"* ]]
}

@test "an uninstaller that leaves the Start Menu shortcut fails" {
    # The whole matrix: what is left at the end depends on which rows ran before.
    _fails_with every uninstall-leaves-shortcut "the Start Menu shortcut is gone -- "
    [[ "$output" == *"the machine is clean before the row -- a previous install left: "*"Smatchet.lnk"* ]]
    # The clean-up after the last row has no row to judge its uninstall: a shortcut it leaves is residue, and
    # the run fails on it. It is then removed.
    [[ "$output" == *"could not clean up after the last row: "*"Smatchet.lnk"* ]]
    [ ! -e "$APPDATA/Microsoft/Windows/Start Menu/Programs/Smatchet.lnk" ]
}

@test "an uninstaller still running when the wait for it runs out fails, and no row installs over it" {
    _fails_with upgrade-v0.7.0,upgrade-v0.6.9 uninstall-never-ends "v0.7.0 -> candidate: the uninstaller ended -- its second phase was still running when the wait for it ran out"
    # The next row must not install while it runs: it stops at its first check.
    [[ "$output" == *"the machine is clean before the row -- a previous install left: an uninstaller that is still running"* ]]
    [[ "$output" != *"[upgrade from v0.6.9] ok: v0.6.9 installs"* ]]
}

@test "an uninstaller that removes everything and exits with an error code fails" {
    _fails_with upgrade-v0.7.0 uninstall-exits-nonzero "v0.7.0 -> candidate: the uninstaller exits with code 0 -- it exited with code 3"
}

@test "an uninstaller whose second phase ends a little late is waited for, and every row passes" {
    STUB_FAULT=uninstall-ends-late _matrix
    [ "$status" -eq 0 ]
    [[ "$output" == *"upgrade-matrix: OK"* ]]
    [[ "$output" == *"ok: v0.7.0 -> candidate: the uninstaller ended"* ]]
}

@test "an uninstaller that stays registered fails" {
    _fails_with upgrade-v0.7.0 uninstall-leaves-registration "the uninstall registration is gone -- it is still there"
}

@test "an uninstaller that deletes the Lua scripts fails: every script, after a release that never listed them for removal" {
    _fails_with upgrade-v0.7.0 uninstall-deletes-scripts "v0.7.0 -> candidate: the Lua scripts are left untouched -- the user's data differs: Scripts/SmatchetExtras.lua is gone (was 91ef78bb70e7a63c07d9ec7cc3086488aaa71cecd7ca62159dc84dd7f419c4a0); Scripts/SmatchetHooks.lua is gone"
}

@test "an uninstaller that deletes the Lua scripts fails after 0.6.9 too: every script, the ones 0.6.9 installed included" {
    _fails_with upgrade-v0.6.9 uninstall-deletes-scripts "v0.6.9 -> candidate: the Lua scripts are left untouched -- the user's data differs: Scripts/SmatchetExtras.lua is gone (was 91ef78bb70e7a63c07d9ec7cc3086488aaa71cecd7ca62159dc84dd7f419c4a0); Scripts/SmatchetHooks.lua is gone"
}

@test "an uninstaller that deletes only the scripts the uninstall log of 0.6.9 names fails (#3449)" {
    _fails_with upgrade-v0.7.0,upgrade-v0.6.9 uninstall-deletes-logged-scripts "v0.6.9 -> candidate: the Lua scripts are left untouched -- the user's data differs: Scripts/SmatchetHooks.lua is gone"
    [[ "$output" == *"PASS  upgrade from v0.7.0"* ]]
    [[ "$output" == *"FAIL  upgrade from v0.6.9"* ]]
}

@test "a published release with the uninstaller of #3449 is accepted as the stand-in candidate, and only there" {
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 0.7.0
    _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --min-releases 1 --candidate-is-published
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"v0.6.9 -> candidate: the uninstaller removed ['Scripts/SmatchetHooks.lua'], a known defect of that published release (#3449)"* ]]
    # The same installer, not declared as a published stand-in, is held to what a new release must do.
    rm -rf "$W/work"
    _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --min-releases 1
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAIL: v0.6.9 -> candidate: an uninstall that cannot protect a script exits with an error -- it exited with code 0"* ]]
}

@test "an uninstaller that goes on while another program holds a Lua script fails" {
    _fails_with upgrade-v0.7.0 uninstall-ignores-held-script "v0.7.0 -> candidate: an uninstall that cannot protect a script exits with an error -- it exited with code 0"
    [[ "$output" == *"FAIL: v0.7.0 -> candidate: the refused uninstall removed and changed nothing -- gone or changed: "* ]]
}

@test "an uninstaller that refuses after it has removed a file fails" {
    _fails_with upgrade-v0.6.9 refused-uninstall-removes "v0.6.9 -> candidate: the refused uninstall removed and changed nothing -- gone or changed: ['payload.dll']"
}

@test "an uninstaller that refuses after it has removed its registration fails" {
    _fails_with upgrade-v0.7.0 refused-uninstall-unregisters "v0.7.0 -> candidate: Smatchet can still be uninstalled after the refusal -- the registration or unins000.exe is gone"
}

@test "an uninstaller that refuses and never ends fails" {
    _fails_with upgrade-v0.7.0 refused-uninstall-never-ends "v0.7.0 -> candidate: the refused uninstall ended -- it is still running"
}

@test "a later published release standing in as the candidate must keep the scripts: the exemption is v0.7.0's" {
    _installer "$W/published/Smatchet-v1.0.0-windows-setup.exe" 1.0.0
    printf 'v1.0.0 2026-12-01T00:00:00Z\nv0.7.0 2026-08-18T00:00:00Z\nv0.6.9 2026-08-05T00:00:00Z\n' > "$W/published/releases.txt"
    STUB_FAULT=uninstall-deletes-logged-scripts _matrix --candidate-tag v1.0.0 --candidate-is-published
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"ok: v0.6.9 -> candidate: an uninstall that cannot protect a script exits with an error"* ]]
    [[ "$output" == *"FAIL: v0.6.9 -> candidate: the Lua scripts are left untouched -- the user's data differs: Scripts/SmatchetHooks.lua is gone"* ]]
}

@test "a user-data file that cannot be read fails the row: a snapshot with a hole proves nothing" {
    _fails_with upgrade-v0.7.0 dangling-user-file "cannot read"
}

@test "an uninstaller that deletes the cache an old build kept beside the program fails" {
    _fails_with upgrade-v0.7.0 uninstall-deletes-legacy-cache "files the app wrote beside the program are left untouched -- the user's data differs: Smatchet_LocalCache.sqlite is gone"
}

@test "a downgrade after which a saved view is gone fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-drops-view "candidate -> v0.7.0: every view is listed with the same name, query and fields -- the candidate's data differs: upgrade_matrix_view is gone"
}

@test "a setting the older release never had is noted, not counted as lost, on the way back to it" {
    _matrix
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"note: v0.7.0 does not have the candidate's setting(s) bareDurationIsHours"* ]] || { echo "$output"; false; }
    [[ "$output" == *"PASS  downgrade to v0.7.0"* ]]
}

@test "a downgrade after which the older release no longer reports a setting it has fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-forgets-setting "candidate -> v0.7.0: every setting keeps its value -- the candidate's data differs: logMinLevel is gone (was debug)"
}

@test "a downgrade that drops a setting only the candidate has fails once the candidate is back" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-drops-newer-setting "candidate -> v0.7.0 -> candidate: every setting keeps its value -- the old build's data differs: bareDurationIsHours changed from true to false"
    [[ "$output" == *"candidate -> v0.7.0: every setting the candidate saved is still in the settings file -- gone: bare_duration_is_hours"* ]] || { echo "$output"; false; }
}

@test "a downgrade that deletes the candidate's cache database fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-deletes-cache "candidate -> v0.7.0: the candidate's cache database is still there -- "
}

@test "a downgraded build that sends the candidate's queue as another request fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-sends-queue-changed "a create the old build sends equals the one the candidate sends -- "
    [[ "$output" == *"FAIL  downgrade to v0.7.0"* ]]
}

@test "a downgrade after which the candidate's queued creates are gone fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-destroys-queue "candidate -> v0.7.0: every queued row the old build did not send is in the candidate's cache database, unchanged -- the candidate's data differs"
    [[ "$output" == *"FAIL  downgrade to v0.7.0"* ]]
}

# ---- a published release's known defect is accepted for that release only --------------------------

@test "a published release that ends as it is known to (std::terminate on exit, offline) does not fail the candidate" {
    STUB_FAULT=known-exit-crash _matrix
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"v0.7.0 offline: the build exits with code 0, or as this published release is known to (#2282)"* ]]
    [[ "$output" == *"note: v0.7.0 offline ended with exit code 9, a known defect of that release"* ]]
}

@test "a candidate that ends the same way fails: the known defect is not the candidate's" {
    _fails_with upgrade-v0.7.0 candidate-exit-crash "candidate offline: the build exits with code 0 -- the build exited with code 9"
}

@test "a published release that ends that way with the tracker in reach fails: the defect is known offline only" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-exit-crash-online "v0.7.0 online: the build exits with code 0 -- the build exited with code 9"
}

@test "a published release that dies before it is asked to quit fails, whatever its exit code" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-dies-idle-offline "v0.7.0 offline: the build exits with code 0 -- the build exited with code 9"
}

@test "a published release that ends with another exit code fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-exit-other "v0.7.0 offline: the build exits with code 0 -- the build exited with code 5"
}

@test "a published installer standing in as the candidate has its known defect only when declared, and only if it is published" {
    _installer "$W/candidate/Smatchet-candidate-windows-setup.exe" 0.7.0
    STUB_FAULT=known-exit-crash _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --min-releases 1
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"candidate offline: the build exits with code 0 -- the build exited with code 9"* ]]
    STUB_FAULT=known-exit-crash _matrix --candidate-tag v0.7.0 --candidate-version 0.7.0 --baseline-tag v0.6.9 --min-releases 1 \
        --candidate-is-published --work "$W/work2"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"candidate offline: the build exits with code 0, or as this published release is known to (#2282)"* ]]
    _matrix --candidate-tag v0.9.0 --candidate-is-published --work "$W/work3"
    [ "$status" -ne 0 ]
    [[ "$output" == *"--candidate-is-published, but 'v0.9.0' is not a published release"* ]]
    _matrix --candidate-tag v0.7.0 --candidate-is-published --expect-latest --work "$W/work4"
    [ "$status" -eq 2 ]
}

# ---- a row that cannot run is a failure, never a skip ---------------------------------------------

@test "an old release whose installer fails is a failed row, and the other rows still run" {
    STUB_FAULT=install-fails STUB_FAULT_VERSION=0.6.9 _matrix
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"v0.6.9 installs -- the installer exited with code 3"* ]]
    [[ "$output" == *"FAIL  upgrade from v0.6.9"*"did not run to its end"* ]]
    [[ "$output" == *"PASS  upgrade from v0.7.0"* ]]
}

@test "a published release that cannot be downloaded fails the run" {
    rm "$W/published/Smatchet-v0.6.9-windows-setup.exe"
    _matrix
    [ "$status" -ne 0 ]
    [[ "$output" == *"cannot download the installer of v0.6.9"* ]]
    [[ "$output" != *"upgrade-matrix: OK"* ]]
}

@test "an empty release list fails the run" {
    : > "$W/published/releases.txt"
    _matrix
    [ "$status" -ne 0 ]
    [[ "$output" == *"no published release"* ]]
}

@test "a release list shorter than the releases known to exist fails: a short list is not the matrix" {
    printf 'v0.7.0 2026-08-18T00:00:00Z\n' > "$W/published/releases.txt"
    _matrix --expect-latest
    [ "$status" -ne 0 ]
    [[ "$output" == *"only 1 published release(s) to upgrade from (v0.7.0); at least 2 are required"* ]]
    [[ "$output" != *"upgrade-matrix: OK"* ]]
}

@test "a candidate that writes something else to the tracker while it replays fails" {
    _fails_with upgrade-v0.7.0 replay-also-edits "the replay writes nothing to the tracker but what was queued -- 1 other request(s): [\"PUT /rest/api/3/issue/UM-1 -> 404\"]"
}

@test "a candidate that writes to the tracker on a later start, with nothing queued, fails" {
    _fails_with upgrade-v0.7.0 edit-at-second-start "a second start writes nothing to the tracker but what was queued -- "
}

@test "a candidate that empties the saved views as its first session quits fails, though every file is still there" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 views-emptied-at-offline-quit "candidate: after the offline session quit: every view is still listed with the same name, query and fields -- the last session's data differs: "
    [[ "$output" == *"upgrade_matrix_view is gone"* ]]
    [[ "$output" != *"FAIL: v0.7.0 -> candidate: no user-data file is gone"* ]]
    # Reported where it happened, once: the second start is compared with the replay session.
    [[ "$output" != *"FAIL: candidate: after the replay session quit"* ]]
    # The downgrade row's last install of the candidate is held to the same check.
    [[ "$output" == *"FAIL: candidate again: after the offline session quit: every view is still listed"* ]]
}

@test "a candidate that saves every pane on one view, and moves the focus, as its first session quits fails" {
    _fails_with upgrade-v0.7.0 panes-rebound-at-offline-quit "candidate: after the offline session quit: every pane is still listed with the same title and view -- the last session's data differs: "
    [[ "$output" == *"FAIL: candidate: after the offline session quit: the same pane still has the focus -- was "* ]]
}

@test "a candidate that empties the saved views as its replay session quits fails" {
    _fails_with upgrade-v0.7.0 views-emptied-at-replay-quit "candidate: after the replay session quit: every view is still listed with the same name, query and fields -- the last session's data differs: "
    [[ "$output" != *"FAIL: candidate: after the offline session quit"* ]]
}

@test "a candidate that saves a setting back at its default as its first session quits fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 settings-reset-at-offline-quit "candidate: after the offline session quit: every setting still keeps its value -- the last session's data differs: logMinLevel changed from debug to info"
    [[ "$output" != *"FAIL: candidate: after the replay session quit"* ]]
    [[ "$output" == *"FAIL: candidate again: after the offline session quit: every setting still keeps its value"* ]]
}

@test "a candidate that saves a setting back at its default as its replay session quits fails" {
    _fails_with upgrade-v0.7.0 settings-reset-at-replay-quit "candidate: after the replay session quit: every setting still keeps its value -- the last session's data differs: logMinLevel changed from debug to info"
    [[ "$output" != *"FAIL: candidate: after the offline session quit"* ]]
}

@test "a candidate that drops its cached tickets as its last session quits fails: the cache is read" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 tickets-dropped-at-last-quit "candidate: the last quit left every listed ticket in the cache, with its summary and status -- the last session's data differs: "
    [[ "$output" == *"FAIL: candidate again: the last quit left every listed ticket in the cache, with its summary and status"* ]]
    # Every file is still there and nothing is queued: only the tickets are gone.
    [[ "$output" != *"FAIL: candidate: the last quit left no row queued"* ]]
    [[ "$output" != *"FAIL: candidate: after the"* ]]
}

@test "a candidate that keeps the ticket ids and drops what it cached of them as its last session quits fails" {
    _fails_with upgrade-v0.7.0 ticket-fields-dropped-at-last-quit "candidate: the last quit left every listed ticket in the cache, with its summary and status -- the last session's data differs: "
}

@test "a candidate that leaves cached tickets under two keys as its last session quits fails" {
    _fails_with upgrade-v0.7.0 second-key-at-last-quit "candidate: after the last quit the cached tickets are under the key they were under -- they are under ["
}

@test "a candidate that moves every cached ticket to another key as its last session quits fails" {
    _fails_with upgrade-v0.7.0 rekeyed-at-last-quit "candidate: after the last quit the cached tickets are under the key they were under -- they are under ['Jira@stale'], and were under ["
    # Ids, summaries and statuses are all still there: only the key says the build cannot read them.
    [[ "$output" != *"FAIL: candidate: the last quit left every listed ticket in the cache"* ]]
}

@test "a candidate that saves a setting back at its default as its last session quits fails: the settings file is read" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 settings-reset-at-last-quit "candidate: the last quit left every saved setting as it was -- the last session's data differs: log_min_level changed from debug to info"
    [[ "$output" == *"FAIL: candidate again: the last quit left every saved setting as it was"* ]]
    [[ "$output" != *"FAIL: candidate: after the"* ]]
    # The secret the build encrypts anew at each save differs in every run and is not a difference.
    [[ "$output" != *"token_enc"* ]]
}

@test "a published installer after 0.6.9 that replaces the user's Lua hooks on the way back fails the downgrade" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-installer-resets-hooks "candidate -> v0.7.0: Scripts/SmatchetHooks.lua is as the user had it -- the old installer or the old build changed the file"
    # The candidate's own installer is then held to the file as it found it, and that it did leave alone.
    [[ "$output" != *"FAIL: candidate -> v0.7.0 -> candidate: the candidate's installer left Scripts/SmatchetHooks.lua"* ]]
}

@test "a candidate that empties the saved views as its last session quits fails: the disk is read, no session follows" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 views-emptied-at-last-quit "candidate: the last quit left smatchet_views.json as it was -- "
    [[ "$output" == *"FAIL: candidate again: the last quit left smatchet_views.json as it was"* ]]
    [[ "$output" != *"FAIL: candidate: the last quit left smatchet_panes.json as it was"* ]]
    [[ "$output" != *"FAIL: candidate: after the"* ]]
}

@test "a candidate that saves every pane on one view as its last session quits fails" {
    _fails_with upgrade-v0.7.0 panes-rebound-at-last-quit "candidate: the last quit left smatchet_panes.json as it was -- "
    [[ "$output" != *"FAIL: candidate: the last quit left smatchet_views.json as it was"* ]]
    [[ "$output" != *"FAIL: candidate: after the"* ]]
}

@test "a candidate that puts a delivered create back in the queue as its last session quits fails" {
    _fails_with upgrade-v0.7.0 requeue-at-last-quit "candidate: the last quit left no row queued -- 1 row(s) in the cache: "
    [[ "$output" != *"FAIL: candidate: after a second start no create is queued"* ]]
}

@test "a release that writes to the tracker in its online session after a downgrade fails" {
    _fails_with upgrade-v0.7.0,downgrade-v0.7.0 old-edits-online "candidate -> v0.7.0: the old build's online session writes nothing to the tracker but what was queued -- 1 other request(s): "
}

@test "a candidate installer that an older installer changed on disk fails: the rows are not about that file" {
    # shellcheck disable=SC2016
    printf '#!/bin/sh\n"%s" "%s" install --version 0.6.9 "$@" || exit $?\nprintf "# touched\\n" >> "%s"\n' "$PY" "$STUB" "$CANDIDATE" \
        > "$W/published/Smatchet-v0.6.9-windows-setup.exe"
    _matrix
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"the candidate: the installer is the file the run began with -- Smatchet-candidate-windows-setup.exe changed on disk during the run, or is gone"* ]] || { echo "$output"; false; }
    [[ "$output" == *"the candidate installer changed on disk during the run"* ]]
    [[ "$output" == *"upgrade-matrix: FAILED"* ]]
}

@test "a candidate installer changed after its last install fails, though every row passed" {
    # The candidate is installed fourteen times (two upgrades, twice in the downgrade row, four times per release
    # in the rollback rows, once per release on Linear); it changes itself after the fourteenth.
    # shellcheck disable=SC2016
    printf '#!/bin/sh\n"%s" "%s" install --version 1.0.0 "$@" || exit $?\necho x >> "%s"\n[ "$(wc -l < "%s")" -lt 14 ] || printf "# touched\\n" >> "$0"\n' \
        "$PY" "$STUB" "$W/installs" "$W/installs" > "$CANDIDATE"
    _matrix
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" != *"FAIL  "* ]] || { echo "$output"; false; }
    [[ "$output" == *"PASS  downgrade to v0.7.0"* ]]
    [[ "$output" == *"the candidate installer changed on disk during the run"* ]]
    [[ "$output" == *"upgrade-matrix: FAILED"* ]]
    grep -q '"candidate_unchanged": false' "$W/work/upgrade-matrix-report.json"
}

@test "a candidate installer changed by the release it is downgraded to fails before it is installed again" {
    # v0.7.0 leaves the file alone on a clean machine (its upgrade row) and touches it when it installs over the candidate.
    # shellcheck disable=SC2016
    printf '#!/bin/sh\n[ ! -e "$LOCALAPPDATA/Programs/Smatchet/Smatchet.exe" ] || printf "# touched\\n" >> "%s"\nexec "%s" "%s" install --version 0.7.0 "$@"\n' \
        "$CANDIDATE" "$PY" "$STUB" > "$W/published/Smatchet-v0.7.0-windows-setup.exe"
    _matrix
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"PASS  upgrade from v0.7.0"* ]] || { echo "$output"; false; }
    [[ "$output" == *"the candidate again: the installer is the file the run began with -- "* ]] || { echo "$output"; false; }
}

@test "the report names the candidate installer by its SHA-256" {
    _matrix
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    want="$(sha256sum "$CANDIDATE" | cut -d' ' -f1)"
    [[ "$output" == *"sha256 $want"* ]]
    grep -q "\"candidate_sha256\": \"$want\"" "$W/work/upgrade-matrix-report.json"
    grep -q '"candidate_unchanged": true' "$W/work/upgrade-matrix-report.json"
}

@test "a release without the Lua hooks script fails unless it is listed as one" {
    # The stub's 0.6.9 installer ships the script; removing it from the installed tree is a release that lost it.
    # shellcheck disable=SC2016
    printf '#!/bin/sh\n"%s" "%s" install --version 0.6.9 "$@" || exit $?\nrm -f "$LOCALAPPDATA/Programs/Smatchet/Scripts/SmatchetHooks.lua"\n' "$PY" "$STUB" > "$W/published/Smatchet-v0.6.9-windows-setup.exe"
    _matrix
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"v0.6.9 ships Scripts/SmatchetHooks.lua, or is listed as a release without it -- the script is missing"* ]]
}

@test "a release list without the committed baseline release fails: a short list is not the matrix" {
    _matrix --baseline-tag v0.8.0
    [ "$status" -ne 0 ]
    [[ "$output" == *"the baseline release v0.8.0 is not among the releases to upgrade from (v0.7.0, v0.6.9)"* ]]
    _matrix --baseline-tag v0.6.9 --expect-latest
    [ "$status" -ne 0 ]
    [[ "$output" == *"the newest published release is v0.7.0, but the approved-changes baseline is v0.6.9"* ]]
}

@test "a run that leaves a row out never succeeds, and its report says it is partial" {
    _matrix --only-rows upgrade-v0.7.0,queued-v0.6.9
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"upgrade-matrix: PARTIAL (2 of 9 rows)."* ]]
    [[ "$output" != *"upgrade-matrix: OK"* ]]
    "$PY" - "$W/work/upgrade-matrix-report.json" <<'PY'
import json, sys
report = json.load(open(sys.argv[1]))
assert report["partial"] is True and report["ok"] is False, report
assert [(row["name"], row["ok"]) for row in report["rows"]] == [
    ("upgrade from v0.7.0", True), ("back to v0.6.9, queue there, upgrade again", True)], report["rows"]
PY
}

@test "a row name that is not in the matrix is refused, and so is a downgrade without the upgrade row it reads" {
    _matrix --only-rows upgrade-v0.7.0,upgrade-v0.5.0
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"--only-rows names 'upgrade-v0.5.0'; the rows of this run are upgrade-v0.7.0, upgrade-v0.6.9, downgrade-v0.7.0, "* ]]
    rm -rf "$W/work"
    _matrix --only-rows ""
    [ "$status" -eq 1 ]
    [[ "$output" == *"--only-rows names ''; the rows of this run are"* ]]
    rm -rf "$W/work"
    _matrix --only-rows downgrade-v0.7.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"--only-rows: downgrade-v0.7.0 needs upgrade-v0.7.0"* ]]
    [[ "$output" != *"upgrade-matrix: OK"* ]]
}

@test "the candidate's own tag is left out, and --releases bounds the rows" {
    _matrix --candidate-tag v0.7.0 --baseline-tag v0.6.9 --releases 1 --min-releases 1
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"upgrading from v0.6.9; downgrading to v0.6.9"* ]]
    [[ "$output" == *"upgrade-matrix: OK (5 rows)"* ]]
    [[ "$output" != *"upgrade from v0.7.0"* ]]
    # On the way back 0.6.9's installer replaces the edited hooks script; that is said, and fails nothing.
    [[ "$output" == *"note: v0.6.9 replaced or removed Scripts/SmatchetHooks.lua; an installer up to 0.6.9 does"* ]]
}

@test "a candidate that reports another version than the one being released fails" {
    _matrix --candidate-version 2.0.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"the registration names version 2.0.0 -- it names '1.0.0'"* ]]
    [[ "$output" == *"candidate reports version 2.0.0 -- it reports '1.0.0'"* ]]
}

@test "bad usage is refused before anything is installed or removed" {
    mkdir -p "$LOCALAPPDATA/Smatchet" && echo keep > "$LOCALAPPDATA/Smatchet/smatchet_config.json"
    run "$PY" "$MATRIX" run --candidate-installer "$CANDIDATE" --repo o/r --work "$W/work" --releases 3 --min-releases 2
    [ "$status" -eq 2 ]
    [[ "$output" == *"--disposable-machine"* ]]
    [ "$(cat "$LOCALAPPDATA/Smatchet/smatchet_config.json")" = "keep" ]
    _matrix --releases 0
    [ "$status" -eq 2 ]
    _matrix --min-releases 4
    [ "$status" -eq 2 ]
    mkdir -p "$W/used" && touch "$W/used/file"
    _matrix --work "$W/used"
    [ "$status" -eq 2 ]
    _matrix --candidate-installer "$W/missing-setup.exe"
    [ "$status" -eq 1 ]
    [ "$(cat "$LOCALAPPDATA/Smatchet/smatchet_config.json")" = "keep" ]
    run "$PY" "$MATRIX" run --repo o/r
    [ "$status" -eq 2 ]
}

# ---- the recording tracker ------------------------------------------------------------------------

@test "the recording tracker refuses other credentials, records every request, and is out of reach when down" {
    "$PY" - "$REPO_ROOT/scripts/publish/lib/recording_jira.py" "$W/requests.jsonl" <<'PY'
import base64, importlib.util, json, sys, urllib.error, urllib.request
spec = importlib.util.spec_from_file_location("recording_jira", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
tracker = module.RecordingJira(sys.argv[2])
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

def call(method, path, body=None, token="upgrade-matrix-fixture-token"):
    auth = base64.b64encode(("fixture@example.invalid:" + token).encode()).decode()
    request = urllib.request.Request(tracker.url + path, method=method, headers={"Authorization": "Basic " + auth},
                                     data=None if body is None else json.dumps(body).encode())
    try:
        with opener.open(request, timeout=5) as response:
            return response.status, json.loads(response.read() or b"null")
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())

assert call("GET", "/rest/api/3/myself")[0] == 200
assert call("GET", "/rest/api/3/myself", token="another")[0] == 401
status, found = call("GET", "/rest/api/3/search/jql?jql=project%20%3D%20UPG&maxResults=100")
assert status == 200 and found["isLast"] is True and [i["key"] for i in found["issues"]] == ["UPG-1", "UPG-2", "UPG-3"]
assert [i["key"] for i in call("GET", "/rest/api/3/search/jql?jql=key%20in%20(%22UPG-2%22%2C%22UPG-9%22)")[1]["issues"]] == ["UPG-2"]
assert call("GET", "/rest/api/3/search/jql?jql=parent%20in%20(%22UPG-1%22)")[1]["issues"] == []
assert [f["id"] for f in call("GET", "/rest/api/3/field")[1]] == ["summary"] and call("GET", "/rest/api/3/no-such-route")[0] == 404
mark = tracker.mark()
assert call("POST", "/rest/api/3/issue", {"fields": {"project": {"key": "UPG"}}})[0] == 400
status, made = call("POST", "/rest/api/3/issue", {"fields": {"project": {"key": "UPG"}, "summary": "one"}})
assert status == 201 and made["key"] == "UPG-4" and tracker.issue_keys()[-1] == "UPG-4"
sent = tracker.creates_since(mark)
assert len(sent) == 1 and module.summary_of(sent[0]) == "one"
assert module.comparable(sent[0])["body"]["fields"] == {"project": {"key": "UPG"}, "summary": "<summary>"}
tracker.down()
try:
    call("GET", "/rest/api/3/myself")
    raise SystemExit("the tracker answered while down")
except urllib.error.URLError:
    pass
tracker.up()
assert call("GET", "/rest/api/3/issue/UPG-4")[1]["fields"]["summary"] == "one"
# An edit: of the summary only, of an issue there is, and the issue's `updated` moves on with each.
before = call("GET", "/rest/api/3/issue/UPG-1")[1]["fields"]
assert call("GET", "/rest/api/3/issue/UPG-1/editmeta")[1]["fields"]["summary"]["operations"] == ["set"]
assert call("GET", "/rest/api/3/issue/UPG-9/editmeta")[0] == call("GET", "/rest/api/3/issue/UPG-1/other")[0] == 404
assert call("PUT", "/rest/api/3/issue/UPG-1", {"fields": {"summary": "edited"}}) == (204, None)
after = call("GET", "/rest/api/3/issue/UPG-1")[1]["fields"]
assert after["summary"] == "edited" and after["updated"] > before["updated"]
assert call("PUT", "/rest/api/3/issue/UPG-9", {"fields": {"summary": "edited"}})[0] == 404
assert call("PUT", "/rest/api/3/issue/UPG-1", {"fields": {"summary": "x", "labels": []}})[0] == 400
assert [r["method"] for r in tracker.other_writes_since(mark)].count("PUT") == 3
tracker.close()
assert sum(1 for _ in open(sys.argv[2], encoding="utf-8")) == 18  # every request above but the refused one
PY
}
