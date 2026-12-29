#!/usr/bin/env bats
#
# unreal_hidden_tick.bats — how the Unreal plugin's back-buffer hook starts the hidden-overlay tick.
#
# The hook runs on Unreal's render thread; the overlay is drawn from a lambda in the RHI command
# stream, which can run on another thread. App work belongs to one thread at a time (#3488), so the
# hook has to start the tick through EnqueueLambda too.
#
# Build-free: a text check over one function, because no CI lane compiles this file (it needs
# Unreal). It catches a tick that is called straight from the hook again. It does not prove that
# the tick and the draw never overlap.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    MODULE="${REPO_ROOT}/Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/SmatchetImGuiPluginModule.cpp"
}

# hook_ticks <file>
# Prints `direct=<n> enqueued=<n>`: tick calls in OnBackBufferReadyToPresent outside and inside the
# arguments of an EnqueueLambda call. Exit 2 when the function, its end or any tick call is missing.
hook_ticks() {
    awk '
        /^    void OnBackBufferReadyToPresent\(/ { in_hook = 1; found = 1 }
        in_hook {
            line = $0
            sub(/\/\/.*/, "", line)
            body = body line "\n"
            if ($0 ~ /^    }$/) { in_hook = 0; closed = 1 }
        }
        END {
            tick = "TickSmatchetApplicationIfHostReadyAndUiHidden("
            enqueue = "EnqueueLambda("
            lambda_depth = -1
            for (i = 1; i <= length(body); ++i) {
                if (substr(body, i, length(tick)) == tick) {
                    if (lambda_depth >= 0) ++enqueued; else ++direct
                }
                if (lambda_depth < 0 && substr(body, i, length(enqueue)) == enqueue) lambda_depth = depth
                c = substr(body, i, 1)
                if (c == "(") ++depth
                if (c == ")" && --depth == lambda_depth) lambda_depth = -1
            }
            if (!found || !closed || direct + enqueued == 0) {
                print "parse rot: the back-buffer hook or its tick was not found"
                exit 2
            }
            printf "direct=%d enqueued=%d\n", direct, enqueued
        }
    ' "$1"
}

# A hook with the given body lines, in the layout clang-format gives the real one.
write_hook() {
    {
        echo '    void OnBackBufferReadyToPresent(SWindow& SlateWindow, const FTextureRHIRef& Texture) {'
        printf '%s\n' "$@"
        echo '    }'
    } > "${BATS_TEST_TMPDIR}/hook.cpp"
}

@test "the back-buffer hook: how the hidden-overlay tick is started" {
    run hook_ticks "$MODULE"
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$output" = "direct=1 enqueued=1" ]
}

@test "checker: a tick after a finished EnqueueLambda call is direct" {
    write_hook '        List.EnqueueLambda(TEXT("Draw"), [this](FList& L) { Draw((L)); });' \
        '        TickSmatchetApplicationIfHostReadyAndUiHidden(Host);'
    run hook_ticks "${BATS_TEST_TMPDIR}/hook.cpp"
    [ "$status" -eq 0 ]
    [ "$output" = "direct=1 enqueued=0" ]
}

@test "checker: a tick inside a lambda over several lines is enqueued, one in a comment is ignored" {
    write_hook '        // TickSmatchetApplicationIfHostReadyAndUiHidden(Host);' \
        '        List.EnqueueLambda(' '            TEXT("Tick"),' \
        '            [this](FList&) { TickSmatchetApplicationIfHostReadyAndUiHidden(Host); });'
    run hook_ticks "${BATS_TEST_TMPDIR}/hook.cpp"
    [ "$status" -eq 0 ]
    [ "$output" = "direct=0 enqueued=1" ]
}

@test "checker: a hook without a tick, or no hook, is parse rot" {
    write_hook '        Draw();'
    run hook_ticks "${BATS_TEST_TMPDIR}/hook.cpp"
    [ "$status" -eq 2 ]
    echo 'int x;' > "${BATS_TEST_TMPDIR}/none.cpp"
    run hook_ticks "${BATS_TEST_TMPDIR}/none.cpp"
    [ "$status" -eq 2 ]
}
