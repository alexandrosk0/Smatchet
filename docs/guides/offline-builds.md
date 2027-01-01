<!-- tier: project -->
# Offline / restricted-network builds

> Slice 6 of [docs/plans/shipped/first-time-setup-hardening.md](../plans/shipped/first-time-setup-hardening.md). Niche audience — contributors behind restrictive firewalls, corporate proxies that block `https://github.com`, air-gapped CI runners, or first-time setups where re-downloading every dependency on every fresh clone is painful.

Smatchet pulls 11 third-party libraries via CMake `FetchContent` at configure time. The very first configure on a fresh clone takes ~5 min (see [BUILD.md § First-time verification](../../BUILD.md)). Every subsequent fresh clone repeats those downloads unless you steer FetchContent to a pre-populated cache.

This doc shows three options, in order of effort:

1. **Pre-populate `build/<preset>/_deps/`** from a peer who already built (cheapest)
2. **Override `FETCHCONTENT_SOURCE_DIR_<NAME>`** per dependency to a local clone (most flexible)
3. **Override `FETCHCONTENT_BASE_DIR`** to a shared network drive (one-time setup, persistent)

## Dependency inventory

Pinned in [CMakeLists.txt](../../CMakeLists.txt), [cmake/SmatchetThirdParty.cmake](../../cmake/SmatchetThirdParty.cmake) (the json and libcurl archives), [cmake/ImGuiTestEngine.cmake](../../cmake/ImGuiTestEngine.cmake), and [tests/CMakeLists.txt](../../tests/CMakeLists.txt):

| FetchContent name | Repo | Pin | Source-of-truth |
|---|---|---|---|
| `json` | `nlohmann/json` | `v3.11.3` (release archive, SHA-256) | `cmake/SmatchetThirdParty.cmake` |
| `cpr` | `libcpr/cpr` | `1.9.2` | `CMakeLists.txt` |
| `sqlitecpp` | `SRombauts/SQLiteCpp` | `3.4.0` | `CMakeLists.txt` |
| `httplib` | `yhirose/cpp-httplib` | `v0.14.1` | `CMakeLists.txt` |
| `md4c` | `mity/md4c` | `release-0.5.2` | `CMakeLists.txt` |
| `ghc_filesystem` | `gulrak/filesystem` | `v1.5.14` | `CMakeLists.txt` |
| `glfw` | `glfw/glfw` | `3.3.8` | `CMakeLists.txt` |
| `sol2` | `ThePhD/sol2` | `v2.20.6` | `CMakeLists.txt` |
| `imgui` | `ocornut/imgui` | `329c5a6b3be75ebf54506d3ae94b836ffcf19fa0` (docking) | `CMakeLists.txt` |
| `imgui_test_engine` | `ocornut/imgui_test_engine` | `8568767ad4c53d6ce02d65f01a09d30fb630bd80` | `cmake/ImGuiTestEngine.cmake` |
| `doctest` | `doctest/doctest` | `v2.4.11` | `tests/CMakeLists.txt` |

When in doubt, the canonical answer is `grep -rE "FetchContent_Declare|GIT_REPOSITORY|GIT_TAG|set\(SMATCHET_(JSON|CURL)_" CMakeLists.txt cmake/ tests/`.

## Option 1 — Copy `_deps/` from a peer

If a teammate already has a clean build in the same preset, the cheapest path is to copy their populated `_deps/` directory:

```powershell
# On the peer's machine, with build/ninja-iter-msvc/ populated:
Compress-Archive -Path build\ninja-iter-msvc\_deps -DestinationPath smatchet-deps-iter.zip

# On yours, after `cmake --preset ninja-iter-msvc` has run far enough to create build/ninja-iter-msvc/:
Expand-Archive -Path smatchet-deps-iter.zip -DestinationPath build\ninja-iter-msvc\
```

Then re-run `cmake --preset ninja-iter-msvc`. FetchContent detects the existing populated state via the `_subbuild/` marker files and skips the download.

**Cache hit semantics** — `_deps/` only re-uses across:

- **Same preset name**: `build/ninja-iter-msvc/_deps` does not feed `build/ninja-debug-msvc/_deps`. Each preset has its own copy.
- **Same compiler + same generator**: a `_deps/` built under MSVC will not reliably feed a Clang preset or vice versa; pre-built object files diverge. Header-only deps (`json`, `ghc_filesystem`, `httplib`, `sol2`, `doctest`) port; compiled deps (`cpr`, `sqlitecpp`, `glfw`, `imgui`, `md4c`, `imgui_test_engine`) do not.
- **Same pin**: if the source tree bumps a pin (e.g. md4c `release-0.5.2` → `release-0.5.3`), the stale `_deps/<name>-src/` will not match. Wipe that subdir and let FetchContent re-fetch.

