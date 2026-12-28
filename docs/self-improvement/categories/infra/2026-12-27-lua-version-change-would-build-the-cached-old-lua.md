- 2026-12-27 · code-review · [infra] · P2 — A Lua version change would silently build the old Lua from a restored cache
  Details: the root `CMakeLists.txt` downloads Lua only if `.fetchcontent-src/lua-src` does not exist, and the directory
  name has no version. After a version change the cache key misses, `restore-keys` brings back the previous copy, the
  download and its hash check are skipped, and the old sources are compiled. A local checkout behaves the same. The git
  dependencies are moved to their pinned commit instead, and curl has a version check. Not triggered so far: Lua has
  stayed at 5.3.6.
  Concrete next action: put the version in the directory name (`lua-5.3.6-src`), or compare `LUA_VERSION_MAJOR`,
  `LUA_VERSION_MINOR` and `LUA_VERSION_RELEASE` in `src/lua.h` after the restore and fail on a mismatch. Known bad case: a `lua-src` holding another release.
  Status: open
  Last-reviewed: 2026-12-27
