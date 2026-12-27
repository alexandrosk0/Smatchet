#!/usr/bin/env bats
#
# android_gradle_cache_action.bats: which cache entries the shared Android Gradle
# cache action asks for. It runs the action's own key step, taken from action.yml.
# GitHub evicts entries one by one when the repository is over its cache quota, so
# one lane's entry can be gone while the other's, with the same content, is there.

setup() {
    REPO_ROOT="$(cd "$BATS_TEST_DIRNAME/../.." && pwd)"
    ACTION="$REPO_ROOT/.github/actions/android-gradle-cache/action.yml"
    PY="$(command -v python3 || command -v python)" || skip "no Python"
    "$PY" -c 'import yaml' 2>/dev/null || skip "no PyYAML"
    "$PY" - "$ACTION" > "$BATS_TEST_TMPDIR/key-step.sh" <<'PYEOF'
import sys, yaml
steps = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["runs"]["steps"]
print(next(s["run"] for s in steps if s.get("id") == "key"))
PYEOF
    export GITHUB_OUTPUT="$BATS_TEST_TMPDIR/out" RUNNER_OS=Linux GRADLE_FILES_HASH=abc123 MODE=cache EXPECTED_KEY=""
    : > "$GITHUB_OUTPUT"
}

# The value of the step's multi-line `restore-keys` output.
restore_keys() { sed -n '/^restore-keys<</,/^RESTORE_KEYS$/p' "$GITHUB_OUTPUT" | sed '1d;$d'; }

@test "the emulator lane falls back to the APK lane's entry for the same Gradle files, then to older ones" {
    PREFIX=emulator run bash "$BATS_TEST_TMPDIR/key-step.sh"
    [ "$status" -eq 0 ]
    grep -qx "key=gradle-emulator-Linux-abc123" "$GITHUB_OUTPUT"
    [ "$(restore_keys)" = "$(printf '%s\n' gradle-apk-Linux-abc123 gradle-emulator-Linux- gradle-apk-Linux-)" ]
}

@test "the APK lane falls back to the emulator lane's entry the same way" {
    PREFIX=apk run bash "$BATS_TEST_TMPDIR/key-step.sh"
    [ "$status" -eq 0 ]
    grep -qx "key=gradle-apk-Linux-abc123" "$GITHUB_OUTPUT"
    [ "$(restore_keys)" = "$(printf '%s\n' gradle-emulator-Linux-abc123 gradle-apk-Linux- gradle-emulator-Linux-)" ]
}

@test "a prefix without a sibling falls back to its own entries only" {
    PREFIX=lint run bash "$BATS_TEST_TMPDIR/key-step.sh"
    [ "$status" -eq 0 ]
    [ "$(restore_keys)" = "gradle-lint-Linux-" ]
}

@test "both restoring steps use that list" {
    [ "$(grep -c 'restore-keys: \${{ steps.key.outputs.restore-keys }}' "$ACTION")" -eq 2 ]
}
