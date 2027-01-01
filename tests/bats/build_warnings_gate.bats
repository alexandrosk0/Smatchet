#!/usr/bin/env bats
# tests/bats/build_warnings_gate.bats
# ----------------------------------------------------------------------------
# Bats tests for scripts/dev/test-build-warnings.sh — the toolchain-aware
# unused-warning matcher.
#
# Regression guard for the format-blind gate (historical-review CRITICAL #86):
# the default ninja-iter-msvc preset builds with cl.exe, whose diagnostics carry
# MSVC codes (warning C4101/C4189/C4505), never GCC's "[-Wunused-..]" tag — so a
# GCC-only grep made the gate permanently report "Passed: 1" under MSVC.
#
# Drives the matcher via SMATCHET_WARN_LOG_OVERRIDE (scan a fixture log, skip the
# build) so no compiler is required.
#
# Requires: bash, bats.
# ----------------------------------------------------------------------------

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    GATE="$REPO_ROOT/scripts/dev/test-build-warnings.sh"
    LOGFILE="$BATS_TEST_TMPDIR/warn.log"
}

# Write the given lines to the fixture log and run the gate against it.
run_gate() {
    printf '%s\n' "$@" > "$LOGFILE"
    SMATCHET_WARN_LOG_OVERRIDE="$LOGFILE" run bash "$GATE"
}

@test "MSVC C4101 (unused variable) on owned Core path fails" {
    run_gate "../../Source/Core/src/Tracker/JiraClient.cpp(42): warning C4101: 'x': unreferenced local variable"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 1"* ]]
}

@test "MSVC C4505 (unused function) on owned Standalone path fails" {
    run_gate "../../Source/Standalone/main.cpp(9): warning C4505: 'helper': unreferenced local function has been removed"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 1"* ]]
}

@test "MSVC C4189 (unused-but-set) on owned Plugins path fails" {
    run_gate "../../Source/Plugins/Mcp/McpServer.cpp(7): warning C4189: 'tmp': local variable is initialized but not referenced"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 1"* ]]
}

@test "MSVC warning with backslash path separator still matches owned path" {
    run_gate '..\..\Source\Core\src\Sync\TicketSyncService.cpp(3): warning C4101: '"'"'n'"'"': unreferenced local variable'
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 1"* ]]
}

@test "GCC/Clang [-Wunused-variable] tag on owned path still fails (regression)" {
    run_gate "../../Source/Core/src/Config/ConfigStore.cpp:11:9: warning: unused variable 'q' [-Wunused-variable]"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 1"* ]]
}

@test "two owned unused warnings report Failed: 2" {
    run_gate \
        "../../Source/Core/src/Tracker/JiraClient.cpp(42): warning C4101: 'x': unreferenced local variable" \
        "../../Source/Core/src/Tracker/PlaneClient.cpp(8): warning C4189: 'y': local variable is initialized but not referenced"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Failed: 2"* ]]
}

@test "MSVC C4101 under _deps/ (upstream) is excluded" {
    run_gate "build/ninja-iter-msvc/_deps/cpr-src/foo.cpp(5): warning C4101: 'z': unreferenced local variable"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 1"* ]]
}

@test "MSVC C4101 on a non-owned path (ThirdParty) is excluded" {
    run_gate "../../ThirdParty/whatever/foo.cpp(5): warning C4101: 'z': unreferenced local variable"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 1"* ]]
}

@test "a non-unused MSVC warning (C4244) on an owned path does not fail" {
    run_gate "../../Source/Core/src/Tracker/JiraClient.cpp(42): warning C4244: 'argument': conversion from 'int' to 'short'"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 1"* ]]
}

@test "clean log passes" {
    run_gate "[120/120] Linking CXX executable SmatchetStandalone.exe"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 1"* ]]
}

@test "missing override log exits 2" {
    SMATCHET_WARN_LOG_OVERRIDE="$BATS_TEST_TMPDIR/does-not-exist.log" run bash "$GATE"
    [ "$status" -eq 2 ]
}

# ----------------------------------------------------------------------------
# The warning flags per target: check-warning-flags.py on fixture databases, and the call of it from the gate.
# ----------------------------------------------------------------------------

