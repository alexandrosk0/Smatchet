#!/usr/bin/env bats
#
# release_package_diff.bats — a release package's file list against the previous release.
#
# System under test: scripts/publish/package-contents.py and the approved-changes file
# scripts/publish/package-contents-approved.txt. The fixtures under
# tests/fixtures/package-contents/ are the real file lists of the v0.6.9 and v0.7.0
# portable zips: v0.7.0 lost the four Lua scripts (Issue #3288, audit finding 27), and
# the first case is the check that would have stopped it.
#
# selftest: asserts-failure — the regression cases assert a non-zero exit.
#
# Bucket A (CLI). Requires: bash, python3, bats.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    PC="$REPO_ROOT/scripts/publish/package-contents.py"
    FIX="$REPO_ROOT/tests/fixtures/package-contents"
    W="$BATS_TEST_TMPDIR"
    _zip_from_list "$FIX/v0.6.9-portable.txt" "$W/v0.6.9.zip"
    _zip_from_list "$FIX/v0.7.0-portable.txt" "$W/v0.7.0.zip"
}

# A zip holding one empty file per line of the list, plus a directory entry, which a real zip has too.
_zip_from_list() {
    python3 - "$1" "$2" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[2], "w") as archive:
    archive.writestr("Scripts/art/", "")
    for line in open(sys.argv[1], encoding="utf-8").read().splitlines():
        archive.writestr(line, "")
PY
}

_approved() { printf '%s\n' "$@" > "$W/approved.txt"; }
_compare() { run python3 "$PC" compare --package portable --approved "$W/approved.txt" "$@"; }

@test "v0.7.0 against v0.6.9: the four missing Lua scripts are reported (finding 27)" {
    _approved "baseline: v0.6.9"
    _compare --candidate "$W/v0.7.0.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    for name in Automation.lua LuaRecorderFuzz.lua RunLua.lua SmatchetHooks.lua; do
        [[ "$output" == *"Scripts/$name was in v0.6.9 and is missing now"* ]] || { echo "$output"; false; }
    done
    [[ "$output" == *"package-contents-approved.txt"* || "$output" == *"approved.txt"* ]]
}

@test "an identical package passes, and directory entries are not files" {
    _approved "baseline: v0.6.9"
    _compare --candidate "$W/v0.6.9.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    run python3 "$PC" list "$W/v0.6.9.zip"
    [[ "$output" != *"Scripts/art/"$'\n'* ]]
    [ "$(printf '%s\n' "$output" | grep -c '/$' || true)" -eq 0 ]
}

@test "a new file is reported until it is approved" {
    _approved "baseline: v0.7.0"
    _compare --candidate "$W/v0.6.9.zip" --previous "$W/v0.7.0.zip" --previous-tag v0.7.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"Scripts/RunLua.lua is new since v0.7.0"* ]]
    _approved "baseline: v0.7.0" "# restored" "portable + Scripts/Automation.lua" "portable + Scripts/LuaRecorderFuzz.lua" \
        "portable + Scripts/RunLua.lua" "portable + Scripts/SmatchetHooks.lua"
    _compare --candidate "$W/v0.6.9.zip" --previous "$W/v0.7.0.zip" --previous-tag v0.7.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "an approved removal passes, and an approval for another package does not cover this one" {
    _approved "baseline: v0.6.9" "portable - Scripts/Automation.lua" "portable - Scripts/LuaRecorderFuzz.lua" \
        "portable - Scripts/RunLua.lua" "portable - Scripts/SmatchetHooks.lua"
    _compare --candidate "$W/v0.7.0.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _approved "baseline: v0.6.9" "light - Scripts/Automation.lua" "light - Scripts/LuaRecorderFuzz.lua" \
        "light - Scripts/RunLua.lua" "light - Scripts/SmatchetHooks.lua"
    _compare --candidate "$W/v0.7.0.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
}

@test "an approval for a change that did not happen fails" {
    _approved "baseline: v0.6.9" "portable - README.md" "portable + New.dll"
    _compare --candidate "$W/v0.6.9.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"- README.md"*"was not removed"* ]]
    [[ "$output" == *"+ New.dll"*"was not added"* ]]
}

@test "approvals written against another release do not apply" {
    _approved "baseline: v0.6.9" "portable - Scripts/RunLua.lua"
    _compare --candidate "$W/v0.7.0.zip" --previous "$W/v0.7.0.zip" --previous-tag v0.7.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"relative to v0.6.9"*"baseline: v0.7.0"* ]]
}

@test "an empty or unreadable package, or a malformed approvals file, fails" {
    _approved "baseline: v0.6.9"
    python3 -c 'import sys,zipfile; zipfile.ZipFile(sys.argv[1],"w").close()' "$W/empty.zip"
    _compare --candidate "$W/empty.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    _compare --candidate "$W/v0.6.9.zip" --previous "$W/empty.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    printf 'not a zip' > "$W/bad.zip"
    _compare --candidate "$W/bad.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    _compare --candidate "$W/absent.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
    [ "$status" -eq 1 ]
    for bad in "portable + a" "baseline: v1"$'\n'"baseline: v2" "baseline: v0.6.9"$'\n'"portable ~ a" \
               "baseline: v0.6.9"$'\n'"sourcezip + a" "baseline: v0.6.9"$'\n'"portable + a"$'\n'"portable - a"; do
        printf '%s\n' "$bad" > "$W/approved.txt"
        _compare --candidate "$W/v0.6.9.zip" --previous "$W/v0.6.9.zip" --previous-tag v0.6.9
        [ "$status" -eq 1 ] || { echo "accepted: $bad"; false; }
    done
}

