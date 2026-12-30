#!/usr/bin/env bats
#
# release_promote.bats — release gate R8: staged exposure.
#
# System under test: `scripts/publish/release-gate.py exposure` (a publishing run makes a
# prerelease unless a manual run says in writing why not) and `promote` (a published
# prerelease becomes a full release by one change of its flag, after the checks), with the
# real manifest scripts/publish/release-gate.json. GitHub is tests/fixtures/release-gate/
# fake-gh-promote.py: one JSON file, the "world", which each case edits with jq so the one
# thing it changes is visible, and which the stand-in changes on the one write.
#
# selftest: asserts-failure — most cases assert a refusal and that nothing was written; a
# gate that stopped refusing fails them.
#
# Bucket A (CLI). Requires: bash, python3, jq, bats.

COMMIT=1111111111111111111111111111111111111111
OTHER=2222222222222222222222222222222222222222

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    GATE="$REPO_ROOT/scripts/publish/release-gate.py"
    MANIFEST="$REPO_ROOT/scripts/publish/release-gate.json"
    W="$BATS_TEST_TMPDIR"
    mkdir -p "$W/bin" "$W/state" "$W/files"
    printf '#!/usr/bin/env bash\nexec python3 "%s/tests/fixtures/release-gate/fake-gh-promote.py" "$@"\n' "$REPO_ROOT" > "$W/bin/gh"
    chmod +x "$W/bin/gh"
    export FAKE_GH_STATE="$W/state" FAKE_GH_WORLD="$W/world.json"
    export RELEASE_GATE_GH="$W/bin/gh" RELEASE_GATE_API_RETRY_SECONDS=0 RELEASE_GATE_API_ATTEMPTS=1
    unset GITHUB_STEP_SUMMARY GITHUB_ACTOR GITHUB_RUN_ID FAKE_GH_AFTER FAKE_GH_PATCH FAKE_GH_FAIL_ON FAKE_GH_DOWN_AFTER_PATCH
    _world 8 > "$W/world.json"
}

# A world in which v0.8.0 is a prerelease that run 500 made public `$1` days ago, with the
# files that run built, and v0.7.0 is the full release before it.
_world() {
    python3 - "$W/files" "$COMMIT" "$1" <<'PY'
import hashlib, json, os, sys, time
files, commit, days = sys.argv[1], sys.argv[2], float(sys.argv[3])
def stamp(seconds_ago):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() - seconds_ago))
public = days * 86400
names = ["Smatchet-v0.8.0-windows-setup.exe", "Smatchet-v0.8.0-windows-portable.zip"]
assets, sums, attested, asset_files = [], [], {}, {}
for index, name in enumerate(names):
    path = os.path.join(files, name)
    open(path, "wb").write(("bytes of " + name).encode())
    digest = hashlib.sha256(open(path, "rb").read()).hexdigest()
    sums.append("%s *%s\n" % (digest, name))
    attested[digest] = {"ref": "refs/tags/v0.8.0", "commit": commit, "workflow": "o/r/.github/workflows/release.yml"}
    assets.append({"id": 20 + index, "name": name, "digest": "sha256:" + digest, "size": os.path.getsize(path),
                   "created_at": stamp(public + 3600), "updated_at": stamp(public + 3600)})
    asset_files[str(20 + index)] = path
sums_path = os.path.join(files, "SHA256SUMS.txt")
open(sums_path, "w", newline="\n").write("".join(sums))
assets.append({"id": 29, "name": "SHA256SUMS.txt", "size": os.path.getsize(sums_path),
               "digest": "sha256:" + hashlib.sha256(open(sums_path, "rb").read()).hexdigest(),
               "created_at": stamp(public + 3500), "updated_at": stamp(public + 3500)})
asset_files["29"] = sums_path
old = {"id": 10, "name": "Smatchet-v0.7.0-windows-setup.exe", "digest": "sha256:" + "a" * 64, "size": 5,
       "created_at": stamp(90 * 86400), "updated_at": stamp(90 * 86400)}