CL_FLAGS='/W4 /utf-8 /permissive- /Zc:__cplusplus /Zc:inline /we4263 /we4264 /we4265 /we4287 /we4296 /we4311 /we4555 /we4826 /we4905 /we4906 /we4928 /we5038'
CL_ONLY='/Zc:throwingNew /external:W0 /external:anglebrackets'
S0_FLAGS='-Wformat=2 -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough -Wvla'
GNU_FLAGS="-Wall -Wextra -std=c++14 $S0_FLAGS -Werror"

# database <target> <source below the repository> <command up to -c>: writes one entry to $DB.
database() {
    DB="${DB:-$BATS_TEST_TMPDIR/compile_commands.json}"
    mkdir -p "$(dirname "$DB")"
    printf '[{"directory":"/repo/build","file":"/repo/%s","command":"%s -o CMakeFiles/%s.dir/x.o -c /repo/%s"}]\n' \
        "$2" "$3" "$1" "$2" > "$DB"
}

check_flags() {
    run python3 "$REPO_ROOT/scripts/dev/check-warning-flags.py" --repo /repo "$@" "$DB"
}

@test "flags: a target with every flag passes, for each compiler" {
    database SmatchetCore Source/Core/src/a.cpp "/usr/bin/ccache /usr/bin/clang++-18 $GNU_FLAGS"
    check_flags --require SmatchetCore
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp "/usr/bin/g++-13 $GNU_FLAGS"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp "C:/VC/bin/cl.exe /nologo $CL_FLAGS $CL_ONLY /WX"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp "C:/LLVM/bin/clang-cl.exe $CL_FLAGS $S0_FLAGS /WX"
    check_flags
    [ "$status" -eq 0 ]
}

@test "flags: each missing flag is reported by name" {
    local flag commands=0
    for flag in $GNU_FLAGS; do
        database SmatchetCore Source/Core/src/a.cpp "/usr/bin/g++ $(printf '%s ' $GNU_FLAGS | sed "s|$flag ||")"
        check_flags
        [ "$status" -eq 1 ]
        [[ "$output" == *"missing $flag "* ]]
        commands=$((commands + 1))
    done
    for flag in $CL_FLAGS $CL_ONLY /WX; do
        database SmatchetCore Source/Core/src/a.cpp "cl.exe $(printf '%s ' $CL_FLAGS $CL_ONLY /WX | sed "s|$flag ||")"
        check_flags
        [ "$status" -eq 1 ]
        [[ "$output" == *"missing $flag "* ]]
        commands=$((commands + 1))
    done
    [ "$commands" -eq 30 ]
}

@test "flags: a test target may report only on cl.exe, and nowhere else" {
    database SmatchetTests tests/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /bigobj"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetTests tests/a.cpp "clang-cl.exe $CL_FLAGS $S0_FLAGS"
    check_flags
    [ "$status" -eq 1 ]
    [[ "$output" == *"missing /WX "* ]]
}

@test "flags: the large test target needs /bigobj on cl.exe, and nothing else does" {
    database SmatchetTests tests/a.cpp "cl.exe $CL_FLAGS $CL_ONLY"
    check_flags
    [ "$status" -eq 1 ]
    [[ "$output" == *"missing /bigobj "* ]]
    database SmatchetTests tests/a.cpp "cl.exe $CL_FLAGS $CL_ONLY -bigobj"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetTests tests/a.cpp "clang-cl.exe $CL_FLAGS $S0_FLAGS /WX"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetLuaTests tests/Lua/a.cpp "cl.exe $CL_FLAGS $CL_ONLY"
    check_flags
    [ "$status" -eq 0 ]
}

@test "flags: a switch that turns warnings off is reported" {
    local switch
    for switch in -w -Wno-error -Wno-vla -Wno-error=format -Wno-everything --no-warnings -Wp,-w '\"-Wno-vla\"'; do
        database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS $switch"
        check_flags
        [ "$status" -eq 1 ]
        switch="${switch//\\\"/}"
        [[ "$output" == *"has ${switch%% *} "* ]]
    done
    for switch in /w /W0 /W1 -W3 /WX- /wd4265 /w44265 -wd5038 '/wd 4265' '\"/wd4265\"'; do
        database SmatchetCore Source/Core/src/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /WX $switch"
        check_flags
        [ "$status" -eq 1 ]
        switch="${switch//\\\"/}"
        [[ "$output" == *"has ${switch%% *} "* ]]
    done
    database SmatchetStandalone tests/ui/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /WX /wd4127"
    check_flags
    [ "$status" -eq 0 ]
}

