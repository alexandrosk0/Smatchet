#!/usr/bin/env bash
# test-android-gradle-cache-drift.sh — keep the Android lanes' Gradle cache and the
# warm-up workflow that seeds it in lockstep.
# ----------------------------------------------------------------------------
# Class of bug this kills (backlog: infra/2026-12-11-android-gradle-cold-cache-maven-429):
# the Android lanes restore ~/.gradle from a cache entry that only the
# android-gradle-cache-warm workflow saves on develop. Key, restore-keys and paths
# live in one composite action (.github/actions/android-gradle-cache), so they
# cannot differ between callers; what can still drift is WHICH entries exist:
#   * a lane restores a prefix the warm-up never saves -> that lane is cold on
#     every PR again and Maven Central's 429s redden unrelated PRs;
#   * the warm-up saves a prefix no lane restores -> wasted cache quota;
#   * a workflow caches ~/.gradle with a direct actions/cache step, bypassing the
#     shared action and its key.
#
# What it compares:
#   * every `uses: ./.github/actions/android-gradle-cache` step in
#     .github/workflows/*.yml, with its `prefix:` and `mode:` (default "cache");
#   * lanes = mode "cache" steps outside the warm-up workflow;
#   * seeded = mode "save" steps inside the warm-up workflow.
#   The two prefix sets must be equal, no workflow or other composite action line
#   outside a comment may name `.gradle/caches`, and the shared key's hashFiles must
#   exclude `.gradle/` and `build/` (else a key computed after a build differs).
#
# Fail-CLOSED: no workflow dir, no warm-up workflow, zero lane callers or zero
# saves is an infra error (exit 2), never a silent pass — it almost certainly
# means the parser broke, not that the caches vanished.
#
# Modes:
#   (no args) | --check   scan the real tree; exit 0 in lockstep, 1 on drift.
#   --selftest            dogfood: plant drifted trees -> assert FAIL; an aligned
#                         one -> assert PASS; an empty one -> assert exit 2.
#
# Exit: 0 in lockstep · 1 drift detected · 2 infra error.
# selftest: asserts-failure
# ----------------------------------------------------------------------------
set -uo pipefail

NAME="test-android-gradle-cache-drift"
ROOT="$(git rev-parse --show-toplevel 2>/dev/null || pwd)"
WARM_REL=".github/workflows/android-gradle-cache-warm.yml"