json.dump({
    "releases": [
        {"id": 2, "tag_name": "v0.8.0", "draft": False, "prerelease": True, "published_at": stamp(public),
         "body": "What changed in 0.8.0.", "assets": assets},
        {"id": 1, "tag_name": "v0.7.0", "draft": False, "prerelease": False, "published_at": stamp(90 * 86400),
         "body": "Notes.", "assets": [old]}],
    "tags": {"v0.8.0": {"sha": commit, "type": "commit"}},
    "tag_objects": {},
    "issues": [],
    "runs": [{"id": 500, "head_branch": "v0.8.0", "head_sha": commit}],
    "jobs": {"500": [{"name": "Make the release public", "conclusion": "success", "completed_at": stamp(public - 60)}]},
    "asset_files": asset_files, "attested": attested}, sys.stdout)
PY
}

_edit() { jq "$@" "$W/world.json" > "$W/world.tmp" && mv "$W/world.tmp" "$W/world.json"; }
_promote() { run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag v0.8.0 --actor owner "$@"; }
_patches() { cat "$W/state/patches.log" 2>/dev/null || true; }
_refused_unchanged() {
    [ "$status" -eq 1 ] || { echo "status $status: $output"; return 1; }
    [ -z "$(_patches)" ] || { echo "a write was made: $(_patches)"; return 1; }
    [ "$(jq -r '.releases[0].prerelease' "$W/world.json")" = "true" ]
}
_issue() { _edit --argjson n "$1" --arg t "$2" --arg b "${3:-}" --argjson l "${4:-[]}" \
    '.issues += [{number: $n, title: $t, body: $b, labels: ($l | map({name: .})), user: {login: "someone"}}]'; }

@test "promote: open issues created since publication that do not name the version are listed, and do not block" {
    _edit '.issues += [{number: 77, title: "Window is blank after the update", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"},
                       {number: 78, title: "An old report", body: "", labels: [], user: {login: "u"}, created_at: "2001-01-01T00:00:00Z"}]'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"the rule does not count (1; read them before promoting): #77 \`Window is blank after the update\`"* ]]
    [[ "$output" != *"#78"* ]]
}

@test "promote: an issue title is shown as inert text and never starts a line of the log" {
    # Anyone can write a title. One names the version and blocks; one does not and is only listed.
    _issue 61 '::error::0.8.0 [click](https://example.invalid) <b>x</b> ``code`` @owner' ''
    _edit --arg t "$(printf '::warning::second line\n::error::third\033[31m <b>bold</b> %0120d' 7)" \
        '.issues += [{number: 62, title: $t, body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"}]'
    export GITHUB_STEP_SUMMARY="$W/summary.md"
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag v0.8.0 --actor owner --summary-file "$W/summary.md"
    [ "$status" -eq 1 ] || { echo "status $status: $output"; false; }
    # The runner reads a command from a line that starts with `::`, and from `##[` anywhere in a line.
    if grep -nE '^[[:space:]]*::' <<<"$output"; then false; fi
    if grep -nE '^[[:space:]]*::' "$W/summary.md"; then false; fi
    if grep -nF '##[' <<<"$output"; then false; fi
    if grep -nF '##[' "$W/summary.md"; then false; fi
    # Each title sits in a code span whose fence is longer than any backtick run inside it.
    local shown='#61 ``` ::error::0.8.0 [click](https://example.invalid) <b>x</b> ``code`` @owner ```'
    [[ "$output" == *"$shown"* ]] || { echo "$output"; false; }
    grep -qF -- "$shown" "$W/summary.md"
    # One line, no control character, at most 80 characters of the title.
    local second; second="$(grep -oE '#62 `[^`]*`' "$W/summary.md")"
    [[ "$second" == '#62 `::warning::second line ::error::third[31m <b>bold</b> 0000'* ]] || { echo "$second"; false; }
    [ "${#second}" -eq 86 ]
    if grep -q $'\033' "$W/summary.md"; then false; fi
    [ -z "$(_patches)" ]
}