@test "a directory is listed like a zip (the installed tree)" {
    mkdir -p "$W/tree/Scripts/art" && : > "$W/tree/Smatchet.exe" && : > "$W/tree/Scripts/art/a.png"
    run python3 "$PC" list "$W/tree"
    [ "$output" = "Scripts/art/a.png"$'\n'"Smatchet.exe" ]
}

@test "the committed approved-changes file parses and names a baseline" {
    run python3 "$PC" baseline
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]
}

@test "the committed approvals turn the v0.7.0 portable list into what the packaging stages today" {
    # Stage a portable package with release-github.sh's own functions, as release_package_contents.bats does.
    local build="$W/build" stage="$W/stage" harness fn
    mkdir -p "$build" && : > "$build/Smatchet.exe" && printf 'font' > "$build/fa-solid-900.ttf"
    ln -s "$REPO_ROOT/scripts" "$build/Scripts"
    harness='set -euo pipefail
die() { echo "release-github: $*" >&2; exit 1; }
standalone_exe_path() { printf "%s\n" "$1/$2"; }
compress_directory() { :; }
SIGN=0; PYTHON=python3
abs_path() { printf "%s\n" "$1"; }
'
    for fn in new_clean_directory copy_if_present copy_legal_notices copy_standalone_runtime_payload new_standalone_portable_zip; do
        harness+="$(sed -n "/^$fn() {\$/,/^}\$/p" "$REPO_ROOT/scripts/publish/release-github.sh")"$'\n'
    done
    REPO_ROOT="$REPO_ROOT" LICENSE_PATH="$REPO_ROOT/LICENSE" README_PATH="$REPO_ROOT/README.md" \
        THIRD_PARTY_LICENSES_PATH="$REPO_ROOT/THIRD_PARTY_LICENSES.md" \
        bash -c "$harness"'new_standalone_portable_zip "$1" "$2" Smatchet.exe "$2.zip"' _ "$build" "$stage"
    [ "$(python3 "$PC" baseline)" = "v0.7.0" ] || skip "the baseline has moved past v0.7.0; this fixture no longer applies"
    run python3 "$PC" compare --package portable --candidate "$stage" --previous "$W/v0.7.0.zip" --previous-tag v0.7.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "fetch --expect-latest refuses a baseline that is not the latest published release" {
    mkdir -p "$W/bin"
    cat > "$W/bin/gh" <<'SH'
#!/usr/bin/env bash
printf '[{"tag_name":"v9.9.9","draft":true,"published_at":null},{"tag_name":"v0.8.0","draft":false,"published_at":"2027-01-02T00:00:00Z"},{"tag_name":"v0.7.0","draft":false,"published_at":"2026-08-18T00:00:00Z"}]'
SH
    chmod +x "$W/bin/gh"
    PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" fetch --repo o/r --tag v0.7.0 --dest "$W/prev" --expect-latest --candidate-tag v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"latest published release is v0.8.0"* ]]
}

# A `gh` that answers the release list: a draft, a prerelease and three releases, deliberately out of order.
_gh_release_list() {
    mkdir -p "$W/bin"
    cat > "$W/bin/releases.json" <<'JSON'
[{"tag_name":"v0.6.9","draft":false,"published_at":"2026-08-05T00:00:00Z"},
 {"tag_name":"v9.9.9","draft":true,"published_at":null},
 {"tag_name":"v0.8.0-rc1","draft":false,"prerelease":true,"published_at":"2027-01-02T00:00:00Z"},
 {"tag_name":"v0.7.0","draft":false,"published_at":"2026-08-18T00:00:00Z"},
 {"tag_name":"v0.6.8","draft":false,"published_at":"2026-07-01T00:00:00Z"}]
JSON
    cat > "$W/bin/gh" <<'SH'
#!/usr/bin/env bash
if [ -n "${GH_STUB_BODY:-}" ]; then printf '%s' "$GH_STUB_BODY"; else cat "$(dirname "$0")/releases.json"; fi
exit "${GH_STUB_RC:-0}"
SH
    chmod +x "$W/bin/gh"
}

@test "releases prints the newest published tags first, drafts left out, prereleases kept" {
    _gh_release_list
    PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 3
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$output" = "v0.8.0-rc1"$'\n'"v0.7.0"$'\n'"v0.6.9" ]
}

@test "releases leaves the candidate tag out and prints fewer when fewer exist" {
    _gh_release_list
    PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 9 --candidate-tag v0.8.0-rc1
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$output" = "v0.7.0"$'\n'"v0.6.9"$'\n'"v0.6.8" ]
}

@test "releases fails on an empty list, an unreadable list, a failed call and a count below one" {
    _gh_release_list
    GH_STUB_BODY='[]' PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 3
    [ "$status" -eq 1 ]
    [[ "$output" == *"no published release"* ]]
    GH_STUB_BODY='{"message":"rate limited"}' PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 3
    [ "$status" -eq 1 ]
    [[ "$output" == *"not a list"* ]]
    GH_STUB_RC=1 PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 3
    [ "$status" -eq 1 ]
    PACKAGE_CONTENTS_GH="$W/bin/gh" run python3 "$PC" releases --repo o/r --count 0
    [ "$status" -eq 1 ]
    [[ "$output" == *"at least 1"* ]]
}