@test "flags: a later switch that overrides a required one is reported" {
    local switch
    for switch in -std=gnu++17 -std=c++17 -Wformat=0 -Wformat=1 -Wformat -Werror=format -Wimplicit-fallthrough=0 \
        -Woverloaded-virtual=1 --std=gnu++17 '--std gnu++17' -ansi; do
        database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS $switch"
        check_flags
        [ "$status" -eq 1 ]
        [[ "$output" == *"is overridden by ${switch%% *} "* ]]
    done
    for switch in /permissive -permissive /external:W3 /std:c++17 -std:c++latest; do
        database SmatchetCore Source/Core/src/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /WX $switch"
        check_flags
        [ "$status" -eq 1 ]
        [[ "$output" == *"is overridden by $switch "* ]]
    done
    for switch in /wo4265 /Zc:inline- -Zc:__cplusplus- /Zc:throwingNew- /Wv:18; do
        database SmatchetCore Source/Core/src/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /WX $switch"
        check_flags
        [ "$status" -eq 1 ]
        switch="${switch//\\\"/}"
        [[ "$output" == *"has ${switch%% *} "* ]]
    done
    for switch in /clang:-Wno-vla /clang:-Wformat=1 /clang:-std=gnu++17 '-Xclang -std=gnu++17'; do
        database SmatchetCore Source/Core/src/a.cpp "clang-cl.exe $CL_FLAGS $S0_FLAGS /WX $switch"
        check_flags
        [ "$status" -eq 1 ]
        [[ "$output" == *"${switch##* } "* ]]
    done
}

@test "flags: a weaker switch before the required one is no finding" {
    database SmatchetCore Source/Core/src/a.cpp "g++ -std=gnu++17 -Wformat -Werror=format -Werror=format-nonliteral $GNU_FLAGS -stdlib=libc++"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp "clang-cl.exe $CL_FLAGS $S0_FLAGS /WX -clang:-std=c++14"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp "cl.exe /permissive $CL_FLAGS $CL_ONLY /WX -std:c++14"
    check_flags
    [ "$status" -eq 0 ]
}

