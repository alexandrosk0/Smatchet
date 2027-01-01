#!/usr/bin/env bats
#
# release_workflow_shape.bats — the release gates stay wired the way they were reviewed.
#
# System under test: scripts/publish/release-workflow-lint.py over .github/workflows/*.yml and
# scripts/publish/release-gate.json. release.yml cannot run in pull-request CI, so this is what
# stops a later edit from quietly removing a gate. The first case lints the real tree; every
# other case copies the tree, weakens one thing the way a plausible edit would, and asserts the
# lint names it.
#
# selftest: asserts-failure — every weakening case asserts a non-zero exit.
#
# Bucket A (CLI). Requires: bash, python3 with PyYAML, bats.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    LINT="$REPO_ROOT/scripts/publish/release-workflow-lint.py"
    T="$BATS_TEST_TMPDIR/tree"
    mkdir -p "$T/.github" "$T/scripts/publish"
    cp -R "$REPO_ROOT/.github/workflows" "$T/.github/workflows"
    cp "$REPO_ROOT/scripts/publish/release-gate.json" "$T/scripts/publish/"
    # R8: the lint also reads the publish scripts (none may delete a release or replace public files).
    cp "$REPO_ROOT"/scripts/publish/*.sh "$REPO_ROOT"/scripts/publish/*.py "$T/scripts/publish/"
    cp "$REPO_ROOT/CMakePresets.json" "$T/"
    RELEASE="$T/.github/workflows/release.yml"
    PROMOTE="$T/.github/workflows/release-promote.yml"
    RELEASE_SCRIPT="$T/scripts/publish/release-github.sh"
}

# _swap <file> <old> <new>: replace literal text; fails the test when <old> is not there exactly
# once, so a case cannot pass because its weakening silently did nothing.
_swap() {
    python3 - "$1" "$2" "$3" <<'PY'
import sys
path, old, new = sys.argv[1:4]
text = open(path, encoding="utf-8").read()
if text.count(old) != 1:
    sys.exit("expected exactly one %r in %s, found %d" % (old, path, text.count(old)))
open(path, "w", encoding="utf-8").write(text.replace(old, new))
PY
}

_lint() { run python3 "$LINT" --root "$T"; }

@test "the tree as committed passes" {
    run python3 "$LINT" --root "$REPO_ROOT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"release-workflow-lint: OK"* ]]
}

@test "publish no longer waiting for the shipped-package tests is refused" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]" "needs: [prove-commit, release, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` does not need `verify-shipped`'* ]]
}

@test "publish no longer waiting for prove-commit or the Release/LTO tests is refused" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]" "needs: [release, verify-shipped]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`prove-commit`'*'`verify-release-tests`'* ]]
}

@test "publish no longer waiting for the upgrade matrix is refused (R3)" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]" "needs: [prove-commit, release, verify-shipped, verify-release-tests, capture-fixtures, verify-differential]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` does not need `verify-upgrade`'* ]]
}

@test "an upgrade matrix that can be skipped, or whose failure is ignored, is refused (R3)" {
    _swap "$RELEASE" "    name: Upgrade from the published releases" "    name: Upgrade from the published releases
    if: \${{ needs.prove-commit.outputs.publish == 'true' }}"
    _swap "$RELEASE" "      - name: Upgrade from each published release, then downgrade once" "      - name: Upgrade from each published release, then downgrade once
        continue-on-error: true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gate job `verify-upgrade` has an `if`'* ]]
    [[ "$output" == *'step `Upgrade from each published release, then downgrade once` has `continue-on-error`'* ]]
}

@test "an upgrade matrix replaced by a no-op, or whose verdict is thrown away, is refused (R3)" {
    _swap "$RELEASE" '          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"' '          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}" || true'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` no longer has the line `python scripts/publish/upgrade-matrix.py'* ]]
}

@test "an upgrade matrix shrunk to fewer releases is refused (R3)" {
    _swap "$RELEASE" '"$RUNNER_TEMP/upgrade-matrix" --releases 3 --min-releases 2 --disposable-machine' '"$RUNNER_TEMP/upgrade-matrix" --releases 3 --min-releases 1 --disposable-machine'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` no longer has the line `matrix_args=(run --candidate-installer'* ]]
}

@test "an upgrade matrix that treats the release candidate as a published release is refused (R3)" {
    _swap "$RELEASE" '          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"' '          matrix_args+=(--candidate-is-published)
          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` passes `--candidate-is-published`'* ]]
}

@test "an upgrade matrix whose arguments are changed after the pinned line is refused (R3)" {
    # argparse takes the last value, so this would shrink the matrix to one release with every pinned line in place.
    _swap "$RELEASE" '          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"' '          matrix_args+=(--releases 1 --min-releases 1)
          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'step `Upgrade from each published release, then downgrade once` has a line that is not pinned: `matrix_args+=(--releases 1 --min-releases 1)`'* ]]
}

@test "an upgrade matrix step with a changed environment, an added key or a second run of the script is refused (R3)" {
    # PARAM_PUBLISH decides --expect-latest; a constant here would drop it on a publishing run.
    _swap "$RELEASE" '          PARAM_PUBLISH: ${{ needs.prove-commit.outputs.publish }}
        run: |
          set -euo pipefail
          # The installer under test' '          PARAM_PUBLISH: "false"
        working-directory: .
        run: |
          set -euo pipefail
          python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"
          # The installer under test'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'step `Upgrade from each published release, then downgrade once`: its `env` is not the pinned one'* ]]
    [[ "$output" == *'has `working-directory`; the step is pinned whole'* ]]
    [[ "$output" == *'its pinned lines are not each there once and in order'* ]]
}

@test "an upgrade matrix step with a condition of its own is refused (R3)" {
    _swap "$RELEASE" '      - name: Upgrade from each published release, then downgrade once
        shell: bash' '      - name: Upgrade from each published release, then downgrade once
        if: github.event_name != '"'"'workflow_dispatch'"'"'
        shell: bash'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'step `Upgrade from each published release, then downgrade once` has an `if`'* ]]
    [[ "$output" == *'has `if`; the step is pinned whole'* ]]
}

@test "an upgrade matrix step whose shell could hide its exit status is refused (R3)" {
    # The step's own `shell: bash` is the last one before the line that runs the matrix.
    python3 -c '
import sys
text = open(sys.argv[1], encoding="utf-8").read()
at = text.index("upgrade-matrix.py", text.index("  verify-upgrade:"))
old = "        shell: bash\n"
shell = text.rindex(old, 0, at)
text = text[:shell] + "        shell: bash -c \"bash {0}; exit 0\"\n" + text[shell + len(old):]
open(sys.argv[1], "w", encoding="utf-8", newline="\n").write(text)
' "$RELEASE"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade`, step `'*'must run with `shell: bash`'* ]]
    [[ "$output" == *'only `bash` and `pwsh` are known to end with the script'* ]]
}

@test "defaults for the whole release workflow are refused (R3)" {
    printf '\ndefaults:\n  run:\n    shell: bash -c "bash {0}; exit 0"\n' >> "$RELEASE"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'the workflow sets `defaults`'* ]]
}

@test "defaults or an environment for the whole upgrade job are refused (R3)" {
    _swap "$RELEASE" "  verify-upgrade:
" "  verify-upgrade:
    defaults:
      run:
        shell: bash
    env:
      SHELLOPTS: noexec
"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` sets `defaults`'* ]]
    # With noexec bash reads the pinned script, runs none of it and ends with 0.
    [[ "$output" == *'job `verify-upgrade` sets `env`; the step that runs the matrix is pinned whole and inherits nothing'* ]]
}

@test "a gate job or step that sets a variable bash acts on by itself is refused (R3)" {
    # noexec: bash reads every script of the job, runs none of it and ends with 0.
    _swap "$RELEASE" "  verify-shipped:
" "  verify-shipped:
    env:
      SHELLOPTS: noexec
"
    _swap "$RELEASE" '          PARAM_PUBLISH: ${{ needs.prove-commit.outputs.publish }}
        run: |
          set -euo pipefail
          # The installer under test' '          PARAM_PUBLISH: ${{ needs.prove-commit.outputs.publish }}
          BASH_ENV: ./first.sh
        run: |
          set -euo pipefail
          # The installer under test'
    printf '\nenv:\n  PYTHONPATH: .\n' >> "$RELEASE"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-shipped` sets an `env` beyond `SMATCHET_NO_CCACHE`'* ]]
    [[ "$output" == *'job `verify-upgrade`, step `Upgrade from each published release, then downgrade once` has an `env` that is not a plain list of names, or sets a variable bash or python acts on by itself'* ]]
    [[ "$output" == *'the workflow sets `env`'* ]]
}

@test "an upgrade job in a container is refused (R3)" {
    _swap "$RELEASE" "  verify-upgrade:
" "  verify-upgrade:
    container: example.invalid/any:latest
"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` sets `container`'* ]]
}

@test "an upgrade matrix step whose run line hides behind a carriage return in a comment is refused (R3)" {
    # The step's script rewritten as a quoted scalar: bash reads "# the matrix:<CR>python ..." as one comment.
    python3 -c '
import json, sys
text = open(sys.argv[1], encoding="utf-8").read()
at = text.index("upgrade-matrix.py", text.index("  verify-upgrade:"))
start = text.rindex("        run: |\n", 0, at)
body = start + len("        run: |\n")
end = body
while text.startswith("          ", end) or text.startswith("\n", end):
    end = text.index("\n", end) + 1
script = "".join(line.strip() + "\n" for line in text[body:end].splitlines())
script = script.replace("python scripts/publish/upgrade-matrix.py", "# the matrix:\rpython scripts/publish/upgrade-matrix.py")
text = text[:start] + "        run: " + json.dumps(script) + "\n" + text[end:]
open(sys.argv[1], "w", encoding="utf-8", newline="\n").write(text)
' "$RELEASE"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'its script holds a control or separator character'* ]]
    [[ "$output" == *'its pinned lines are not each there once and in order'* ]]
}

@test "an upgrade matrix that no longer insists on the latest release on a publishing run is refused (R3)" {
    _swap "$RELEASE" '          if [ "$PARAM_PUBLISH" = "true" ]; then matrix_args+=(--expect-latest); fi' '          if false; then matrix_args+=(--expect-latest); fi'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` no longer has the line `if [ "$PARAM_PUBLISH" = "true" ]; then matrix_args+=(--expect-latest); fi`'* ]]
}

@test "an upgrade matrix run on another installer than the one built, or without the build, is refused (R3)" {
    _swap "$RELEASE" "          (cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)
          installer=" "          installer="
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` no longer has the line `(cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" "    name: Upgrade from the published releases
    needs: [prove-commit, release]" "    name: Upgrade from the published releases
    needs: [prove-commit]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-upgrade` does not need `release`'* ]]
}

@test "publish running after a failed gate (always()) is refused" {
    _swap "$RELEASE" "if: \${{ needs.prove-commit.outputs.publish == 'true' && needs.prove-commit.outputs.draft != 'true' }}" "if: \${{ always() && needs.prove-commit.outputs.publish == 'true' }}"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"status function"* ]]
}

@test "a status function in another letter case is still refused (GitHub ignores the case)" {
    _swap "$RELEASE" "if: \${{ needs.prove-commit.outputs.publish == 'true' && needs.prove-commit.outputs.draft != 'true' }}" "if: \${{ (Success() || FAILURE ()) && needs.prove-commit.outputs.publish == 'true' && needs.prove-commit.outputs.draft != 'true' }}"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"status function"* ]]
}

@test "making the release public from the build job is refused" {
    _swap "$RELEASE" '          bash scripts/publish/release-github.sh "${release_args[@]}"' '          bash scripts/publish/release-github.sh "${release_args[@]}"
          gh release edit "$PARAM_TAG" --draft=false'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'makes the release public outside the `publish` job'* ]]
}

@test "a gate job that can be skipped is refused" {
    _swap "$RELEASE" "    name: Test the packages that ship (DX12)" "    name: Test the packages that ship (DX12)
    if: \${{ needs.prove-commit.outputs.publish == 'true' }}"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gate job `verify-shipped` has an `if`'* ]]
}

@test "a gate step that may fail quietly is refused" {
    _swap "$RELEASE" "      - name: Run ctest on the Release/LTO build" "      - name: Run ctest on the Release/LTO build
        continue-on-error: true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'step `Run ctest on the Release/LTO build` has `continue-on-error`'* ]]
}

@test "the gate downgraded from enforce to report on a publishing run is refused" {
    _swap "$RELEASE" "gate_args+=(--mode enforce --dispatch --wait-minutes 340)" "gate_args+=(--mode report)"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `gate_args+=(--mode enforce --dispatch --wait-minutes 340)`'* ]]
}

@test "every tag push running in override mode is refused" {
    _swap "$RELEASE" '          if [ "$PARAM_ALLOW_UNPROVEN" = "true" ]; then' '          if true; then'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `if [ "$PARAM_ALLOW_UNPROVEN" = "true" ]; then`'* ]]
}

@test "an override that drops the written reason is refused" {
    _swap "$RELEASE" '            gate_args+=(--mode override "--reason=$PARAM_UNPROVEN_REASON")' '            gate_args+=(--mode override "--reason=because someone asked")'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'no longer has the line `gate_args+=(--mode override "--reason=$PARAM_UNPROVEN_REASON")`'* ]]
}

@test "an override switched on for every run, tag pushes included, is refused" {
    _swap "$RELEASE" "          \$allowUnproven = (\$unprovenReason -ne '') -and (\$unprovenReason -ne 'false')" '          $allowUnproven = $true'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `$allowUnproven = '* ]]
}

@test "an override reason that does not come from the manual-run input is refused" {
    _swap "$RELEASE" '          PARAM_UNPROVEN_REASON: ${{ github.event.inputs.allow_unproven_commit }}' '          PARAM_UNPROVEN_REASON: an automatic reason for every run'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must set `PARAM_UNPROVEN_REASON: ${{ github.event.inputs.allow_unproven_commit }}`'* ]]
}

@test "a gate verdict that is thrown away (|| true) is refused" {
    _swap "$RELEASE" '          python3 scripts/publish/release-gate.py "${gate_args[@]}"' '          python3 scripts/publish/release-gate.py "${gate_args[@]}" || true'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `python3 scripts/publish/release-gate.py'* ]]
}

@test "a gate step switched off with an if is refused" {
    _swap "$RELEASE" "      - name: Prove every other check on the commit" "      - name: Prove every other check on the commit
        if: false"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'step `Prove every other check on the commit` has an `if`'* ]]
}

@test "a published build that is not created as a draft is refused" {
    _swap "$RELEASE" "            release_args+=(--draft)" "            :"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `release` no longer has the line `release_args+=(--draft)`'* ]]
}

@test "replacing the shipped-package tests or the UI suite with a no-op is refused" {
    _swap "$RELEASE" '          bash scripts/publish/verify-shipped-binaries.sh "${verify_args[@]}"' '          true'
    _swap "$RELEASE" "        run: bash scripts/publish/run-release-ui-suite.sh --exe build/ninja-publish-ui-test-msvc/Smatchet.exe" "        run: \"true\""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-shipped` no longer has the line `bash scripts/publish/verify-shipped-binaries.sh'* ]]
    [[ "$output" == *'job `verify-release-tests` no longer has the line `bash scripts/publish/run-release-ui-suite.sh'* ]]
}

@test "publishing without checking that the tag still points at the proven commit is refused" {
    _swap "$RELEASE" '          if [ "$tag_commit" != "$PARAM_SHA" ]; then' '          if false; then'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` no longer has the line `if [ "$tag_commit" != "$PARAM_SHA" ]; then`'* ]]
}

@test "write-all permissions on a job is a finding, not a crash" {
    _swap "$RELEASE" "    name: Make the release public
    needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]" "    name: Make the release public
    permissions: write-all
    needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]"
    run python3 - "$RELEASE" <<'PY'
import sys
path = sys.argv[1]
text = open(path, encoding="utf-8").read()
old = ("    timeout-minutes: 15\n    permissions:\n      contents: write\n"
       "      # R8: reads the release workflow's earlier runs for this tag.\n      actions: read\n")
assert text.count(old) == 1
open(path, "w", encoding="utf-8").write(text.replace(old, "    timeout-minutes: 15\n"))
PY
    [ "$status" -eq 0 ]
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` must list its permissions one by one'* ]]
}

@test "a Release/LTO test preset that turns on an option the build refuses is refused" {
    _swap "$T/CMakePresets.json" '                "SMATCHET_DEBUG_VISIBLE_CUE_HARNESS": "ON",
                "SMATCHET_AGENT_DEBUG": "ON"
            }
        },
        {
            "name": "ninja-publish-light-msvc",' '                "SMATCHET_DEBUG_VISIBLE_CUE_HARNESS": "ON",
                "SMATCHET_AGENT_DEBUG": "ON",
                "SMATCHET_ENABLE_TEXTURE_FAULT_INJECTION": "ON"
            }
        },
        {
            "name": "ninja-publish-light-msvc",'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"SMATCHET_ENABLE_TEXTURE_FAULT_INJECTION=ON, which the build refuses in Release/LTO"* ]]
}

@test "the Release/LTO UI preset without the UI test engine is refused" {
    _swap "$T/CMakePresets.json" '                "SMATCHET_WINDOWS_FULLY_STATIC_RUNTIME": "ON",
                "SMATCHET_BUILD_UI_TESTS": "ON",' '                "SMATCHET_WINDOWS_FULLY_STATIC_RUNTIME": "ON",'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`ninja-publish-ui-test-msvc` must set SMATCHET_BUILD_UI_TESTS=ON'* ]]
}

@test "one Release/LTO build with the unit-test rigs and the UI test engine together is refused" {
    # ImGui is then compiled with test-engine hooks that the unit-test rigs do not link.
    _swap "$T/CMakePresets.json" '                "SMATCHET_BUILD_LUA_TESTS": "ON",
                "SMATCHET_LTO_TESTS": "ON"' '                "SMATCHET_BUILD_LUA_TESTS": "ON",
                "SMATCHET_BUILD_UI_TESTS": "ON",
                "SMATCHET_LTO_TESTS": "ON"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`ninja-publish-test-msvc` must not set SMATCHET_BUILD_UI_TESTS=ON'* ]]
}

@test "unit-test rigs that are not LTO-built in the release test preset are refused" {
    # SMATCHET_ENABLE_LTO alone covers the shipped targets only; ctest would run on ordinary code.
    _swap "$T/CMakePresets.json" '                "SMATCHET_BUILD_LUA_TESTS": "ON",
                "SMATCHET_LTO_TESTS": "ON"' '                "SMATCHET_BUILD_LUA_TESTS": "ON"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`ninja-publish-test-msvc` must set SMATCHET_LTO_TESTS=ON'* ]]
}

@test "building from the tag name instead of the proven commit is refused" {
    _swap "$RELEASE" '          # The commit prove-commit judged, by id (see "Resolve the commit
          # under release").
          ref: ${{ needs.prove-commit.outputs.sha }}' '          ref: ${{ needs.prove-commit.outputs.tag }}'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `release` does not check out the commit `prove-commit` resolved'* ]]
}

@test "dropping the tested-files check before publishing is refused" {
    _swap "$RELEASE" "python3 scripts/publish/release-gate.py assets-match" "true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"no longer checks that the draft holds the tested files"* ]]
}

@test "an input written straight into a script is refused" {
    _swap "$RELEASE" '          sha="$(git rev-parse '"'"'HEAD^{commit}'"'"')"' '          sha="$(git rev-parse "${{ github.event.inputs.tag }}")"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"an expression is written into the script"* ]]
}

@test "an action pinned by a tag instead of a commit is refused" {
    _swap "$RELEASE" "        uses: actions/attest@1e69f48acb82d1966a394da916b4c1698aa569d6 # v4.2.2" "        uses: actions/attest@v4"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'action `actions/attest@v4` is not pinned'* ]]
}

@test "a test job asking for write access is refused" {
    _swap "$RELEASE" "    name: ctest and UI suite on a Release/LTO build
    needs: prove-commit
    runs-on: windows-2022
    # Two cold LTO builds, ctest and the UI suite.
    timeout-minutes: 240
    permissions:
      contents: read" "    name: ctest and UI suite on a Release/LTO build
    needs: prove-commit
    runs-on: windows-2022
    timeout-minutes: 240
    permissions:
      contents: write"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-release-tests` asks for `contents: write`'* ]]
}

@test "cancelling build-and-test on develop again is refused (audit finding 11)" {
    _swap "$T/.github/workflows/build-and-test.yml" "  cancel-in-progress: \${{ github.event_name == 'pull_request' }}" "  cancel-in-progress: true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'build-and-test.yml: `cancel-in-progress: True` can cancel a run on develop'* ]]
}

@test "an upgrade matrix that downloads published installers into an installer directory is refused (R3)" {
    _swap "$T/.github/workflows/build-and-test.yml" "--work out/upgrade-matrix --releases" "--work out/x64-installer/upgrade-matrix --releases"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gives upgrade-matrix.py the work directory `out/x64-installer/upgrade-matrix`'* ]]
}

@test "a new workflow nobody classified is refused" {
    printf 'name: New lane\non:\n  push:\n    branches: [develop]\njobs:\n  a:\n    runs-on: ubuntu-latest\n    steps:\n      - run: "true"\n' \
        > "$T/.github/workflows/new-lane.yml"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"workflow new-lane.yml is not classified"* ]]
}

@test "a new job in a required workflow that nobody classified is refused" {
    cat >> "$T/.github/workflows/monkey-nightly.yml" <<'YAML'

  extra-lane:
    name: Extra lane
    runs-on: ubuntu-latest
    steps:
      - run: "true"
YAML
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'monkey-nightly.yml: job `Extra lane` is neither a required nor an optional job'* ]]
}

@test "a required job that was renamed or removed is refused" {
    _swap "$T/.github/workflows/fuzz-smoke.yml" "    name: Fuzz smoke (Linux libFuzzer)" "    name: Fuzz smoke"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'lists the job `Fuzz smoke (Linux libFuzzer)`, which the workflow does not have'* ]]
}

@test "a required workflow that tests develop whatever it was started for is refused" {
    _swap "$T/.github/workflows/monkey-nightly.yml" "          submodules: recursive
          # The commit the run was started for" "          submodules: recursive
          ref: develop
          # The commit the run was started for"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'checks out the fixed ref `develop`'* ]]
}

@test "a required workflow that can no longer be dispatched is refused" {
    _swap "$T/.github/workflows/perf-full.yml" "  workflow_dispatch:" "  repository_dispatch:"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'perf-full.yml: a required workflow needs a `workflow_dispatch` trigger'* ]]
}

# _step_run <workflow file> <step name>: print that step's script.
_step_run() {
    python3 - "$REPO_ROOT/.github/workflows/$1" "$2" <<'PY'
import sys, yaml
workflow = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))
found = [step["run"] for job in workflow["jobs"].values() for step in job.get("steps", []) if step.get("name") == sys.argv[2]]
if len(found) != 1:
    sys.exit("expected one step named %r, found %d" % (sys.argv[2], len(found)))
sys.stdout.write(found[0])
PY
}

@test "the UI monkey's last step fails the run on a finding and on no evaluation at all" {
    _step_run ui-monkey-nightly.yml "Fail the run on a finding" > "$BATS_TEST_TMPDIR/step.sh"
    FINDING=0 KIND=none run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 0 ]
    FINDING=1 KIND=crash run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 1 ]
    FINDING="" KIND="" run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 1 ]
}

@test "the UI monkey's crash issue and its recurrence comment carry the dump note" {
    _step_run ui-monkey-nightly.yml "Open or update bug issue on finding" > "$BATS_TEST_TMPDIR/step.sh"
    mkdir -p "$BATS_TEST_TMPDIR/bin"
    # `gh issue list` answers $FOUND; create and comment write down their arguments.
    printf '%s\n' '#!/usr/bin/env bash' 'if [ "$2" = list ]; then echo "$FOUND"; else printf "%s\n" "$@" > "$GH_CALL"; fi' \
        > "$BATS_TEST_TMPDIR/bin/gh"
    chmod +x "$BATS_TEST_TMPDIR/bin/gh"
    export PATH="$BATS_TEST_TMPDIR/bin:$PATH" GH_CALL="$BATS_TEST_TMPDIR/gh.txt" SEED=7 TESTED=0 RUN_URL=run-url
    cd "$BATS_TEST_TMPDIR"
    for kind in crash hung; do
        FOUND="" KIND="$kind" DUMP_NOTE="minidump of pid 520: x.dmp" run bash step.sh
        [ "$status" -eq 0 ]
        grep -q '^create$' "$GH_CALL"
        grep -q '^Dump: minidump of pid 520: x.dmp' "$GH_CALL"
    done
    FOUND="" KIND=crash DUMP_NOTE="" run bash step.sh
    grep -q '^Dump: no minidump was taken' "$GH_CALL"
    FOUND=12 KIND=crash DUMP_NOTE="no dump: why" run bash step.sh
    grep -q '^comment$' "$GH_CALL"
    grep -q '^Dump: no dump: why$' "$GH_CALL"
    FOUND=12 KIND=crash DUMP_NOTE="" run bash step.sh
    ! grep -q '^Dump:' "$GH_CALL"
}

@test "perf-full's last step fails the run on a regression, a scenario that did not run, and no report" {
    _step_run perf-full.yml "Fail the run on a regression or a scenario that did not run" > "$BATS_TEST_TMPDIR/step.sh"
    REGRESSIONS=0 RUN_FAILURES=0 run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 0 ]
    REGRESSIONS=2 RUN_FAILURES=0 run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 1 ]
    REGRESSIONS=0 RUN_FAILURES=1 run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 1 ]
    REGRESSIONS="" RUN_FAILURES="" run bash "$BATS_TEST_TMPDIR/step.sh"
    [ "$status" -eq 1 ]
}

@test "a dispatched fuzz run (what the release gate starts) does not mask a crash" {
    run grep -c "continue-on-error: \${{ github.event_name == 'pull_request' }}" "$REPO_ROOT/.github/workflows/fuzz-smoke.yml"
    [ "$output" = "1" ]
}

@test "an unreadable manifest is an error, not a pass" {
    printf '{ not json' > "$T/scripts/publish/release-gate.json"
    _lint
    [ "$status" -eq 2 ]
}

@test "publishing by tag name instead of the checked release id is refused" {
    _swap "$RELEASE" '          gh api -X PATCH "repos/${GITHUB_REPOSITORY}/releases/${release_id}" -f tag_name="$PARAM_TAG" -F draft=false -F prerelease="$prerelease" --silent' '          gh release edit "$PARAM_TAG" --repo "$GITHUB_REPOSITORY" --prerelease="$prerelease" --draft=false'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"no longer has the line"* ]]
}

@test "a workflow with a repeated mapping key is refused, not read as its last value" {
    _swap "$RELEASE" $'\npermissions:\n  contents: read\n' $'\npermissions:\n  contents: read\n  contents: read\n'
    _lint
    [ "$status" -ne 0 ]
    [[ "$output" == *"duplicate key"* ]]
}

# ---- R7: soak lanes and open findings ----

MONKEY_WF() { echo "$T/.github/workflows/monkey-nightly.yml"; }

@test "a soak lane without the soak input, or defaulting to release size, is refused (R7)" {
    _swap "$(MONKEY_WF)" "        options: [nightly, release]
        default: nightly" "        options: [nightly, release]
        default: release"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'monkey-nightly.yml: a soak lane needs the dispatch input `soak`'* ]]
}

@test "a soak title that every run carries, or that is built from anything but the input, is refused (R7)" {
    _swap "$(MONKEY_WF)" "run-name: \${{ inputs.soak == 'release' && 'Monkey nightly [release soak]' || 'Monkey nightly' }}" "run-name: Monkey nightly [release soak]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'monkey-nightly.yml: `run-name` must be'* ]]
}

@test "a soak title whose other branch also carries the marker is refused (R7)" {
    _swap "$(MONKEY_WF)" "|| 'Monkey nightly' }}" "|| 'Monkey nightly [release soak]' }}"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'monkey-nightly.yml: `run-name` must be'* ]]
}

@test "a soak lane that does not read its size from the manifest is refused (R7)" {
    _swap "$(MONKEY_WF)" "python3 scripts/publish/soak-profile.py request --workflow monkey-nightly.yml | tee -a \"\$GITHUB_OUTPUT\"" "echo seeds=1 >> \"\$GITHUB_OUTPUT\""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'runs `soak-profile.py request --workflow monkey-nightly.yml`'* ]]
}

@test "a proof job that runs on every run, or without waiting for the lane, is refused (R7)" {
    _swap "$(MONKEY_WF)" "    needs: monkey-nightly
    if: inputs.soak == 'release'" "    needs: monkey-nightly
    if: \${{ always() }}"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `Release soak proof (command monkey)` must have exactly `if: inputs.soak =='* ]]
    cp "$REPO_ROOT/.github/workflows/monkey-nightly.yml" "$(MONKEY_WF)"
    _swap "$(MONKEY_WF)" "    needs: monkey-nightly
" ""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must need every other job (monkey-nightly)'* ]]
}

@test "a proof job that drops a measurement, takes it from elsewhere, or masks its exit code is refused (R7)" {
    _swap "$(MONKEY_WF)" " \\
            --measured \"handlers_seconds=\${HANDLERS_SECONDS}\"" ""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must pass `--measured "handlers_seconds=${HANDLERS_SECONDS}"`'* ]]
    cp "$REPO_ROOT/.github/workflows/monkey-nightly.yml" "$(MONKEY_WF)"
    _swap "$(MONKEY_WF)" "          SEEDS: \${{ needs.monkey-nightly.outputs.seeds }}" "          SEEDS: \"3\""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must pass `--measured "seeds=${SEEDS}"`'* ]]
    cp "$REPO_ROOT/.github/workflows/monkey-nightly.yml" "$(MONKEY_WF)"
    _swap "$(MONKEY_WF)" "--measured \"handlers_seconds=\${HANDLERS_SECONDS}\"" "--measured \"handlers_seconds=\${HANDLERS_SECONDS}\" || true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'masks the exit code of its script'* ]]
}

@test "every soak lane in the manifest is held to the soak rules (R7)" {
    for lane in ui-monkey-nightly.yml fuzz-smoke.yml perf-full.yml; do
        cp "$REPO_ROOT/.github/workflows/$lane" "$T/.github/workflows/$lane"
        _swap "$T/.github/workflows/$lane" "    if: inputs.soak == 'release'
    runs-on: ubuntu-latest" "    runs-on: ubuntu-latest"
        _lint
        [ "$status" -eq 1 ]
        [[ "$output" == *"$lane: job \`Release soak proof ("* ]]
        cp "$REPO_ROOT/.github/workflows/$lane" "$T/.github/workflows/$lane"
    done
}

@test "a required lane that files an issue the gate would not look for is refused (R7)" {
    _swap "$T/.github/workflows/tsan-linux-nightly.yml" 'title="TSan Linux nightly failed' 'title="Thread sanitizer failed'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'tsan-linux-nightly.yml: job'*'files an issue titled "Thread sanitizer failed'*'title_prefixes'* ]]
}

@test "a manifest that no longer says which issues are findings is refused (R7)" {
    python3 - "$T/scripts/publish/release-gate.json" <<'PY'
import json, sys
manifest = json.load(open(sys.argv[1], encoding="utf-8"))
manifest["finding_issues"]["title_prefixes"] = []
json.dump(manifest, open(sys.argv[1], "w", encoding="utf-8"))
PY
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`finding_issues` must name the `author`'* ]]
}

@test "prove-commit without the owed-escapes argument or its input, or a manifest without the date, is refused (R9)" {
    _swap "$RELEASE" '          gate_args+=("--allow-owed-escapes=$PARAM_OWED_ESCAPES_REASON")
' ''
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `gate_args+=("--allow-owed-escapes=$PARAM_OWED_ESCAPES_REASON")`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" 'PARAM_OWED_ESCAPES_REASON: ${{ github.event.inputs.allow_owed_escapes }}' 'PARAM_OWED_ESCAPES_REASON: "the owner knows about #1 and #2 and releases"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must set `PARAM_OWED_ESCAPES_REASON: ${{ github.event.inputs.allow_owed_escapes }}`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    python3 - "$T/scripts/publish/release-gate.json" <<'PY'
import json, sys
manifest = json.load(open(sys.argv[1], encoding="utf-8"))
del manifest["release_escapes"]
json.dump(manifest, open(sys.argv[1], "w", encoding="utf-8"))
PY
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`release_escapes` must give `closed_since`'* ]]
}

@test "prove-commit without the open-findings argument, its input, or the right to list issues is refused (R7)" {
    _swap "$RELEASE" '          gate_args+=("--allow-open-findings=$PARAM_OPEN_FINDINGS_REASON")
' ''
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` no longer has the line `gate_args+=("--allow-open-findings=$PARAM_OPEN_FINDINGS_REASON")`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" 'PARAM_OPEN_FINDINGS_REASON: ${{ github.event.inputs.allow_open_findings }}' 'PARAM_OPEN_FINDINGS_REASON: "the owner said it is fine to release"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'must set `PARAM_OPEN_FINDINGS_REASON: ${{ github.event.inputs.allow_open_findings }}`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" '      issues: read
    outputs:' '    outputs:'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` needs `issues: read`'* ]]
}

# ---- Issue #3461: the work-directory check compares whole path parts, without case ----

@test "an upgrade matrix work directory under Installer in another letter case is refused (R3)" {
    _swap "$T/.github/workflows/build-and-test.yml" "--work out/upgrade-matrix --releases" "--work out/X64-Installer/upgrade-matrix --releases"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gives upgrade-matrix.py the work directory `out/X64-Installer/upgrade-matrix`'* ]]
    cp "$REPO_ROOT/.github/workflows/build-and-test.yml" "$T/.github/workflows/build-and-test.yml"
    _swap "$T/.github/workflows/build-and-test.yml" "--work out/upgrade-matrix --releases" "--work out/INSTALLER --releases"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'the work directory `out/INSTALLER`'* ]]
}

@test "an upgrade matrix work directory that only contains the word installer in a longer name is accepted (R3)" {
    _swap "$T/.github/workflows/build-and-test.yml" "--work out/upgrade-matrix --releases" "--work out/installer-logs/reinstaller/upgrade-matrix --releases"
    _lint
    [ "$status" -eq 0 ]
    [[ "$output" == *"release-workflow-lint: OK"* ]]
}

@test "a proof job whose verify is followed by any fallback is refused (R7)" {
    _swap "$(MONKEY_WF)" "--measured \"handlers_seconds=\${HANDLERS_SECONDS}\"" "--measured \"handlers_seconds=\${HANDLERS_SECONDS}\" || echo short"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'masks the exit code of its script'* ]]
}

@test "an issue title in single quotes, or passed straight to --title, is checked too (R7)" {
    _swap "$T/.github/workflows/tsan-linux-nightly.yml" 'title="TSan Linux nightly failed (race, test or build break on develop)"' "title='Thread sanitizer failed'"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'files an issue titled "Thread sanitizer failed"'* ]]
    cp "$REPO_ROOT/.github/workflows/tsan-linux-nightly.yml" "$T/.github/workflows/tsan-linux-nightly.yml"
    _swap "$T/.github/workflows/tsan-linux-nightly.yml" 'gh issue create --title "$title"' 'gh issue create --title "Race found"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'files an issue titled "Race found"'* ]]
}

@test "publish no longer waiting for the release's fixture set is refused (R4)" {
    _swap "$RELEASE" "verify-upgrade, capture-fixtures, verify-differential]" "verify-upgrade, verify-differential]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` does not need `capture-fixtures`'* ]]
}

# _swap_refused <old> <new> <where>: that edit of release.yml is refused as not the reviewed <where>.
_swap_refused() {
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" "$1" "$2"
    _lint
    [ "$status" -eq 1 ] || { echo "accepted: $2"; return 1; }
    [[ "$output" == *"$3 is not the reviewed one"* ]] || { echo "$output"; return 1; }
}

@test "the question about earlier fixture sets and the commit proof cannot be told that nothing is published (R4)" {
    local job='job `prove-commit`'
    local ask='          python3 scripts/publish/capture-release-fixtures.py published --root'
    _swap_refused "$ask" "          exit 0
$ask" "$job"
    _swap_refused "$ask" "          echo '[]' > \"\$RUNNER_TEMP/releases.json\"
$ask" "$job"
    _swap_refused '--except "$PARAM_TAG"' '--except v0.7.0' "$job"
    _swap_refused '          PARAM_PUBLISH: ${{ steps.params.outputs.publish }}
          PARAM_ALLOW_UNPROVEN' '          PARAM_PUBLISH: "false"
          PARAM_ALLOW_UNPROVEN' "$job"
    _swap_refused "- name: Refuse while an earlier release has no fixture set" "- name: Something else" "$job"
    # The later jobs publish, and this one is told that nothing is published.
    _swap_refused '      publish: ${{ steps.params.outputs.publish }}
      sign:' "      publish: 'true'
      sign:" "$job"
    # A step before the two that changes what their commands mean.
    _swap_refused "      - name: Resolve the commit under release" '      - run: echo "BASH_ENV=/tmp/x" >> "$GITHUB_ENV"
      - name: Resolve the commit under release' "$job"
}

@test "the capture takes the release's own files and uploads no refused data (R4)" {
    local job='job `capture-fixtures`'
    _swap_refused 'capture-built-release.sh --assets out/release/assets' 'capture-built-release.sh --assets out/other' "$job"
    _swap_refused '--scratch /c/smatchet-fixture' '--scratch /c/smatchet-fixture --no-checksums' "$job"
    _swap_refused 'C:\smatchet-fixture\work-*\diagnostics.json' 'C:\smatchet-fixture\work-*\' "$job"
    _swap_refused '          path: C:\smatchet-fixture\out' '          path: C:\smatchet-fixture' "$job"
}

@test "the job that pushes the set waits for publish and pushes to the set's branch only (R4)" {
    local job='job `store-fixtures`'
    local push='            git push origin "HEAD:refs/heads/${branch}"'
    _swap_refused "needs: [prove-commit, capture-fixtures, publish]" "needs: [prove-commit, capture-fixtures]" "$job"
    _swap_refused "$push" "            branch=\"\$DEFAULT_BRANCH\"
$push" "$job"
    _swap_refused "$push" "$push
            git -c a.b=c push origin HEAD:develop" "$job"
    _swap_refused "    name: Push the fixture set to a branch" "    name: Push the fixture set to a branch
    continue-on-error: true" "$job"
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    _swap "$RELEASE" "  store-fixtures:" "  something-else:"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `store-fixtures` is missing'* ]]
}

@test "a new version of an action does not touch the pins" {
    python3 - "$RELEASE" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
text, count = re.subn(r"(uses: actions/(?:checkout|download-artifact|upload-artifact)@)[0-9a-f]{40}", r"\g<1>" + "a" * 40, text)
assert count > 10
open(sys.argv[1], "w", encoding="utf-8").write(text)
PY
    _lint
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

# The script of the step that stores the set, as release.yml has it.
_store_script() {
    python3 - "$REPO_ROOT/.github/workflows/release.yml" > "$BATS_TEST_TMPDIR/store.sh" <<'PY'
import sys, yaml
steps = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["store-fixtures"]["steps"]
print(next(s["run"] for s in steps if "git push" in str(s.get("run"))))
PY
}

# A bare `origin` whose develop holds the script and the committed sets, a clone of it in $CLONE,
# and in $CLONE/captured the set to store: v0.7.0, taken out of the store it is added to.
_store_repo() {
    ORIGIN="$BATS_TEST_TMPDIR/origin.git"
    CLONE="$BATS_TEST_TMPDIR/clone"
    export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
    git init -q --bare "$ORIGIN"
    git init -q -b develop "$CLONE"
    git -C "$CLONE" remote add origin "$ORIGIN"
    mkdir -p "$CLONE/scripts/publish" "$CLONE/tests/fixtures/releases" "$BATS_TEST_TMPDIR/captured"
    cp "$REPO_ROOT/scripts/publish/capture-release-fixtures.py" "$CLONE/scripts/publish/"
    cp "$REPO_ROOT/.gitattributes" "$REPO_ROOT/.gitignore" "$CLONE/"
    cp -R "$REPO_ROOT/tests/fixtures/releases/v0.6.9" "$CLONE/tests/fixtures/releases/"
    printf '{"schema": 1, "sets": ["v0.6.9"]}\n' > "$CLONE/tests/fixtures/releases/index.json"
    cp -R "$REPO_ROOT/tests/fixtures/releases/v0.7.0" "$BATS_TEST_TMPDIR/captured/"
    git -C "$CLONE" add -A
    git -C "$CLONE" -c user.name=t -c user.email=t@example.invalid commit -q -m base
    git -C "$CLONE" push -q origin develop
}

_store() {
    git -C "$CLONE" checkout -q --detach origin/develop
    (cd "$CLONE" && env RUNNER_TEMP="$BATS_TEST_TMPDIR" GITHUB_STEP_SUMMARY="$BATS_TEST_TMPDIR/summary.md" \
        GITHUB_SERVER_URL=https://github.example GITHUB_REPOSITORY=o/r GITHUB_RUN_ID=7 \
        PARAM_TAG=v0.7.0 DEFAULT_BRANCH=develop bash "$BATS_TEST_TMPDIR/store.sh")
}

@test "store-fixtures: pushes the set byte for byte to its own branch, says where, and leaves develop alone (R4)" {
    _store_script
    _store_repo
    before="$(git -C "$ORIGIN" rev-parse develop)"
    run _store
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(git -C "$ORIGIN" rev-parse develop)" = "$before" ]
    [ "$(git -C "$ORIGIN" rev-parse release-fixtures/v0.7.0^)" = "$before" ]
    mkdir "$BATS_TEST_TMPDIR/stored"
    git -C "$ORIGIN" archive release-fixtures/v0.7.0 tests/fixtures/releases | tar -x -C "$BATS_TEST_TMPDIR/stored"
    diff -r "$BATS_TEST_TMPDIR/captured/v0.7.0" "$BATS_TEST_TMPDIR/stored/tests/fixtures/releases/v0.7.0"
    grep -q '"v0.6.9", "v0.7.0"' "$BATS_TEST_TMPDIR/stored/tests/fixtures/releases/index.json"
    grep -q 'https://github.example/o/r/compare/develop...release-fixtures/v0.7.0' "$BATS_TEST_TMPDIR/summary.md"
}

@test "store-fixtures: a re-run accepts the branch it already pushed and refuses one with other files (R4)" {
    _store_script
    _store_repo
    _store
    first="$(git -C "$ORIGIN" rev-parse release-fixtures/v0.7.0)"
    run _store
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(git -C "$ORIGIN" rev-parse release-fixtures/v0.7.0)" = "$first" ]

    git -C "$CLONE" checkout -q --detach "$first"
    echo x >> "$CLONE/tests/fixtures/releases/v0.7.0/imgui.ini"
    git -C "$CLONE" -c user.name=t -c user.email=t@example.invalid commit -q -am other
    git -C "$CLONE" push -q origin HEAD:refs/heads/release-fixtures/v0.7.0
    run _store
    [ "$status" -eq 1 ]
    [[ "$output" == *"holds other files"* ]]

    # The same set, and a change next to it that a reader of the pull request might miss.
    git -C "$CLONE" checkout -q --detach "$first"
    echo x >> "$CLONE/.gitignore"
    git -C "$CLONE" -c user.name=t -c user.email=t@example.invalid commit -q -am sneaky
    git -C "$CLONE" push -q --force origin HEAD:refs/heads/release-fixtures/v0.7.0
    run _store
    [ "$status" -eq 1 ]
    [[ "$output" == *"changes something besides it"* ]]
}

# ----------------------------------------------------------------------------- R5: the differential run

DIFF_STEP='Compare the candidate with the newest published release'
DIFF_RUN='          python scripts/publish/differential-run.py "${differential_args[@]}"'

@test "publish no longer waiting for the differential run is refused (R5)" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures, verify-differential]" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade, capture-fixtures]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` does not need `verify-differential`'* ]]
}

@test "a differential run that can be skipped, or whose failure is ignored, is refused (R5)" {
    _swap "$RELEASE" "    name: Differential run against the previous release" "    name: Differential run against the previous release
    if: \${{ needs.prove-commit.outputs.publish == 'true' }}"
    _swap "$RELEASE" "      - name: $DIFF_STEP" "      - name: $DIFF_STEP
        continue-on-error: true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gate job `verify-differential` has an `if`'* ]]
    [[ "$output" == *"step \`$DIFF_STEP\` has \`continue-on-error\`"* ]]
}

@test "a differential run whose job may fail without failing the release is refused (R5)" {
    _swap "$RELEASE" "    name: Differential run against the previous release" "    name: Differential run against the previous release
    continue-on-error: true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'gate job `verify-differential` has `continue-on-error`'* ]]
}

@test "a differential run replaced by a no-op, or whose verdict is thrown away, is refused (R5)" {
    _swap "$RELEASE" "$DIFF_RUN" "$DIFF_RUN || true"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` no longer has the line `python scripts/publish/differential-run.py'* ]]
}

@test "a differential run turned into a draft is refused (R5)" {
    # --draft reports every difference and exits 0: every pinned line would still be in place.
    _swap "$RELEASE" "$DIFF_RUN" '          differential_args+=(--draft)
'"$DIFF_RUN"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` passes `--draft`; a release run decides'* ]]
    [[ "$output" == *"step \`$DIFF_STEP\` has a line that is not pinned: \`differential_args+=(--draft)\`"* ]]
}

@test "a differential run that treats the release candidate as a published release is refused (R5)" {
    # Only then may an entry approve a regression, and a published build's known exit defect be accepted.
    _swap "$RELEASE" "$DIFF_RUN" '          differential_args+=(--candidate-is-published)
'"$DIFF_RUN"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` passes `--candidate-is-published`'* ]]
}

@test "a differential run pointed at another approved-changes file or another old release is refused (R5)" {
    _swap "$RELEASE" '--approved scripts/publish/differential-approved.json --disposable-machine --candidate-tag' '--approved tests/fixtures/differential/approved-v0.6.9-to-v0.7.0.json --disposable-machine --candidate-tag'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` no longer has the line `differential_args=(run --candidate-installer'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    # argparse takes the last value: every pinned line in place, and the run compares with a release nobody reviewed against.
    _swap "$RELEASE" "$DIFF_RUN" '          differential_args+=(--old-tag v0.6.9 --approved /dev/null)
'"$DIFF_RUN"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"has a line that is not pinned: \`differential_args+=(--old-tag v0.6.9 --approved /dev/null)\`"* ]]
}

@test "a differential run that no longer requires the newest release on a publishing run is refused (R5)" {
    _swap "$RELEASE" '          if [ "$PARAM_PUBLISH" = "true" ]; then differential_args+=(--expect-latest --candidate-ref "$PARAM_TAG"); fi' '          if [ "$PARAM_PUBLISH" = "never" ]; then differential_args+=(--expect-latest --candidate-ref "$PARAM_TAG"); fi'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` no longer has the line `if [ "$PARAM_PUBLISH" = "true" ]; then differential_args+=(--expect-latest --candidate-ref "$PARAM_TAG"); fi`'* ]]
}

@test "a differential run that is no longer told the proven commit is refused (R5)" {
    _swap "$RELEASE" '--candidate-tag "$PARAM_TAG" --candidate-commit "$PARAM_SHA")' '--candidate-tag "$PARAM_TAG")'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` no longer has the line'* && "$output" == *'--candidate-commit "$PARAM_SHA")'* ]]
}

@test "a differential step with a changed environment, an added key or a second run of the script is refused (R5)" {
    _swap "$RELEASE" '          PARAM_TAG: ${{ needs.prove-commit.outputs.tag }}
          PARAM_SHA: ${{ needs.prove-commit.outputs.sha }}
        run: |
          set -euo pipefail
          # The candidate is the file' '          PARAM_TAG: "v0.0.0"
        working-directory: .
        run: |
          set -euo pipefail
          python scripts/publish/differential-run.py "${differential_args[@]}"
          # The candidate is the file'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"step \`$DIFF_STEP\`: its \`env\` is not the pinned one (DIFFERENTIAL_STEP_ENV)"* ]]
    [[ "$output" == *'has `working-directory`; the step is pinned whole (DIFFERENTIAL_STEP_KEYS'* ]]
    [[ "$output" == *'its pinned lines are not each there once and in order (DIFFERENTIAL_STEP_RUN)'* ]]
}

@test "a differential step with a condition of its own, or another shell, is refused (R5)" {
    _swap "$RELEASE" "      - name: $DIFF_STEP
        shell: bash" "      - name: $DIFF_STEP
        if: github.event_name != 'workflow_dispatch'
        shell: bash -c \"bash {0}; exit 0\""
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"step \`$DIFF_STEP\` has an \`if\`"* ]]
    [[ "$output" == *"step \`$DIFF_STEP\` must run with \`shell: bash\`"* ]]
}

@test "a differential job that sets an environment, defaults or a container for its steps is refused (R5)" {
    _swap "$RELEASE" "    name: Differential run against the previous release" "    name: Differential run against the previous release
    env:
      PYTHONPATH: /tmp/elsewhere
    defaults:
      run:
        shell: bash"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` sets `env`; the step that runs the differential run is pinned whole and inherits nothing'* ]]
    [[ "$output" == *'job `verify-differential` sets `defaults`'* ]]
}

@test "a differential job that does not test the proven commit or the built release is refused (R5)" {
    _swap "$RELEASE" "    name: Differential run against the previous release
    needs: [prove-commit, release]" "    name: Differential run against the previous release
    needs: [prove-commit]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` does not need `release`'* ]]
    cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
    python3 - "$RELEASE" <<'PY'
import sys
text = open(sys.argv[1], encoding="utf-8").read()
head, job = text.split("  verify-differential:\n", 1)
old = "          ref: ${{ needs.prove-commit.outputs.sha }}\n"
assert old in job.split("\n  publish:\n")[0]
open(sys.argv[1], "w", encoding="utf-8").write(head + "  verify-differential:\n" + job.replace(old, "          ref: develop\n", 1))
PY
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `verify-differential` does not check out the commit `prove-commit` resolved'* ]]
}

@test "the differential job removed altogether is refused (R5)" {
    python3 - "$RELEASE" <<'PY'
import sys
text = open(sys.argv[1], encoding="utf-8").read()
start = text.index("  verify-differential:\n")
end = text.index("  # The only place a release becomes public.")
open(sys.argv[1], "w", encoding="utf-8").write(text[:start] + text[end:])
PY
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'verify-differential'* ]]
}

@test "the pull-request lane of the differential run is classified, and removing its entry is refused (R5)" {
    _swap "$T/scripts/publish/release-gate.json" '      "release-differential.yml": {},
' ''
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'release-differential.yml'* ]]
}

@test "a step before the comparison, which could rewrite the script or the approved file, is refused (R5)" {
    _swap_refused "      - name: Compare the candidate with the newest published release" "      - run: cp other.json scripts/publish/differential-approved.json
      - name: Compare the candidate with the newest published release" 'job `verify-differential`'
}

# ---- R8: staged exposure ----

@test "a publish job that makes a full release without asking the gate script is refused (R8)" {
    _swap "$RELEASE" '          if [ "$(cat "$RUNNER_TEMP/exposure")" = "false" ]; then prerelease=false; fi
          gh api -X PATCH' '          prerelease=false
          gh api -X PATCH'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` is not the reviewed one'* ]]
}

@test "a publish job that no longer asks for the exposure again is refused (R8)" {
    _swap "$RELEASE" '--summary-file "$GITHUB_STEP_SUMMARY" --actor "${GITHUB_TRIGGERING_ACTOR:-$GITHUB_ACTOR}" --repo "$GITHUB_REPOSITORY"' '--summary-file "$GITHUB_STEP_SUMMARY" || true'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` is not the reviewed one'* ]]
}

@test "a commit proof whose exposure step defaults to a full release is refused (R8)" {
    _swap "$RELEASE" '          prerelease=true
          if [ "$(cat "$RUNNER_TEMP/exposure")" = "false" ]; then prerelease=false; fi
          echo "prerelease=$prerelease" >> "$GITHUB_OUTPUT"' '          echo "prerelease=false" >> "$GITHUB_OUTPUT"'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `prove-commit` is not the reviewed one'* ]]
}

@test "a missing promotion workflow is refused (R8)" {
    rm "$PROMOTE"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"release-promote.yml: the file is missing"* ]]
}

@test "a promotion that also starts on a schedule is refused (R8)" {
    _swap "$PROMOTE" $'on:\n  workflow_dispatch:' $'on:\n  schedule:\n    - cron: "0 3 * * *"\n  workflow_dispatch:'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"it must start by hand only"* ]]
}

@test "a promotion that applies unless told otherwise is refused (R8)" {
    _swap "$PROMOTE" 'if [ "$INPUT_DRY_RUN" = "false" ]; then promote_args+=(--apply); fi' 'if [ "$INPUT_DRY_RUN" != "true" ]; then promote_args+=(--apply); fi'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"the workflow is not the reviewed one"* ]]
    [[ "$output" == *'job `promote` no longer has the line `if [ "$INPUT_DRY_RUN" = "false" ]'* ]]
}

@test "a promotion started from any ref is refused (R8)" {
    _swap "$PROMOTE" 'if [ "$GITHUB_REF" != "refs/heads/${DEFAULT_BRANCH}" ]; then' 'if false; then'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `promote` no longer has the line `if [ "$GITHUB_REF"'* ]]
}

@test "a promotion with a second write scope, or a comment-only change, is refused (R8)" {
    _swap "$PROMOTE" "      issues: read" "      issues: write"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'may write `contents` and nothing else (found contents, issues)'* ]]
}

@test "a promotion that edits the release itself instead of asking the gate script is refused (R8)" {
    _swap "$PROMOTE" '          python3 scripts/publish/release-gate.py "${promote_args[@]}"' '          gh release edit "$INPUT_TAG" --prerelease=false'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `promote` no longer has the line `python3 scripts/publish/release-gate.py'* ]]
}

@test "a workflow that deletes a release or one of its files is refused, in each spelling (R8)" {
    for command in 'gh release delete "$PARAM_TAG" --yes' 'gh release delete-asset "$PARAM_TAG" old.exe' \
        'gh api -X DELETE "repos/${GITHUB_REPOSITORY}/releases/123"' \
        'gh api --method DELETE "repos/${GITHUB_REPOSITORY}/releases/assets/5"' \
        'gh api "repos/${GITHUB_REPOSITORY}/releases/123" -XDELETE' \
        'gh -R o/r release delete v0.7.0 --yes' 'gh api -X "DELETE" "repos/o/r/releases/123"' \
        'gh api -X DELETE \
            "repos/${GITHUB_REPOSITORY}/releases/123"'; do
        cp "$REPO_ROOT/.github/workflows/release.yml" "$RELEASE"
        _swap "$RELEASE" '          gh release upload "$PARAM_TAG" \' "          $command
          gh release upload \"\$PARAM_TAG\" \\"
        _lint
        [ "$status" -eq 1 ]
        [[ "$output" == *"deletes a release or one of its files"* ]]
    done
}

@test "a sentence about deleting, in a comment, is not a deletion (R8)" {
    _swap "$T/.github/workflows/lock-cleanup.yml" '          # make this check always fail' '          # gh release delete is never used here
          # make this check always fail'
    _lint
    [ "$status" -eq 0 ]
}

@test "another workflow that changes a release is refused (R8)" {
    _swap "$T/.github/workflows/lock-cleanup.yml" '            gh api -X DELETE "repos/${{ github.repository }}/git/refs/${ref}"' '            gh api -X DELETE "repos/${{ github.repository }}/git/refs/${ref}"
            gh release edit v0.7.0 --prerelease=false'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"lock-cleanup.yml"*"changes a release. Only release.yml and release-promote.yml may"* ]]
}

@test "another workflow that changes a release across two lines, or without naming a method, is refused (R8)" {
    for command in 'gh api -X PATCH \
              "repos/o/r/releases/123" -F prerelease=false' 'gh api "repos/o/r/releases/123" -F prerelease=false' \
        'gh api repos/o/r/releases --input body.json' 'gh --repo o/r release edit v0.7.0 --prerelease=false'; do
        cp "$REPO_ROOT/.github/workflows/lock-cleanup.yml" "$T/.github/workflows/lock-cleanup.yml"
        _swap "$T/.github/workflows/lock-cleanup.yml" '            gh api -X DELETE "repos/${{ github.repository }}/git/refs/${ref}"' "            gh api -X DELETE \"repos/\${{ github.repository }}/git/refs/\${ref}\"
            $command"
        _lint
        [ "$status" -eq 1 ] || { echo "$command: $output"; false; }
        [[ "$output" == *"lock-cleanup.yml"*"changes a release."* ]]
    done
}

@test "a publish script in a subfolder that deletes a release is refused (R8)" {
    mkdir -p "$T/scripts/publish/lib"
    printf '%s\n' '_gh_plain(["release", "delete", tag, "--yes"], 60)' > "$T/scripts/publish/lib/tidy.py"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"scripts/publish/lib/tidy.py: deletes a release"* ]]
}

@test "a publish script in Python that replaces release files is refused (R8)" {
    printf '%s\n' 'run(["gh", "release", "upload", tag,' '     path, "--clobber"])' > "$T/scripts/publish/again.py"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"scripts/publish/again.py: replaces release files"* ]]
}

@test "one more place that replaces release files is refused (R8)" {
    _swap "$RELEASE" '            "out/release/assets/SHA256SUMS.txt" \' '            "out/release/assets/SHA256SUMS.txt" --clobber \'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `release` uses `--clobber` 3 time(s), 2 reviewed'* ]]
}

@test "a release script that replaces the files of a public release is refused (R8)" {
    _swap "$RELEASE_SCRIPT" '[ "$is_draft" = "true" ] || die' '[ "$is_draft" = "true" ] || echo'
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"release-github.sh: no longer has the line"* ]]
}

@test "a publish script that deletes a release is refused (R8)" {
    printf '%s\n' '#!/usr/bin/env bash' 'gh release delete "$1" --yes --cleanup-tag' > "$T/scripts/publish/tidy.sh"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *"scripts/publish/tidy.sh: deletes a release"* ]]
    # The argument list of a Python call, and the repository named after `release`.
    for line in 'subprocess.run(["gh", "release", "delete", tag, "--yes"])' \
        'gh_api(["-X", "DELETE", "repos/o/r/releases/1"])' 'gh_api(["--method=DELETE", "repos/o/r/releases/assets/1"])' \
        'os.system("gh release -R o/r delete-asset v1 a.exe")' \
        '_gh_plain(["release", "delete", tag, "--yes"], 60)' \
        'gh_api(["-X", "DELETE",
        "repos/o/r/releases/1"])' \
        'gh_api(["repos/%s/releases/%d" % (repo, release_id),
                 "--method", "DELETE"])'; do
        rm -f "$T/scripts/publish/tidy.sh"
        printf '%s\n' 'import os, subprocess' "$line" > "$T/scripts/publish/tidy.py"
        _lint
        [ "$status" -eq 1 ] || { echo "$line: $output"; false; }
        [[ "$output" == *"scripts/publish/tidy.py: deletes a release"* ]]
    done
}