# callers <workflow-file> — print "<prefix> <mode>" for every step that uses the
# shared action. A step is a `- ` list item; it ends at the next line indented at
# or left of its dash. `uses:`, `prefix:` and `mode:` are read from anywhere in the
# step, with quotes and trailing comments stripped, so key order and quoting style
# do not matter.
callers() {
    awk '
        function flush() {
            if (in_item && uses) print (prefix == "" ? "<none>" : prefix), (mode == "" ? "cache" : mode)
            in_item = 0; uses = 0; prefix = ""; mode = ""
        }
        function value(line) {
            sub(/^[ \t]*(- )?[A-Za-z_-]+:[ \t]*/, "", line); sub(/[ \t]+#.*$/, "", line)
            gsub(/["\047]/, "", line); sub(/[ \t]+$/, "", line)
            return line
        }
        {
            line = $0
            if (line ~ /^[ \t]*(#|$)/) next
            match(line, /^[ \t]*/); indent = RLENGTH
            if (in_item && indent <= item_indent) flush()
            if (!in_item && line ~ /^[ \t]*- /) { in_item = 1; item_indent = indent }
            if (!in_item) next
            if (line ~ /^[ \t]*(- )?uses:/ && value(line) == "./.github/actions/android-gradle-cache") uses = 1
            if (line ~ /^[ \t]*(- )?prefix:/) prefix = value(line)
            if (line ~ /^[ \t]*(- )?mode:/) mode = value(line)
        }
        END { flush() }
    ' "$1"
}

# run_check <root> — exit 0 in lockstep, 1 on drift, 2 on infra error.
run_check() {
    local root="$1" wf_dir="$1/.github/workflows" warm="$1/$WARM_REL"
    local f rel prefix mode rc=0 n_lanes=0 n_saves=0 problems=()
    local lanes="" saves=""

    [ -d "$wf_dir" ] || { echo "$NAME: no workflow dir at $wf_dir" >&2; return 2; }
    [ -r "$warm" ] || { echo "$NAME: unreadable warm-up workflow: $WARM_REL" >&2; return 2; }
    command -v awk >/dev/null 2>&1 || { echo "$NAME: awk not on PATH" >&2; return 2; }

    for f in "$wf_dir"/*.yml "$wf_dir"/*.yaml; do
        [ -e "$f" ] || continue
        rel="${f#"$root"/}"
        while read -r prefix mode; do
            [ -n "$prefix" ] || continue
            if [ "$prefix" = "<none>" ]; then
                problems+=("$rel: a step uses the shared action without a prefix:")
                continue
            fi
            if [ "$rel" = "$WARM_REL" ]; then
                if [ "$mode" = "save" ]; then saves+="$prefix"$'\n'; n_saves=$((n_saves + 1)); fi
            elif [ "$mode" = "cache" ]; then
                lanes+="$prefix $rel"$'\n'; n_lanes=$((n_lanes + 1))
            else
                problems+=("$rel: mode '$mode' for prefix '$prefix' outside the warm-up workflow (lanes use the default \"cache\")")
            fi
        done < <(callers "$f")
        # A direct ~/.gradle cache bypasses the shared key (comment lines excluded).
        if grep -nE '^[^#]*\.gradle/caches' "$f" >/dev/null 2>&1; then
            problems+=("$rel: caches .gradle/caches directly; use ./.github/actions/android-gradle-cache")
        fi
    done

    # The shared key must hash source files only. hashFiles matches the .gradle/
    # project dir a build creates against `**/*.gradle` and hashes everything in it,
    # so a key computed after a build would differ from the lanes' pre-build key.
    local action="$root/.github/actions/android-gradle-cache/action.yml" ex
    if [ -r "$action" ]; then
        for ex in '!Source/Mobile/AndroidApp/**/.gradle/**' '!Source/Mobile/AndroidApp/**/build/**'; do
            grep -qF "'$ex'" <<<"$(grep -F 'hashFiles(' "$action")" ||
                problems+=(".github/actions/android-gradle-cache/action.yml: hashFiles lacks the '$ex' exclusion")
        done
    else
        problems+=(".github/actions/android-gradle-cache/action.yml is missing")
    fi

    # Other composite actions must not cache ~/.gradle directly either.
    for f in "$root"/.github/actions/*/action.yml "$root"/.github/actions/*/action.yaml; do
        [ -e "$f" ] || continue
        rel="${f#"$root"/}"
        case "$rel" in .github/actions/android-gradle-cache/*) continue ;; esac
        if grep -nE '^[^#]*\.gradle/caches' "$f" >/dev/null 2>&1; then
            problems+=("$rel: caches .gradle/caches directly; use ./.github/actions/android-gradle-cache")
        fi
    done

    if [ "$n_lanes" -eq 0 ] || [ "$n_saves" -eq 0 ]; then
        echo "$NAME: FAIL — found $n_lanes lane cache step(s) and $n_saves warm-up save(s);" >&2
        echo "    expected at least one of each. The parser is likely broken — fail-closed." >&2
        return 2
    fi

    while read -r prefix rel; do
        [ -n "$prefix" ] || continue
        grep -qxF "$prefix" <<<"$saves" ||
            problems+=("$rel restores prefix '$prefix', which $WARM_REL never saves")
    done <<<"$lanes"
    while read -r prefix; do
        [ -n "$prefix" ] || continue
        grep -qE "^${prefix} " <<<"$lanes" ||
            problems+=("$WARM_REL saves prefix '$prefix', which no lane restores")
    done <<<"$saves"

    if [ "${#problems[@]}" -ne 0 ]; then
        echo "$NAME: FAIL — Android Gradle cache drift:" >&2
        local p
        for p in "${problems[@]}"; do echo "    $p" >&2; done
        rc=1
        echo "Passed: 0  Failed: ${#problems[@]}"
    else
        echo "$NAME: PASS — $n_lanes lane cache step(s), each seeded by $WARM_REL."
        echo "Passed: 1  Failed: 0"
    fi
    return "$rc"
}

# run_selftest — drifted trees must FAIL, an aligned one must PASS, an empty one
# must be an infra error.
run_selftest() {
    local tmp rc=0 got
    tmp="$(mktemp -d)" || { echo "$NAME selftest: mktemp failed" >&2; return 2; }
    trap 'rm -rf "$tmp"' RETURN
    mkdir -p "$tmp/.github/workflows"

    write_lane() { # <file> <prefix>
        cat > "$tmp/.github/workflows/$1" <<WF
jobs:
  a:
    steps:
      - name: Cache Gradle dependencies
        # ~/.gradle/caches in a comment is fine
        uses: ./.github/actions/android-gradle-cache
        with:
          prefix: $2
      - name: Build
        run: ./gradlew assembleDebug
WF
    }
    write_warm() { # <prefix>...
        {
            printf 'jobs:\n  warm:\n    steps:\n'
            local p
            for p in "$@"; do
                printf '      - uses: ./.github/actions/android-gradle-cache\n'
                printf '        with:\n          prefix: %s\n          mode: lookup\n' "$p"
            done
            for p in "$@"; do
                printf '      - name: Save %s\n' "$p"
                printf '        uses: ./.github/actions/android-gradle-cache\n'
                printf '        with:\n          prefix: "%s"\n          mode: save\n' "$p"
            done
        } > "$tmp/$WARM_REL"
    }
    expect() { # <want-exit> <label>
        run_check "$tmp" >/dev/null 2>&1
        got=$?
        if [ "$got" -ne "$1" ]; then
            echo "$NAME selftest: FAIL — $2: exit $got, want $1" >&2
            rc=1
        fi
    }

    mkdir -p "$tmp/.github/actions/android-gradle-cache"
    write_action() { # [exclusions...]
        local pats="'Source/Mobile/AndroidApp/**/*.gradle'" e
        for e in "$@"; do pats+=", '$e'"; done
        # shellcheck disable=SC2016  # a literal GitHub expression, not a shell one
        printf '        GRADLE_FILES_HASH: ${{ hashFiles(%s) }}\n' "$pats" \
            > "$tmp/.github/actions/android-gradle-cache/action.yml"
    }
    write_action '!Source/Mobile/AndroidApp/**/.gradle/**' '!Source/Mobile/AndroidApp/**/build/**'

    # ALIGNED: two lanes, both seeded.
    write_lane apk.yml apk
    write_lane emu.yml emulator
    write_warm apk emulator
    expect 0 "aligned tree wrongly flagged"

    # selftest: asserts-failure — a lane restores an unseeded prefix.
    write_warm apk
    expect 1 "unseeded lane prefix not detected"

    # Warm-up seeds a prefix no lane restores.
    write_warm apk emulator orphan
    expect 1 "orphan warm-up save not detected"

    # A direct ~/.gradle cache step bypassing the shared action.
    write_warm apk emulator
    cat > "$tmp/.github/workflows/direct.yml" <<'WF'
jobs:
  b:
    steps:
      - uses: actions/cache@v5
        with:
          path: ~/.gradle/caches
          key: gradle-x
WF
    expect 1 "direct .gradle/caches step not detected"
    rm -f "$tmp/.github/workflows/direct.yml"

    # The shared key loses its .gradle/ exclusion (build state leaks into the key).
    write_action '!Source/Mobile/AndroidApp/**/build/**'
    expect 1 "missing .gradle/ hashFiles exclusion not detected"
    write_action '!Source/Mobile/AndroidApp/**/.gradle/**'
    expect 1 "missing build/ hashFiles exclusion not detected"
    write_action '!Source/Mobile/AndroidApp/**/.gradle/**' '!Source/Mobile/AndroidApp/**/build/**'

    # Another composite action caching ~/.gradle directly.
    mkdir -p "$tmp/.github/actions/other"
    printf 'runs:\n  using: composite\n  steps:\n    - uses: actions/cache@v5\n      with:\n        path: ~/.gradle/caches\n        key: k\n' \
        > "$tmp/.github/actions/other/action.yml"
    expect 1 "direct .gradle/caches in a composite action not detected"
    rm -rf "$tmp/.github/actions/other"

    # A lane using a non-cache mode.
    cat > "$tmp/.github/workflows/emu.yml" <<'WF'
jobs:
  a:
    steps:
      - uses: ./.github/actions/android-gradle-cache
        with:
          prefix: emulator
          mode: restore
WF
    expect 1 "lane with a non-cache mode not detected"

    # A quoted `uses:` with a trailing comment and `with:` before `uses:` still
    # counts as a lane: its unseeded prefix must be flagged.
    cat > "$tmp/.github/workflows/quoted.yml" <<'WF'
on:
  push:
    paths:
    - "x/**"
jobs:
  c:
    steps:
      - with:
          prefix: 'lint'
        uses: "./.github/actions/android-gradle-cache" # shared cache
WF
    expect 1 "quoted, reordered lane step not detected"
    rm -f "$tmp/.github/workflows/quoted.yml"

    # ZERO lane callers -> infra error (exit 2), not a silent pass.
    rm -f "$tmp/.github/workflows/apk.yml" "$tmp/.github/workflows/emu.yml"
    expect 2 "zero lane callers not treated as infra error"

    if [ "$rc" -eq 0 ]; then
        echo "$NAME selftest: PASS"
        echo "Passed: 1  Failed: 0"
    else
        echo "Passed: 0  Failed: 1"
    fi
    return "$rc"
}

case "${1:---check}" in
    --check) run_check "$ROOT" ;;
    --selftest) run_selftest ;;
    -h|--help) sed -n '2,34p' "$0" ;;
    *) echo "usage: $0 [--check|--selftest]" >&2; exit 2 ;;
esac
