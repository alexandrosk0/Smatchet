#!/usr/bin/env bats
# check_operand_order.bats — which files scripts/dev/check-operand-order.py checks and how it
# fails, with a stand-in for clang-query. The query itself is tested with the real tool:
# `check-operand-order.py --selftest`, in the Linux compile job.

REPO_TMP=""

setup() {
    ROOT="$(git rev-parse --show-toplevel)"
    REPO_TMP="$(cd "$(mktemp -d)" && pwd -P)"
    git init --quiet -b develop "$REPO_TMP"
    git -C "$REPO_TMP" config user.email t@t
    git -C "$REPO_TMP" config user.name t
    mkdir -p "$REPO_TMP"/{scripts/dev,tests/Core,tests/ui,tests/lint,Source,build/posix-core-check,bin}
    cp "$ROOT"/scripts/dev/check-operand-order.{py,query} "$REPO_TMP/scripts/dev/"
    cp "$ROOT/tests/lint/operand_order.cases.cpp" "$REPO_TMP/tests/lint/"
    printf 'build/\nbin/\n' > "$REPO_TMP/.gitignore"
    local f entries=""
    for f in tests/Core/a.test.cpp tests/Core/b.test.cpp tests/ui/c.test.cpp Source/d.cpp; do
        echo "int x;" > "$REPO_TMP/$f"
        [ "$f" = tests/ui/c.test.cpp ] ||
            entries+="{\"directory\":\"$REPO_TMP\",\"file\":\"$REPO_TMP/$f\",\"command\":\"c++ $f\"},"
    done
    echo "[${entries%,}]" > "$REPO_TMP/build/posix-core-check/compile_commands.json"
    git -C "$REPO_TMP" add -A
    git -C "$REPO_TMP" commit --quiet -m base
    git -C "$REPO_TMP" branch base-ref

    # The stand-in notes the file it was given and flags each line that says BAD.
    cat > "$REPO_TMP/bin/clang-query" <<'FAKE'
#!/usr/bin/env bash
file="${!#}"
echo "$file" >> "$(dirname "$0")/calls"
grep -n BAD "$file" | sed -E "s|^([0-9]+):.*|$file:\1:5: note: \"comparison\" binds here|"
if grep -q BROKEN "$file"; then echo "$file:1:1: error: unknown type name 'Foo'"; fi
printf '0 matches.\n0 matches.\n1 match.\n'
if ! grep -q SHORT "$file"; then echo "0 matches."; fi
FAKE
    chmod +x "$REPO_TMP/bin/clang-query"
    export CLANG_QUERY="$REPO_TMP/bin/clang-query"
    CHECK="$REPO_TMP/scripts/dev/check-operand-order.py"
}

teardown() {
    [ -z "$REPO_TMP" ] || rm -rf -- "$REPO_TMP"
}

calls() {
    sed "s|^$REPO_TMP/||" "$REPO_TMP/bin/calls" 2>/dev/null | sort
}

@test "--base checks committed, uncommitted and new test files, and nothing else" {
    echo "int y; // BAD" >> "$REPO_TMP/tests/Core/a.test.cpp"
    echo "int y;" >> "$REPO_TMP/Source/d.cpp"
    git -C "$REPO_TMP" commit --quiet -am change
    echo "int z;" >> "$REPO_TMP/tests/Core/b.test.cpp"
    echo "int n;" > "$REPO_TMP/tests/Core/new.test.cpp"
    run python3 "$CHECK" --base base-ref
    [ "$status" -eq 1 ]
    [[ "$output" == *"tests/Core/a.test.cpp:2: int y; // BAD"* ]]
    [[ "$output" == *"left out: "*"tests/Core/new.test.cpp"* ]]
    [ "$(calls)" = $'tests/Core/a.test.cpp\ntests/Core/b.test.cpp' ]
}

@test "--base names a changed file the build does not compile, and passes" {
    echo "int y; // BAD" >> "$REPO_TMP/tests/ui/c.test.cpp"
    run python3 "$CHECK" --base base-ref
    [ "$status" -eq 0 ]
    [[ "$output" == *"left out: "*"tests/ui/c.test.cpp"* ]]
    [ -z "$(calls)" ]
}

@test "--base passes a deleted test file" {
    git -C "$REPO_TMP" rm --quiet tests/Core/a.test.cpp
    git -C "$REPO_TMP" commit --quiet -m delete
    run python3 "$CHECK" --base base-ref
    [ "$status" -eq 0 ]
}

@test "--all checks every compiled test file" {
    run python3 "$CHECK" --all
    [ "$status" -eq 0 ]
    [ "$(calls)" = $'tests/Core/a.test.cpp\ntests/Core/b.test.cpp' ]
}

@test "a file clang-query could not read is an error, not a pass" {
    echo BROKEN >> "$REPO_TMP/tests/Core/a.test.cpp"
    run python3 "$CHECK" --all
    [ "$status" -eq 2 ]
    [[ "$output" == *"could not read"*"unknown type name"* ]]
}

@test "a query that did not run is an error, not a pass" {
    echo SHORT >> "$REPO_TMP/tests/Core/a.test.cpp"
    run python3 "$CHECK" --all
    [ "$status" -eq 2 ]
}

@test "no clang-query, no build directory, an unknown base or an unknown file is an error" {
    CLANG_QUERY="$REPO_TMP/bin/none" run python3 "$CHECK" --all
    [ "$status" -eq 2 ]
    run python3 "$CHECK" --all --build-dir build/none
    [ "$status" -eq 2 ]
    run python3 "$CHECK" --base no-such-ref
    [ "$status" -eq 2 ]
    run python3 "$CHECK" tests/Core/typo.test.cpp
    [ "$status" -eq 2 ]
}

@test "--selftest fails when the query finds nothing" {
    run python3 "$CHECK" --selftest
    [ "$status" -eq 1 ]
    [[ "$output" == *FAIL* ]]
}
