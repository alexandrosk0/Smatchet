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
    cp "$REPO_ROOT/CMakePresets.json" "$T/"
    RELEASE="$T/.github/workflows/release.yml"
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
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade]" "needs: [prove-commit, release, verify-release-tests, verify-upgrade]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'job `publish` does not need `verify-shipped`'* ]]
}

@test "publish no longer waiting for prove-commit or the Release/LTO tests is refused" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade]" "needs: [release, verify-shipped]"
    _lint
    [ "$status" -eq 1 ]
    [[ "$output" == *'`prove-commit`'*'`verify-release-tests`'* ]]
}

@test "publish no longer waiting for the upgrade matrix is refused (R3)" {
    _swap "$RELEASE" "needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade]" "needs: [prove-commit, release, verify-shipped, verify-release-tests]"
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
    needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade]" "    name: Make the release public
    permissions: write-all
    needs: [prove-commit, release, verify-shipped, verify-release-tests, verify-upgrade]"
    run python3 - "$RELEASE" <<'PY'
import sys
path = sys.argv[1]
text = open(path, encoding="utf-8").read()
old = "    timeout-minutes: 15\n    permissions:\n      contents: write\n"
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