@test "flags: a quoted path with a space and an escaped quote are read right" {
    DB="$BATS_TEST_TMPDIR/quoted.json"
    printf '%s' '[{"directory":"D:\\my repo\\build","file":"D:\\my repo\\Source\\a.cpp",' \
        '"command":"\"C:\\Program Files\\VC\\cl.exe\" -DX=\\\"a b.h\\\" -I\"D:\\my repo\\Source\\inc\" ' \
        "$CL_FLAGS $CL_ONLY /WX " '-I\"D:\\my repo\\.fetchcontent-src\\json\" /FoCMakeFiles\\T.dir\\a.obj"}]' > "$DB"
    run python3 "$REPO_ROOT/scripts/dev/check-warning-flags.py" --repo 'D:/my repo' "$DB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"T ("*"D:/my repo/.fetchcontent-src/json"* ]]
    [[ "$output" != *"missing"* ]]
}

@test "flags: a third-party directory must be a system one, and ours must not be" {
    database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS -I/repo/.fetchcontent-src/json-src/include"
    check_flags
    [ "$status" -eq 1 ]
    [[ "$output" == *"third-party directory is not a system directory"*"json-src"* ]]
    database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS -I/elsewhere/json-src/include"
    check_flags
    [ "$status" -eq 1 ]
    [[ "$output" == *"third-party directory is not a system directory"*"/elsewhere"* ]]
    database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS -isystem /repo/Source/Core/include"
    check_flags
    [ "$status" -eq 1 ]
    [[ "$output" == *"first-party directory is a system directory"* ]]
    database SmatchetCore Source/Core/src/a.cpp "cl.exe $CL_FLAGS $CL_ONLY /WX -external:I/repo/.fetchcontent-msvc/json-src/include"
    check_flags
    [ "$status" -eq 0 ]
    database SmatchetCore Source/Core/src/a.cpp \
        "g++ $GNU_FLAGS -I/repo/Source/Core/include -I/repo/build/generated -isystem /repo/.fetchcontent-src/json-src/include"
    check_flags
    [ "$status" -eq 0 ]
}

@test "flags: a checkout below a directory with a third-party name is still ours" {
    database SmatchetCore Source/Core/src/a.cpp \
        "g++ $GNU_FLAGS -I/repo/Source/Core/include -I/repo/build/generated -isystem /repo/build/_deps/json-src/include"
    sed -i 's|/repo/|/x/ThirdParty/Smatchet/|g' "$DB"
    run python3 "$REPO_ROOT/scripts/dev/check-warning-flags.py" --repo /x/ThirdParty/Smatchet "$DB"
    [ "$status" -eq 0 ]
    sed -i 's|-Wvla||' "$DB"
    run python3 "$REPO_ROOT/scripts/dev/check-warning-flags.py" --repo /x/ThirdParty/Smatchet "$DB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"missing -Wvla "* ]]
}

@test "flags: a required target that nothing compiles, and an empty or unreadable database, fail" {
    database SmatchetCore Source/Core/src/a.cpp "g++ $GNU_FLAGS"
    check_flags --require SmatchetTests
    [ "$status" -eq 1 ]
    [[ "$output" == *"SmatchetTests: not compiled"* ]]
    database glfw Source/Core/ThirdParty/x/a.cpp "g++ -w"
    check_flags
    [ "$status" -eq 2 ]
    printf 'not json' > "$DB"
    check_flags
    [ "$status" -eq 2 ]
}

# A copy of the two scripts in a repository of its own, with a cmake that does nothing.
gate_copy() {
    COPY="$BATS_TEST_TMPDIR/copy"
    mkdir -p "$COPY/scripts/dev" "$COPY/bin" "$COPY/build/ninja-iter-msvc" "$COPY/build/ninja-test-msvc"
    cp "$GATE" "$REPO_ROOT/scripts/dev/check-warning-flags.py" "$COPY/scripts/dev/"
    printf '#!/bin/sh\nexit 0\n' > "$COPY/bin/cmake"
    chmod +x "$COPY/bin/cmake"
    : > "$COPY/build/ninja-iter-msvc/build.ninja"
    DB="$COPY/build/ninja-iter-msvc/compile_commands.json"
    database SmatchetStandalone Source/Standalone/main.cpp "g++ $GNU_FLAGS"
    sed -i "s|/repo/|$COPY/|g" "$DB"
}

@test "gate: checks the flags of both presets, and fails when a test target lacks one" {
    gate_copy
    DB="$COPY/build/ninja-test-msvc/compile_commands.json"
    database SmatchetTests tests/a.cpp "g++ $GNU_FLAGS"
    sed -i "s|/repo/|$COPY/|g" "$DB"
    PATH="$COPY/bin:$PATH" CI=true run bash "$COPY/scripts/dev/test-build-warnings.sh"
    [ "$status" -eq 0 ]
    [[ "$output" == *"2 first-party target(s)"*"Passed: 1  Failed: 0"* ]]
    sed -i "s| -Wvla||" "$DB"
    PATH="$COPY/bin:$PATH" CI=true run bash "$COPY/scripts/dev/test-build-warnings.sh"
    [ "$status" -eq 1 ]
    [[ "$output" == *"missing -Wvla"*"Passed: 0  Failed: 1"* ]]
}

@test "gate: an unconfigured test preset fails in CI and is a note elsewhere" {
    gate_copy
    PATH="$COPY/bin:$PATH" CI=true run bash "$COPY/scripts/dev/test-build-warnings.sh"
    [ "$status" -eq 2 ]
    PATH="$COPY/bin:$PATH" CI= run bash "$COPY/scripts/dev/test-build-warnings.sh"
    [ "$status" -eq 0 ]
    [[ "$output" == *"are not checked"* ]]
}
