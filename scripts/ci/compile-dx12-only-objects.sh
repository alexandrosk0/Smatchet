#!/usr/bin/env bash
# compile-dx12-only-objects.sh <configured Ninja build dir>
#
# Compiles, without linking, every object of SmatchetImGuiHost_DX12 and of the
# SmatchetPlugin_*_DX12 libraries. No other pull-request job does, so an error in the DX12
# host passed them all (#3443 left out an include in SmatchetImGuiHost.cpp). The core
# library, SmatchetCore_DX12, is built by the windows-msvc-light job.
# The objects come from the build graph, so a source added to a target is covered.
#
# Exit: 0 all compiled · 1 a compile failed, or the graph has no host object (this check
# would miss what it is for) · 2 usage.
set -euo pipefail

if [ $# -ne 1 ] || [ ! -f "$1/build.ninja" ]; then
    echo "usage: $0 <configured Ninja build dir>" >&2
    exit 2
fi
build_dir="$1"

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

echo "Compiling ${#objects[@]} objects of the DX12 host and plugins:"
printf '  %s\n' "${objects[@]}"
# -k 0: report every broken source, not only the first.
cmake --build "$build_dir" --target "${objects[@]}" -- -k 0
echo "All ${#objects[@]} compiled."
