#!/usr/bin/env bash
# compile-dx12-only-objects.sh <configured Ninja build dir>
#
# Compiles, without linking, the code that only the DX12/Unreal targets build:
#   1. every object of SmatchetImGuiHost_DX12 and of the SmatchetPlugin_*_DX12 libraries;
#   2. the objects of SmatchetCore_DX12 whose source has code under
#      SMATCHET_EMBEDDED_IN_UNREAL. The other core sources compile in the standalone build.
# No default target reaches these, so an error in them passes every other pull-request
# job (#3443 left out an include in SmatchetImGuiHost.cpp).
# The objects come from the build graph, so a source added to a target is covered.
#
# Exit: 0 all compiled · 1 a compile failed, or a group is empty (the graph or the
# define changed, and this check would cover nothing) · 2 usage.
set -euo pipefail

if [ $# -ne 1 ] || [ ! -f "$1/build.ninja" ]; then
    echo "usage: $0 <configured Ninja build dir>" >&2
    exit 2
fi
build_dir="$1"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

# "<path>.obj: <rule>" lines; the path separators and line ends of Windows are evened out.
graph="$(cmake --build "$build_dir" -- -t targets all | tr -d '\r' | tr '\\' '/')"

objects=()
while IFS= read -r object; do
    objects+=("$object")
done < <(sed -nE 's#^(CMakeFiles/(SmatchetImGuiHost|SmatchetPlugin_[A-Za-z0-9]+)_DX12\.dir/.*\.cpp\.(obj|o)): .*#\1#p' <<<"$graph")
if ! grep -q '/SmatchetImGuiHost_DX12\.dir/' <<<"${objects[*]-}"; then
    echo "::error::no SmatchetImGuiHost_DX12 object in the build graph of $build_dir" >&2
    exit 1
fi

sources="$(cd "$root" && grep -rl --include='*.cpp' SMATCHET_EMBEDDED_IN_UNREAL Source/Core/src | sort)" || {
    echo "::error::no source under Source/Core/src has SMATCHET_EMBEDDED_IN_UNREAL code" >&2
    exit 1
}
while IFS= read -r source; do
    object="$(grep -oE "^CMakeFiles/SmatchetCore_DX12\.dir/${source//./\\.}\.(obj|o)" <<<"$graph")" || {
        echo "::error::$source is not in SmatchetCore_DX12" >&2
        exit 1
    }
    objects+=("$object")
done <<<"$sources"

echo "Compiling ${#objects[@]} objects that only the DX12/Unreal targets build:"
printf '  %s\n' "${objects[@]}"
# -k 0: report every broken source, not only the first.
cmake --build "$build_dir" --target "${objects[@]}" -- -k 0
echo "All ${#objects[@]} compiled."
