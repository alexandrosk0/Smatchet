#!/usr/bin/env bash
# capture-built-release.sh -- capture the fixture set of a release build that is not published yet.
#
# Runs scripts/publish/capture-release-fixtures.py on the x64 portable zip among the assets
# release-github.sh built, and verifies the set it wrote. Two callers, so that a command the
# capture needs and a build no longer accepts is found on develop and not at the next tag:
#   - release.yml, job capture-fixtures: the packages of the release itself;
#   - build-and-test.yml, job windows-x64-installer: every develop commit.
# What a set is: tests/fixtures/releases/README.md.
#
# Usage: capture-built-release.sh --assets <dir> --scratch <dir> [--no-checksums]
#   --assets   directory with *-windows-portable.zip and SHA256SUMS.txt, which must match
#   --scratch  directory to create; must not exist. The build records paths under it in the
#              set, so it must not name a person or a machine. The set is <scratch>/out.
#   --no-checksums  the assets have no SHA256SUMS.txt: only release.yml writes one, a develop build
#              has none
# Environment: CAPTURED_BY (recorded in the manifest), ImageOS and ImageVersion (hosted runners).
#
# Exit codes: 0 the set was captured and verified; 1 anything else; 2 usage.
set -euo pipefail

usage() {
    echo "usage: capture-built-release.sh --assets <dir> --scratch <dir> [--no-checksums]" >&2
    exit 2
}

assets=""
scratch=""
checksums=true
while [ $# -gt 0 ]; do
    if [ "$1" = "--no-checksums" ]; then checksums=false; shift; continue; fi
    [ $# -ge 2 ] || usage
    case "$1" in
        --assets) assets="$2" ;;
        --scratch) scratch="$2" ;;
        *) usage ;;
    esac
    shift 2
done
if [ -z "$assets" ] || [ -z "$scratch" ]; then usage; fi

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/common/smatchet-cmake-common.sh
. "$repo_root/scripts/common/smatchet-cmake-common.sh"
capture="$repo_root/scripts/publish/capture-release-fixtures.py"
python="$(smatchet_python)"

if [ "$checksums" = "true" ]; then
    (cd "$assets" && sha256sum --check --strict SHA256SUMS.txt)
fi
# Exactly one: the light and the ARM64 zip have a longer name.
zip="$(find "$assets" -maxdepth 1 -type f -name '*-windows-portable.zip')"
if [ ! -f "$zip" ]; then
    echo "capture-built-release: expected one *-windows-portable.zip in ${assets}, found: '${zip}'" >&2
    exit 1
fi
# The version the sources name. A publishing run has checked that its tag is the same; a rehearsal
# or a develop build has no version in its tag.
version="$(smatchet_version_tag "$(smatchet_project_version "$repo_root")")"

mkdir -- "$scratch"
"$python" "$capture" capture --version "$version" --zip "$zip" \
    --out "$scratch/out" --work "$scratch/work-$version" \
    --input "$repo_root/tests/fixtures/releases/_capture-input/linear-backend.json" \
    --captured-by "${CAPTURED_BY:-}" --runner "${ImageOS:-unknown} ${ImageVersion:-unknown}"
printf '{"schema": 1, "sets": ["%s"]}\n' "$version" > "$scratch/out/index.json"
"$python" "$capture" verify --root "$scratch/out" --require "$version"