If a deps copy is large or stale, just delete it: `rm -rf build/<preset>/_deps && cmake --preset <preset>`.

## Option 2 — `FETCHCONTENT_SOURCE_DIR_<NAME>` per dependency

CMake honours `FETCHCONTENT_SOURCE_DIR_<NAME>` (uppercased dependency name) as an override pointing at a pre-existing source tree on disk. FetchContent skips the clone entirely and uses the directory as-is.

```powershell
# One-time clone each dep into a shared offline mirror:
mkdir C:\offline-deps
git clone --depth 1 --branch v3.11.3   https://github.com/nlohmann/json.git              C:\offline-deps\json
git clone --depth 1 --branch 1.9.2     https://github.com/libcpr/cpr.git                 C:\offline-deps\cpr
git clone --depth 1 --branch 3.4.0     https://github.com/SRombauts/SQLiteCpp.git        C:\offline-deps\sqlitecpp
git clone --depth 1 --branch v0.14.1   https://github.com/yhirose/cpp-httplib.git        C:\offline-deps\httplib
git clone --depth 1 --branch release-0.5.2 https://github.com/mity/md4c.git              C:\offline-deps\md4c
git clone --depth 1 --branch v1.5.14   https://github.com/gulrak/filesystem.git          C:\offline-deps\ghc_filesystem
git clone --depth 1 --branch 3.3.8     https://github.com/glfw/glfw.git                  C:\offline-deps\glfw
git clone --depth 1 --branch v2.20.6   https://github.com/ThePhD/sol2.git                C:\offline-deps\sol2
git clone --depth 1 --branch v2.4.11   https://github.com/doctest/doctest.git            C:\offline-deps\doctest
# imgui + imgui_test_engine are pinned to commit SHAs, not tags — clone full and checkout:
git clone https://github.com/ocornut/imgui.git              C:\offline-deps\imgui
git -C C:\offline-deps\imgui checkout 329c5a6b3be75ebf54506d3ae94b836ffcf19fa0
git clone https://github.com/ocornut/imgui_test_engine.git  C:\offline-deps\imgui_test_engine
git -C C:\offline-deps\imgui_test_engine checkout 8568767ad4c53d6ce02d65f01a09d30fb630bd80
```

Then point CMake at the mirror at configure time:

```powershell
cmake --preset ninja-iter-msvc `
    -DFETCHCONTENT_SOURCE_DIR_JSON="C:/offline-deps/json" `
    -DFETCHCONTENT_SOURCE_DIR_CPR="C:/offline-deps/cpr" `
    -DFETCHCONTENT_SOURCE_DIR_SQLITECPP="C:/offline-deps/sqlitecpp" `
    -DFETCHCONTENT_SOURCE_DIR_HTTPLIB="C:/offline-deps/httplib" `
    -DFETCHCONTENT_SOURCE_DIR_MD4C="C:/offline-deps/md4c" `
    -DFETCHCONTENT_SOURCE_DIR_GHC_FILESYSTEM="C:/offline-deps/ghc_filesystem" `
    -DFETCHCONTENT_SOURCE_DIR_GLFW="C:/offline-deps/glfw" `
    -DFETCHCONTENT_SOURCE_DIR_SOL2="C:/offline-deps/sol2" `
    -DFETCHCONTENT_SOURCE_DIR_DOCTEST="C:/offline-deps/doctest" `
    -DFETCHCONTENT_SOURCE_DIR_IMGUI="C:/offline-deps/imgui" `
    -DFETCHCONTENT_SOURCE_DIR_IMGUI_TEST_ENGINE="C:/offline-deps/imgui_test_engine"
```

**Note the uppercased name** — CMake matches the variable to the `FetchContent_Declare(<name> ...)` first argument, uppercased. The first arg `ghc_filesystem` becomes `GHC_FILESYSTEM`; `imgui_test_engine` becomes `IMGUI_TEST_ENGINE`.

This is the right option when the firewall lets you clone these repos once (e.g. on the side of an SSH bastion) but not on every fresh build.

## Option 3 — `FETCHCONTENT_BASE_DIR` to a network share

If a team shares a network drive that holds a populated FetchContent layout, override the entire base directory once:

```powershell
$env:FETCHCONTENT_BASE_DIR = "\\fileserver\smatchet-deps\msvc-iter"
cmake --preset ninja-iter-msvc
```

The base dir contains `<name>-src/` + `<name>-build/` + `<name>-subbuild/` for each FetchContent declaration. Same cache-hit semantics as Option 1 — compiler + generator must match.

This is the right option for a static team that builds frequently against the same preset.

## Troubleshooting

**`git-sh-setup: file not found` during a fresh configure.** A from-scratch FetchContent populate of a dep with git submodules fails its submodule-update sub-step:

```text
Cloning into 'cpr-src'...
C:/Program Files/Git/mingw64/libexec/git-core\git-submodule: line 22: .: git-sh-setup: file not found
CMake Error ... Failed to update submodules in: '.../.fetchcontent-src/cpr-src'
  Build step for cpr failed: 1
