#!/usr/bin/env bats
# scripts/ci/compile-dx12-only-objects.sh: which objects it asks for, and that it never
# passes without having compiled something. `cmake` is a stub that prints a Ninja target
# list with Windows line ends and records the build call.

setup() {
    ROOT="$(git -C "$BATS_TEST_DIRNAME" rev-parse --show-toplevel)"
    R="$BATS_TEST_TMPDIR/repo"
    mkdir -p "$R/scripts/ci" "$R/Source/Core/src/Ui" "$R/build" "$BATS_TEST_TMPDIR/bin"
    cp "$ROOT/scripts/ci/compile-dx12-only-objects.sh" "$R/scripts/ci/"
    echo '#if defined(SMATCHET_EMBEDDED_IN_UNREAL)' > "$R/Source/Core/src/Ui/Menu.cpp"
    echo 'int x;' > "$R/Source/Core/src/Ui/Plain.cpp"
    touch "$R/build/build.ninja"
    export CALLS="$BATS_TEST_TMPDIR/calls" GRAPH="$BATS_TEST_TMPDIR/graph" BUILD_RC=0
    cat > "$BATS_TEST_TMPDIR/bin/cmake" <<'S'
#!/usr/bin/env bash
if [[ "$*" == *"-t targets all" ]]; then sed 's/$/\r/' "$GRAPH"; exit 0; fi
echo "$*" >> "$CALLS"
exit "$BUILD_RC"
S
    chmod +x "$BATS_TEST_TMPDIR/bin/cmake"
    PATH="$BATS_TEST_TMPDIR/bin:$PATH"
    cat > "$GRAPH" <<'G'
CMakeFiles/SmatchetStandalone.dir/Source/Core/src/Ui/Menu.cpp.obj: CXX_COMPILER__a
CMakeFiles/SmatchetCore_DX12.dir/Source/Core/src/Ui/Menu.cpp.obj: CXX_COMPILER__b
CMakeFiles/SmatchetCore_DX12.dir/Source/Core/src/Ui/Plain.cpp.obj: CXX_COMPILER__b
CMakeFiles\SmatchetImGuiHost_DX12.dir\Source\Core\src\Ui\Host.cpp.obj: CXX_COMPILER__c
CMakeFiles/SmatchetPlugin_LuaConsole_DX12.dir/Source/Plugins/LuaConsole/L.cpp.obj: CXX_COMPILER__d
CMakeFiles/SmatchetPlugin_LuaConsole.dir/Source/Plugins/LuaConsole/L.cpp.obj: CXX_COMPILER__e
SmatchetImGuiHost_DX12.lib: CXX_STATIC_LIBRARY_LINKER__c
G
}

go() { run bash "$R/scripts/ci/compile-dx12-only-objects.sh" "$R/build"; echo "$output"; }

@test "compiles the host, the DX12 plugins and the core sources with Unreal code, nothing else" {
    go
    [ "$status" -eq 0 ]
    [ "$(cat "$CALLS")" = "--build $R/build --target CMakeFiles/SmatchetImGuiHost_DX12.dir/Source/Core/src/Ui/Host.cpp.obj CMakeFiles/SmatchetPlugin_LuaConsole_DX12.dir/Source/Plugins/LuaConsole/L.cpp.obj CMakeFiles/SmatchetCore_DX12.dir/Source/Core/src/Ui/Menu.cpp.obj -- -k 0" ]
}

@test "a failed compile fails the script" {
    BUILD_RC=1 go
    [ "$status" -ne 0 ]
    [[ "$output" != *"compiled."* ]]
}

@test "fails when the graph has no host object" {
    sed -i '/ImGuiHost_DX12.dir/d' "$GRAPH"
    go
    [ "$status" -eq 1 ]
    [ ! -e "$CALLS" ]
}

@test "fails when no source has Unreal code, or such a source is not in the core library" {
    sed -i '/Core_DX12.*Menu/d' "$GRAPH"
    go
    [ "$status" -eq 1 ]
    [[ "$output" == *"Menu.cpp is not in SmatchetCore_DX12"* ]]
    echo > "$R/Source/Core/src/Ui/Menu.cpp"
    go
    [ "$status" -eq 1 ]
    [ ! -e "$CALLS" ]
}

@test "refuses a directory that is not configured" {
    rm "$R/build/build.ninja"
    go
    [ "$status" -eq 2 ]
}

@test "the packaging job runs it on the build directory it configures" {
    job="$(sed -n '/^  packaging-graph-smoke:/,/^  [a-z].*:$/p' "$ROOT/.github/workflows/build-and-test.yml")"
    grep -q 'cmake --preset ninja-iter-unreal-msvc' <<<"$job"
    grep -q 'run: bash scripts/ci/compile-dx12-only-objects.sh build/ninja-iter-unreal-msvc$' <<<"$job"
}
