#!/usr/bin/env bats
#
# dx12_bounded_waits.bats — how long the standalone DX12 renderer may wait for the GPU.
#
# The render loop and the shutdown wait on the UI thread. A GPU that never finished a frame held that
# thread in an unlimited wait, so the app never saw its quit request (#3479).
#
# Build-free: a text check, because the DX12 half of the file compiles only on Windows. What a wait
# result leads to is tested in tests/Core/Dx12GpuWaitPure.test.cpp. This check does not see waits
# inside the vendored ImGui backend.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    BOOTSTRAP="${REPO_ROOT}/Source/Standalone/Dx12Bootstrap.cpp"
}

# waits <file>
# Prints `waits=<n> unlimited=<n>`: calls of WaitForSingleObject / WaitForMultipleObjects (and their
# Ex forms), and uses of INFINITE. `//` comments do not count. Exit 2 when the file holds no wait.
waits() {
    awk '
        {
            sub(/\/\/.*/, "")
            total += gsub(/WaitFor(Single|Multiple)Objects?(Ex)?\(/, "&")
            unlimited += gsub(/(^|[^A-Za-z0-9_])INFINITE([^A-Za-z0-9_]|$)/, "&")
        }
        END {
            if (total == 0) { print "parse rot: no wait was found"; exit 2 }
            printf "waits=%d unlimited=%d\n", total, unlimited
        }
    ' "$1"
}

@test "the standalone DX12 renderer waits for the GPU without a limit in two places" {
    run waits "$BOOTSTRAP"
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$output" = "waits=2 unlimited=2" ]
}

@test "checker: a wait with a limit is not unlimited, and a comment does not count" {
    printf '%s\n' 'WaitForSingleObject(h, 50); // not INFINITE' 'WaitForMultipleObjectsEx(2, h, TRUE, INFINITE, FALSE);' \
        > "${BATS_TEST_TMPDIR}/a.cpp"
    run waits "${BATS_TEST_TMPDIR}/a.cpp"
    [ "$status" -eq 0 ]
    [ "$output" = "waits=2 unlimited=1" ]
}

@test "checker: a file without a wait is parse rot" {
    echo 'int x;' > "${BATS_TEST_TMPDIR}/none.cpp"
    run waits "${BATS_TEST_TMPDIR}/none.cpp"
    [ "$status" -eq 2 ]
}
