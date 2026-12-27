#!/usr/bin/env bats
# run_clang_tidy_config.bats: scripts/dev/local/run-clang-tidy.sh never lints with a config clang-tidy rejected.
#
# clang-tidy prints "Error parsing" for a config key its version does not know, then falls back to its default checks
# (backlog tooling 2026-12-24-clang-tidy-18-ignores-project-config). The cases run the real script in a scratch tree
# against a stub clang-tidy; the last one gives the project's own .clang-tidy to the installed clang-tidy.

# Empty until set: teardown deletes it, also when setup skips or fails.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/run-clang-tidy.XXXXXX")"
    mkdir -p "$SANDBOX/scripts/dev/local" "$SANDBOX/Source/Core" "$SANDBOX/Source/Plugins" "$SANDBOX/build/db"
    cp "$REPO_ROOT/scripts/dev/local/run-clang-tidy.sh" "$SANDBOX/scripts/dev/local/"
    : > "$SANDBOX/Source/Core/a.cpp"
    echo '[]' > "$SANDBOX/build/db/compile_commands.json"
    export STUB_LOG="$SANDBOX/calls"
    : > "$STUB_LOG"
    cat > "$SANDBOX/clang-tidy-stub" <<'STUB'
#!/usr/bin/env bash
case " $* " in
    *" --dump-config "*) [ "${STUB_BAD_CONFIG:-0}" = 1 ] && echo "Error parsing .clang-tidy: Invalid argument" >&2; exit 0 ;;
esac
printf '%s\n' "$*" >> "$STUB_LOG"
STUB
    chmod +x "$SANDBOX/clang-tidy-stub"
}

teardown() {
    rm -rf "$SANDBOX"
}

_run_script() {
    run env "$@" bash "$SANDBOX/scripts/dev/local/run-clang-tidy.sh" --build-dir build/db \
        --clang-tidy "$SANDBOX/clang-tidy-stub"
    echo "$output"
}

@test "a config clang-tidy cannot parse fails the run before any file is linted" {
    _run_script STUB_BAD_CONFIG=1
    [ "$status" -eq 1 ]
    [[ "$output" == *"Error parsing"* ]]
    [ ! -s "$STUB_LOG" ]
}

@test "a readable config lints the tree" {
    _run_script
    [ "$status" -eq 0 ]
    [ "$(grep -c 'a\.cpp' "$STUB_LOG")" -eq 1 ]
}

@test "the project's .clang-tidy has no key clang-tidy 18 rejects, and filters headers out" {
    # Checked by name too: a newer clang-tidy on this host would accept the key.
    [ "$(grep -c '^ExcludeHeaderFilterRegex:' "$REPO_ROOT/.clang-tidy")" -eq 0 ]
    [ "$(grep -c "^HeaderFilterRegex: ''\$" "$REPO_ROOT/.clang-tidy")" -eq 1 ]
}

@test "the project's .clang-tidy keeps its checks on the installed clang-tidy" {
    command -v clang-tidy >/dev/null 2>&1 || skip "clang-tidy not on PATH"
    cp "$REPO_ROOT/.clang-tidy" "$SANDBOX/.clang-tidy"
    run bash -c 'cd "$1" && clang-tidy --dump-config' _ "$SANDBOX"
    echo "$output"
    [[ "$output" != *"Error parsing"* ]]
    [[ "$output" == *"misc-unused-using-decls"* ]]
}