@test "promote: a title cannot give the runner a command from the middle of a line" {
    # `##[...]` is a command wherever it stands; a zero-width space must not hide it, and a title
    # that names the version (a blocker) is printed on another line than one that does not.
    _issue 65 'Crash in 0.8.0 ##[error]Promotion aborted' ''
    _edit '.issues += [{number: 66, title: "x ##\u200b[add-mask]", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"},
                       {number: 67, title: "y ###[stop-commands]t ##[set-env name=A]b", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"},
                       {number: 68, title: "\u3164\u2800\ufe0f", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"}]'
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag v0.8.0 --actor owner --summary-file "$W/summary.md"
    [ "$status" -eq 1 ] || { echo "status $status: $output"; false; }
    if grep -nF '##[' <<<"$output"; then false; fi
    if grep -nF '##[' "$W/summary.md"; then false; fi
    [[ "$output" == *'#65 `Crash in 0.8.0 ## [error]Promotion aborted`'* ]] || { echo "$output"; false; }
    [[ "$output" == *'#66 `x ## [add-mask]`, #67 `y ### [stop-commands]t ## [set-env name=A]b`, #68 (no title)'* ]] || { echo "$output"; false; }
    [ -z "$(_patches)" ]
    # A variation selector from the supplement draws nothing either, and hides nothing.
    _world 8 > "$W/world.json"
    _edit '.issues += [{number: 69, title: "z ##\udb40\udd00[add-path]/tmp", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"}]'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    if grep -nF '##[' <<<"$output"; then false; fi
    [[ "$output" == *'#69 `z ## [add-path]/tmp`'* ]] || { echo "$output"; false; }
}

@test "promote: text that is not a title cannot give the runner a command either" {
    # A waiver's reason is written by whoever starts the run and goes into the report as it is.
    _world 1 > "$W/world.json"
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag v0.8.0 --actor owner --summary-file "$W/summary.md" \
        --allow-early-promotion 'The fix cannot wait ##[error]x for the seven days.'
    [ "$status" -eq 0 ] || { echo "status $status: $output"; false; }
    [[ "$output" == *'The fix cannot wait ## [error]x for the seven days.'* ]] || { echo "$output"; false; }
    if grep -nF '##[' <<<"$output"; then false; fi
    if grep -nF '##[' "$W/summary.md"; then false; fi
}

@test "promote: a title that is empty or only control characters is still listed" {
    _edit '.issues += [{number: 63, title: "\u0007\u200b", body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"},
                       {number: 64, title: null, body: "", labels: [], user: {login: "u"}, created_at: "2099-01-01T00:00:00Z"}]'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"#63 (no title), #64 \`None\`"* ]] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- promote: the way through

@test "promote: a dry run checks everything and writes nothing" {
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"Would promote"* ]]
    [[ "$output" == *"dry run: nothing is changed"* ]]
    [ -z "$(_patches)" ]
}

@test "promote: --apply makes one write, the flag of that release by its id, and nothing else changes" {
    cp "$W/world.json" "$W/before.json"
    _promote --apply
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"Promoted"* ]]
    [ "$(_patches | wc -l)" -eq 1 ]
    [[ "$(_patches)" == *"-X PATCH -F prerelease=false -f make_latest=legacy repos/o/r/releases/2" ]]
    [ "$(jq -r '.releases[0].prerelease' "$W/world.json")" = "false" ]
    # Everything but that one flag is as it was: no file, no other release.
    diff <(jq -S '.releases[0].prerelease = true' "$W/world.json") <(jq -S . "$W/before.json")
}

@test "promote: every file is checked against its build provenance, bound to the tag, the commit and the release workflow" {
    _promote
    [ "$status" -eq 0 ]
    [ "$(grep -c '^attestation verify ' "$W/state/calls.log")" -eq 2 ]
    while read -r line; do
        [[ "$line" == *"--repo o/r --source-ref refs/tags/v0.8.0 --source-digest $COMMIT --signer-workflow o/r/.github/workflows/release.yml --deny-self-hosted-runners" ]]
    done < <(grep '^attestation verify ' "$W/state/calls.log")
}

@test "promote: an annotated tag is followed to its commit" {
    _edit --arg c "$COMMIT" '.tags["v0.8.0"] = {sha: "t1", type: "tag"} | .tag_objects.t1 = {sha: "t2", type: "tag"} | .tag_objects.t2 = {sha: $c, type: "commit"}'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- promote: which release

@test "promote: no release for the tag is refused" {
    _edit '.releases[0].tag_name = "v0.8.9"'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"expected exactly one release for tag v0.8.0, found 0"* ]]
}

@test "promote: two releases with the tag are refused" {
    _edit '.releases += [.releases[0] | .id = 3]'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"found 2"* ]]
}

@test "promote: a draft is refused: promotion does not publish" {
    _edit '.releases[0].draft = true'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"is a draft"* ]]
}

