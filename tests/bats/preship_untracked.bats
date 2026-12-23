#!/usr/bin/env bats
# preship_untracked.bats — scripts/dev/pre-ship.sh sees every untracked file and formats
# every first-party C++ tree the review fingerprint covers.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    FX="$BATS_TEST_TMPDIR/repo"
    git init --quiet -b base "$FX"
    git -C "$FX" config user.email t@t
    git -C "$FX" config user.name t
    git -C "$FX" config core.quotePath true
    git -C "$FX" config commit.gpgsign false
    mkdir -p "$FX/scripts/dev" "$FX/agents/scripts/core/lib" "$FX/Source/Core/src" \
        "$FX/Source/UnrealPlugins/P/Source" "$FX/Source/UnrealPlugins/P/ThirdParty"
    cp "$REPO_ROOT/scripts/dev/pre-ship.sh" "$FX/scripts/dev/"
    cp "$REPO_ROOT/agent-layer/agents/scripts/core/lib/review-ack.sh" "$FX/agents/scripts/core/lib/"
    echo '{}' > "$FX/project.config.json"
    git -C "$FX" add -A
    git -C "$FX" commit --quiet -m base
}

# stdout only: it carries the fingerprint alone, and an empty diff adds a warning on stderr.
fp() { (cd "$FX" && AGENT_LAYER_ROOT="$FX" bash scripts/dev/pre-ship.sh --review-fingerprint "$@" base); }

@test "an untracked file with a non-ASCII name is fingerprinted, and left untracked" {
    local before after
    before="$(fp)"
    [[ "$before" =~ ^[0-9a-f]{64}$ ]]
    printf 'int a;\n' > "$FX/Source/Core/src/caf"$'\303\251'".cpp"
    after="$(fp)"
    [[ "$after" =~ ^[0-9a-f]{64}$ ]]
    [ "$after" != "$before" ]
    [ "$(git -C "$FX" status --porcelain | cut -c1-2)" = "??" ]
}

@test "the format pass covers the Unreal plugin sources, not its ThirdParty copies" {
    printf 'int a;\n' > "$FX/Source/UnrealPlugins/P/Source/U.cpp"
    printf 'int a;\n' > "$FX/Source/UnrealPlugins/P/ThirdParty/T.h"
    printf 'int a;\n' > "$FX/Source/Core/src/C.cpp"
    mkdir -p "$BATS_TEST_TMPDIR/bin"
    # Records its arguments and fails, so the run stops at the format pass.
    printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$@" > "%s"\nexit 99\n' "$BATS_TEST_TMPDIR/args" > "$BATS_TEST_TMPDIR/bin/clang-format"
    chmod +x "$BATS_TEST_TMPDIR/bin/clang-format"
    run env PATH="$BATS_TEST_TMPDIR/bin:$PATH" AGENT_LAYER_ROOT="$FX" bash -c "cd '$FX' && bash scripts/dev/pre-ship.sh base"
    [ "$status" -ne 0 ]
    [ "$(sort "$BATS_TEST_TMPDIR/args")" = $'-i\nSource/Core/src/C.cpp\nSource/UnrealPlugins/P/Source/U.cpp' ]
}