```

The dep's *clone* succeeds; only its *submodule* step dies. Cause: the populate runs `git submodule` from a cmd.exe spawn whose PATH was sourced through `scripts/dev/with-msvc-env.sh` (vcvars64), and vcvars drops Git's `libexec/git-core` from PATH so the submodule wrapper can't find its `git-sh-setup` helper. The git declares carry `GIT_SUBMODULES ""` for this reason. If it recurs on a new dep:

- Add `GIT_SUBMODULES ""` to that dep's `FetchContent_Declare` if its submodules aren't needed for the build, **or**
- `export GIT_EXEC_PATH="$(git --exec-path)"` **and** prepend `$(git --exec-path)` to `PATH` before the configure step (GIT_EXEC_PATH alone is not enough — the wrapper resolves siblings via PATH), **or**
- Use Option 1/2/3 above to skip the clone entirely (seed a clean source tree + `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`).

**`Failed to ... json-populate-gitupdate` after switching to an older branch.** Older branches fetch json with git, and the directory now holds the release archive, which is no git checkout. Delete `.fetchcontent-src/json-src` and `.fetchcontent-src/json-subbuild`, then configure again. The way forward needs nothing: the archive replaces an old checkout by itself. If the switch to the archive is ever reverted, delete the `.fetchcontent-src` caches in GitHub Actions too, or CI fails the same way.

**A download stalls.** Git gives up after 60 seconds without data and tries twice more. A server that goes silent during the TLS handshake takes 300 seconds a try instead; git has no setting for that. The json and libcurl archives give up after 60 seconds without data and after 120 seconds in all, and CMake 3.27 or later tries up to six times (an older one stops at the first timeout). On a link that is silent for longer, set `GIT_HTTP_LOW_SPEED_LIMIT` and `GIT_HTTP_LOW_SPEED_TIME` in the environment: a value you set there is kept, one from `git config` is not.

**`.fetchcontent-src` cross-worktree cache poisoning.** Configure aborts at the generate step:

```text
CMake Error: The current CMakeCache.txt directory <A>/.fetchcontent-src/<dep>-subbuild/CMakeCache.txt
  is different than the directory <B>/.fetchcontent-src/<dep>-subbuild where CMakeCache.txt was created.
CMake Generate step failed.
```

The per-dep **subbuild** caches embed the absolute path of the worktree that first populated them. `FETCHCONTENT_BASE_DIR` defaults to `${CMAKE_SOURCE_DIR}/.fetchcontent-src`, so each worktree owns a distinct copy by design — **never symlink or hand-copy one `.fetchcontent-src` across worktrees**. Recover by wiping the offending preset build dir + `.fetchcontent-src` and reconfiguring clean, or seed from a sibling whose cache was built in-place for the *current* path (Option 1).

## When NOT to do this

Most contributors should accept the one-time ~5 min cost and skip this doc. The options above add operational complexity (mirror maintenance, drift between `GIT_TAG` pins and mirror state) that isn't worth it for occasional builds.

You want this doc when:

- Your firewall blocks `https://github.com` outright.
- You're cutting fresh worktrees / containers daily and the FetchContent download dominates the workflow.
- You're on a metered or air-gapped network.
- You need bit-exact reproducibility against a fixed mirror snapshot for compliance / audit.

## Related

- [BUILD.md](../../BUILD.md) — top-level build recipes + first-time verification.
- [scripts/dev/doctor.sh](../../scripts/dev/doctor.sh) — toolchain pre-flight checks (Slices 2/3).
- [docs/plans/shipped/git-to-perforce-migration.md](../plans/shipped/git-to-perforce-migration.md) — the dual-VCS plan adds Perforce as an opt-in local layer alongside git; FetchContent stays git-backed, so this offline-builds doc continues to apply regardless of whether you've enabled the p4 layer. Earlier drafts of that plan called for vendoring all third-party deps into `//smatchet/main/third_party/`, but that scope was dropped per the 2026-05-21 rewrite — see § Superseded in the plan doc.