@test "promote: a release that is already full is refused, not reported as promoted" {
    _edit '.releases[0].prerelease = false'
    _promote --apply
    [ "$status" -eq 1 ]
    [ -z "$(_patches)" ]
    [[ "$output" == *"already a full release"* ]]
}

@test "promote: a release that a higher version replaced is refused" {
    _edit '.releases = [(.releases[0] | .id = 4 | .tag_name = "v0.8.1")] + .releases'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"not above every other public release (v0.8.1)"* ]]
}

@test "promote: a higher version that is still a draft does not stand in the way" {
    _edit '.releases = [(.releases[0] | .id = 4 | .tag_name = "v0.8.1" | .draft = true)] + .releases'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "promote: a release without notes is refused" {
    _edit '.releases[0].body = null'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"has no notes"* ]]
}

# ---------------------------------------------------------------- promote: the same commit, the same files

@test "promote: a tag that points at another commit now is refused" {
    _edit --arg c "$OTHER" '.tags["v0.8.0"].sha = $c'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"found 0"* ]]
}

@test "promote: a later attempt that lists the publish job again is still one publication" {
    # The later record is newer than the files: only the first one says when the release was made public.
    _edit '.jobs["500"] += [(.jobs["500"][] | select(.name == "Make the release public") | .completed_at = "2099-01-01T00:00:00Z")]'
    _promote --apply
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"Promoted:"* ]]
}

@test "promote: a release nobody's release run made public is refused" {
    _edit '.jobs["500"][0].conclusion = "failure"'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"published by hand"* ]]
    _world 8 > "$W/world.json"
    _edit '.runs = []'
    _promote --apply
    _refused_unchanged
}

@test "promote: two runs that each made the tag public at this commit are refused" {
    _edit '.runs += [{id: 501, head_branch: "v0.8.0", head_sha: .runs[0].head_sha}] | .jobs["501"] = .jobs["500"]'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"expected exactly one run"*"found 2"* ]]
}

@test "promote: a publish job of an earlier attempt is found when a later attempt re-ran another job" {
    # GitHub lists only the newest attempt's jobs unless all are asked for; the stand-in does the same.
    _edit '.jobs["500"][0].run_attempt = 1
           | .jobs["500"] += [{name: "Store the fixture set", conclusion: "success", completed_at: "2099-01-01T00:00:00Z", run_attempt: 2}]'
    _promote --apply
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"Promoted:"* ]]
    grep -q 'actions/runs/500/jobs?filter=all' "$W/state/calls.log"
}

@test "promote: a release that changed between the listing and the read by its id is refused" {
    for change in '.releases[0].draft = true' '.releases[0].tag_name = "v0.8.1"' '.releases[0].prerelease = false'; do
        _world 8 > "$W/world.json"
        rm -f "$W/state/after-done"
        jq "$change" "$W/world.json" > "$W/changed.json"
        FAKE_GH_AFTER="/releases?::$W/changed.json" _promote --apply
        [ "$status" -eq 1 ] || { echo "$change: status $status: $output"; false; }
        [[ "$output" == *"is no longer the public prerelease for v0.8.0"* ]] || { echo "$change: $output"; false; }
        [ -z "$(_patches)" ]
    done
}

@test "promote: a publication time in the future is an error, and nothing is written" {
    _edit '.releases[0].published_at = "2099-01-01T00:00:00Z"'
    _promote --apply
    [ "$status" -ne 0 ] && [ "$status" -ne 1 ] || { echo "status $status: $output"; false; }
    [[ "$output" == *"published_at is in the future"* ]]
    [ -z "$(_patches)" ]
    [ "$(jq -r '.releases[0].prerelease' "$W/world.json")" = "true" ]
}

@test "promote: a tag that moved during the write puts the flag back" {
    jq --arg other "$OTHER" '.releases[0].prerelease = false | .tags["v0.8.0"].sha = $other' "$W/world.json" > "$W/moved.json"
    FAKE_GH_PATCH="damage=$W/moved.json" _promote --apply
    [ "$status" -ne 0 ] || { echo "$output"; false; }
    [[ "$output" == *"did not end as intended; the release is a prerelease again"* ]]
    [ "$(_patches | wc -l)" -eq 2 ]
    [[ "$(_patches | sed -n 2p)" == *"prerelease=true repos/o/r/releases/2" ]]
}

@test "promote: a replaced, added or removed file is refused" {
    _edit '.releases[0].assets[0].digest = "sha256:" + ("b" * 64)'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"differs from the tested file"* ]]
    _world 8 > "$W/world.json"
    _edit '.releases[0].assets += [{id: 40, name: "extra.exe", digest: ("sha256:" + ("c" * 64)), size: 3, created_at: .releases[0].assets[0].created_at, updated_at: .releases[0].assets[0].created_at}]'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"extra.exe is on the release but was not among the tested files"* ]]
    _world 8 > "$W/world.json"
    _edit 'del(.releases[0].assets[1])'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"is not on the release"* ]]
}

@test "promote: a file name that is on the release twice is refused" {
    _edit '.releases[0].assets += [.releases[0].assets[0] | .id = 99]'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"is on the release twice"* ]]
}

@test "promote: a release without SHA256SUMS.txt is refused" {
    _edit '.releases[0].assets |= map(select(.name != "SHA256SUMS.txt"))'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"has no SHA256SUMS.txt"* ]]
}

@test "promote: a checksum list rewritten after publication is refused although it matches the files" {
    # The installer is taken off the release and off the list: the two agree with each other.
    grep -v setup.exe "$W/files/SHA256SUMS.txt" > "$W/files/sums2"
    _edit --arg p "$W/files/sums2" --arg d "sha256:$(sha256sum "$W/files/sums2" | cut -d' ' -f1)" \
        --argjson s "$(wc -c < "$W/files/sums2")" --arg now "$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
        '.releases[0].assets |= map(select(.name | endswith("setup.exe") | not))
         | (.releases[0].assets[] | select(.name == "SHA256SUMS.txt")) |= (.digest = $d | .size = $s | .updated_at = $now)
         | .asset_files["29"] = $p'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"SHA256SUMS.txt was added or changed after the release was made public"* ]]
}

@test "promote: a file that does not download as the bytes its digest names is refused" {
    printf 'other bytes of the same length!!!!!!!!!!!!!!!!!' > "$W/files/swap"
    head -c "$(jq -r '.releases[0].assets[0].size' "$W/world.json")" /dev/zero > "$W/files/swap"
    _edit --arg p "$W/files/swap" '.asset_files["20"] = $p'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"does not have the sha256"* ]]
}

@test "promote: a file without build provenance is refused" {
    _edit '.attested |= with_entries(select(.key != (.key | tostring) or true)) | .attested = (.attested | to_entries | .[1:] | from_entries)'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"has no build provenance"* ]]
}

@test "promote: provenance from another ref, another commit or another workflow is refused" {
    for change in '.ref = "refs/heads/develop"' ".commit = \"$OTHER\"" '.workflow = "o/r/.github/workflows/other.yml"'; do
        _world 8 > "$W/world.json"
        _edit ".attested |= map_values($change)"
        _promote --apply
        _refused_unchanged
        [[ "$output" == *"has no build provenance"* ]]
    done
}

# ---------------------------------------------------------------- promote: age

@test "promote: younger than the manifest's minimum is refused" {
    _world 6 > "$W/world.json"
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"too early: public for 6.0 days, the minimum is 7"* ]]
}

@test "promote: the minimum comes from the manifest" {
    jq '.staged_exposure.minimum_days = 30' "$MANIFEST" > "$W/m.json"
    run python3 "$GATE" promote --manifest "$W/m.json" --repo o/r --tag v0.8.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"the minimum is 30"* ]]
}

@test "promote: allow_early_promotion waives the age only, and the summary records who and why" {
    _world 2 > "$W/world.json"
    _issue 7 "0.8.0 loses my layout"
    _promote --allow-early-promotion "the fix for the data loss cannot wait"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Minimum age (public for 2.0 days, the minimum is 7) WAIVED by \`allow_early_promotion\`** (requested by owner). Reason given: \`the fix for the data loss cannot wait\`"* ]]
    [[ "$output" == *"open issues name 0.8.0: #7"* ]]
    _edit '.issues = []'
    _promote --allow-early-promotion "the fix for the data loss cannot wait"
    [ "$status" -eq 0 ]
}

@test "promote: a waiver needs a sentence" {
    for flag in --allow-early-promotion --allow-open-regressions --allow-open-findings; do
        for reason in true yes n/a "$(printf 'x %.0s' {1..300})"; do
            _promote "$flag=$reason"
            [ "$status" -eq 2 ] || { echo "$flag=$reason: $status"; false; }
        done
    done
    [ ! -e "$W/state/calls.log" ]
}

# ---------------------------------------------------------------- promote: regression reports

@test "promote: an open issue that names the version is refused, however it writes it" {
    for text in "0.8.0 crashes on start" "Crash in v0.8.0" "V0.8.0: no tickets" "version 0.8.0.0 shows nothing" "(0.8.0)" "v.0.8.0 hangs" "ver.0.8.0 hangs"; do
        _edit '.issues = []'
        _issue 31 "$text"
        _promote --apply
        _refused_unchanged
        [[ "$output" == *"open issues name 0.8.0: #31"* ]] || { echo "$text: $output"; false; }
    done
    _edit '.issues = []'
    _issue 32 "Crash on start" "Steps... Version: 0.8.0 on Windows 11"
    _promote --apply
    _refused_unchanged
}

@test "promote: an issue filed without any label counts, and so does one labelled bug, duplicate or wontfix" {
    for labels in '[]' '["bug"]' '["duplicate"]' '["wontfix"]' '["bug","P2"]'; do
        _edit '.issues = []'
        _issue 33 "0.8.0 broke sync" "" "$labels"
        _promote
        [ "$status" -eq 1 ] || { echo "$labels"; false; }
    done
}

@test "promote: another version, a pull request and an excluded label do not count" {
    _issue 41 "10.8.0 is far away"
    _issue 42 "0.8.01 and 0.8.0.1 and 0.8.00 and 1.0.8.0 are other versions"
    _issue 43 "Add a dark theme to 0.8.0" "" '["enhancement"]'
    _issue 44 "How do I install 0.8.0?" "" '["question"]'
    _edit '.issues += [{number: 45, title: "fix: 0.8.0 crash", body: "", labels: [], user: {login: "x"}, pull_request: {url: "u"}}]'
    _promote
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"No open issue names 0.8.0"* ]]
}

@test "promote: allow_open_regressions must name every issue it waives" {
    _issue 51 "0.8.0 broke sync"
    _issue 52 "0.8.0 broke search"
    _promote --allow-open-regressions "#51 is a misconfigured server, not a regression"
    [ "$status" -eq 1 ]
    [[ "$output" == *"does not name every open issue"* ]]
    _promote --allow-open-regressions "#51 and #520 are a misconfigured server"
    [ "$status" -eq 1 ]
    _promote --allow-open-regressions "#51 and #52 are a misconfigured server, not regressions"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"WAIVED by \`allow_open_regressions\`** (requested by owner)"* ]]
}

@test "promote: an issue list that cannot be read is an error, never a pass" {
    FAKE_GH_FAIL_ON="issues?state=open" _promote --apply
    [ "$status" -eq 3 ]
    [ -z "$(_patches)" ]
}

# ---------------------------------------------------------------- promote: lane findings (the rule of prove-commit)

@test "promote: an open issue filed by a scheduled lane is refused, and the waiver must name it" {
    _edit '.issues += [{number: 61, title: "Sanitizer nightly HARNESS BREAK", body: "", labels: [], user: {login: "github-actions[bot]"}}]'
    _promote --apply
    _refused_unchanged
    [[ "$output" == *"issue #61"* ]]
    _promote --allow-open-findings "the harness break is in the runner image"
    [ "$status" -eq 1 ]
    _promote --allow-open-findings "#61 is a break of the runner image, not of the product"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"WAIVED by \`allow_open_findings\`"* ]]
}

@test "promote: the same title by a person is not a lane finding" {
    _edit '.issues += [{number: 62, title: "Sanitizer nightly is slow", body: "", labels: [], user: {login: "someone"}}]'
    _promote
    [ "$status" -eq 0 ]
}

# ---------------------------------------------------------------- promote: between the checks and the write

@test "promote: a file swapped while the checks ran is refused before the write" {
    jq '.releases[0].assets[0].digest = "sha256:" + ("d" * 64)' "$W/world.json" > "$W/later.json"
    FAKE_GH_AFTER="issues?state=open&creator::$W/later.json" _promote --apply
    [ "$status" -eq 1 ] || { echo "$status $output"; false; }
    [ -z "$(_patches)" ]
    [[ "$output" == *"changed while it was being checked"* ]]
}

@test "promote: a tag moved while the checks ran is refused before the write" {
    jq --arg c "$OTHER" '.tags["v0.8.0"].sha = $c' "$W/world.json" > "$W/later.json"
    FAKE_GH_AFTER="issues?state=open&creator::$W/later.json" _promote --apply
    [ "$status" -eq 1 ]
    [ -z "$(_patches)" ]
}

@test "promote: a write that did not take is an error, not a promotion" {
    FAKE_GH_PATCH=ignore _promote --apply
    [ "$status" -eq 3 ]
    [[ "$output" == *"did not end as intended"* ]]
    [[ "$output" != *"Promoted"* ]]
}

@test "promote: a write whose answer was lost is judged by reading the release back" {
    FAKE_GH_PATCH=fail _promote --apply
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(_patches | wc -l)" -eq 1 ]
    [[ "$output" == *"Promoted"* ]]
}

@test "promote: a release that cannot be read back after the write is an error that says so, with no second write" {
    GITHUB_STEP_SUMMARY="$W/summary.md" FAKE_GH_DOWN_AFTER_PATCH=1 _promote --apply
    [ "$status" -eq 3 ]
    [[ "$output" == *"was sent and its result is unknown"* ]]
    [[ "$output" != *"Promoted:"* ]]
    [ "$(_patches | wc -l)" -eq 1 ]
    grep -q "was sent and its result is unknown" "$W/summary.md"
}

@test "promote: an older release that lost a file is an error, and the flag is put back" {
    jq '.releases[0].prerelease = false | .releases[1].assets = []' "$W/world.json" > "$W/damaged.json"
    FAKE_GH_PATCH="damage=$W/damaged.json" _promote --apply
    [ "$status" -eq 3 ]
    [[ "$output" == *"release 1 (v0.7.0) changed"* ]]
    [[ "$output" == *"is a prerelease again"* ]]
    [ "$(_patches | wc -l)" -eq 2 ]
    [[ "$(_patches | tail -1)" == *"-F prerelease=true repos/o/r/releases/2" ]]
}

@test "promote: an older release that vanished is an error" {
    jq '.releases[0].prerelease = false | del(.releases[1])' "$W/world.json" > "$W/damaged.json"
    FAKE_GH_PATCH="damage=$W/damaged.json" _promote --apply
    [ "$status" -eq 3 ]
    [[ "$output" == *"release 1 (v0.7.0) is gone"* ]]
}

@test "promote: another tag's draft appearing meanwhile is not a change to an older release" {
    jq '.releases[0].prerelease = false | .releases += [{id: 9, tag_name: "v0.9.0", draft: true, prerelease: true, assets: []}]' "$W/world.json" > "$W/damaged.json"
    FAKE_GH_PATCH="damage=$W/damaged.json" _promote --apply
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "promote: usage errors are refused before anything is read" {
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag v0.8.0-rc1
    [ "$status" -eq 2 ]
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo o/r --tag $'v0.8.0\n'
    [ "$status" -eq 2 ]
    run python3 "$GATE" promote --manifest "$MANIFEST" --repo r --tag v0.8.0
    [ "$status" -eq 2 ]
    [ ! -e "$W/state/calls.log" ]
}

@test "manifest: staged_exposure without a minimum, or with no field to find the version in, is rejected" {
    for change in 'del(.staged_exposure)' '.staged_exposure.minimum_days = 0' '.staged_exposure.minimum_days = true' \
                  '.staged_exposure.regression_issues.version_in = []' '.staged_exposure.regression_issues.version_in = ["comments"]' \
                  'del(.staged_exposure.regression_issues.excluded_labels)'; do
        jq "$change" "$MANIFEST" > "$W/m.json"
        run python3 "$GATE" promote --manifest "$W/m.json" --repo o/r --tag v0.8.0
        [ "$status" -eq 3 ] || { echo "$change: $status $output"; false; }
        [ ! -e "$W/state/calls.log" ]
    done
}

# ---------------------------------------------------------------- exposure

_exposure() { run python3 "$GATE" exposure --tag v0.9.0 --actor owner --decision-file "$W/decision" "$@"; }

@test "exposure: a tag push publishes a prerelease" {
    _exposure --event push
    [ "$status" -eq 0 ]
    [ "$(cat "$W/decision")" = "true" ]
    [[ "$output" == *"is published as a prerelease"* ]]
}

@test "exposure: a manual run without a reason publishes a prerelease, whatever the old input says" {
    for old in "" false true; do
        _exposure --event workflow_dispatch --prerelease-input "$old"
        [ "$status" -eq 0 ]
        [ "$(cat "$W/decision")" = "true" ]
    done
}

@test "exposure: a manual run with a written reason publishes a full release and records who and why" {
    _exposure --event workflow_dispatch --allow-full-release "security fix for the update check, cannot wait a week"
    [ "$status" -eq 0 ]
    [ "$(cat "$W/decision")" = "false" ]
    [[ "$output" == *"Staged exposure SKIPPED by \`allow_full_release\`** (requested by owner). Reason given: \`security fix for the update check, cannot wait a week\`"* ]]
}

@test "exposure: a reason that is not a sentence fails the run and decides nothing" {
    for reason in true yes n/a false "$(printf 'x %.0s' {1..300})"; do
        rm -f "$W/decision"
        _exposure --event workflow_dispatch "--allow-full-release=$reason"
        [ "$status" -eq 2 ] || { echo "$reason: $status"; false; }
        [ ! -e "$W/decision" ]
    done
}

@test "exposure: the override does not exist outside a manual run" {
    for event in push schedule workflow_run pull_request; do
        rm -f "$W/decision"
        _exposure --event "$event" --allow-full-release "security fix that cannot wait a week"
        [ "$status" -eq 2 ]
        [ ! -e "$W/decision" ]
    done
}

@test "exposure: a reason for a full release together with prerelease=true is refused" {
    _exposure --event workflow_dispatch --prerelease-input true --allow-full-release "security fix that cannot wait a week"
    [ "$status" -eq 2 ]
}

@test "exposure: a tag an earlier run made public is refused, also after the release was withdrawn" {
    _edit '.runs += [{id: 600, head_branch: "v0.9.0", head_sha: "x"}] | .jobs["600"] = [{name: "Make the release public", conclusion: "success", completed_at: "2026-12-01T00:00:00Z"}]'
    _exposure --event push --repo o/r
    [ "$status" -eq 1 ]
    [ ! -e "$W/decision" ]
    [[ "$output" == *"run 600 already made v0.9.0 public"* ]]
}

@test "exposure: a re-run of the run that published is refused too, so a withdrawn version is not rebuilt" {
    _edit '.runs += [{id: 600, head_branch: "v0.9.0", head_sha: "x"}] | .jobs["600"] = [{name: "Make the release public", conclusion: "success", completed_at: "2026-12-01T00:00:00Z"}]'
    GITHUB_RUN_ID=600 _exposure --event push --repo o/r
    [ "$status" -eq 1 ]
    [[ "$output" == *"run 600 already made v0.9.0 public"* ]]
}

@test "exposure: runs that never published, and one publishing now, do not refuse it" {
    _edit '.runs += [{id: 600, head_branch: "v0.9.0", head_sha: "x"}, {id: 599, head_branch: "v0.9.0", head_sha: "x"}, {id: 598, head_branch: "v0.9.0", head_sha: "x"}]
           | .jobs["600"] = [{name: "Make the release public", conclusion: null, status: "in_progress", completed_at: null}]
           | .jobs["599"] = [{name: "Make the release public", conclusion: "skipped", completed_at: "2026-12-01T00:00:00Z"}]
           | .jobs["598"] = [{name: "Make the release public", conclusion: "failure", completed_at: "2026-12-01T00:00:00Z"}]'
    _exposure --event push --repo o/r
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "exposure: a version that is not above every public release is refused" {
    run python3 "$GATE" exposure --tag v0.8.0 --event push --repo o/r --decision-file "$W/decision"
    [ "$status" -eq 1 ]
    [[ "$output" == *"v0.8.0 is not above every public release (v0.8.0)"* ]]
    run python3 "$GATE" exposure --tag v0.7.5 --event push --repo o/r --decision-file "$W/decision"
    [ "$status" -eq 1 ]
    [ ! -e "$W/decision" ]
}

@test "exposure: this run's own draft does not count as a public release" {
    _edit '.releases = [{id: 5, tag_name: "v0.9.0", draft: true, prerelease: true, assets: []}] + .releases'
    _exposure --event push --repo o/r
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}
