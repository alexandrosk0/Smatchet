# smatchet_lua_work_budget_sources(<out-var> <lua-src-dir>)
#
# Lua's instruction hook counts Lua instructions, and a library function is one instruction however long
# it loops. This writes copies of lstrlib.c and ltablib.c whose long loops charge the work budget of
# Source/Core/include/Lua/LuaWorkBudget.h, and returns their paths in <out-var>. The caller compiles them
# in place of the originals and puts Source/Core/include on the target's include path.
#
# The copies go to the build tree: the fetched Lua tree is shared between build directories and stays as
# downloaded. Each edit must match the pinned Lua source exactly once; anything else stops the configure,
# so a Lua bump cannot drop a limit silently.

function(_smatchet_lua_edit_once _var _find _replace _label)
    set(_contents "${${_var}}")
    string(FIND "${_contents}" "${_find}" _first)
    string(FIND "${_contents}" "${_find}" _last REVERSE)
    if(_first EQUAL -1 OR NOT _first EQUAL _last)
        message(FATAL_ERROR
            "Lua work budget: the text for '${_label}' was not found exactly once in the Lua source. "
            "A Lua version bump likely changed it; re-derive cmake/SmatchetLuaWorkBudget.cmake.")
    endif()
    string(REPLACE "${_find}" "${_replace}" _contents "${_contents}")
    set(${_var} "${_contents}" PARENT_SCOPE)
endfunction()

function(_smatchet_lua_write_if_changed _path _contents)
    if(EXISTS "${_path}")
        file(READ "${_path}" _old)
        if(_old STREQUAL _contents)
            return()
        endif()
    endif()
    file(WRITE "${_path}" "${_contents}")
endfunction()

function(smatchet_lua_work_budget_sources _out_var _lua_src_dir)
    set(_out_dir "${CMAKE_BINARY_DIR}/lua-work-budget")
    set(_include [=[#include "lualib.h"
]=])
    set(_include_new [=[#include "lualib.h"
#include "Lua/LuaWorkBudget.h"
]=])

    # ---- lstrlib.c: pattern matching and plain-text search ----
    file(READ "${_lua_src_dir}/src/lstrlib.c" _str)
    _smatchet_lua_edit_once(_str "${_include}" "${_include_new}" "lstrlib include")
    _smatchet_lua_edit_once(_str
        [=[  lua_State *L;
  int matchdepth;]=]
        [=[  lua_State *L;
  smatchet::lua::LuaWorkCell *work;  /* SMATCHET: the run's work budget */
  int matchdepth;]=]
        "MatchState member")
    _smatchet_lua_edit_once(_str
        [=[  ms->L = L;
  ms->matchdepth = MAXCCALLS;]=]
        [=[  ms->L = L;
  ms->work = smatchet::lua::LuaWorkCellOf(L);
  ms->matchdepth = MAXCCALLS;]=]
        "prepstate")
    # Every retry of a backtracking pattern passes here.
    _smatchet_lua_edit_once(_str
        [=[  init: /* using goto's to optimize tail recursion */
]=]
        [=[  init: /* using goto's to optimize tail recursion */
  smatchet::lua::ChargeLuaWork(ms->L, ms->work, 2);
]=]
        "match step")
    # A repetition scans ahead before it starts giving characters back.
    _smatchet_lua_edit_once(_str
        [=[  while (singlematch(ms, s + i, p, ep))
    i++;
]=]
        [=[  while (singlematch(ms, s + i, p, ep)) {
    i++;
    if ((i & 0xFFFF) == 0)  /* charge a long scan while it runs */
      smatchet::lua::ChargeLuaWork(ms->L, ms->work, 0x10000);
  }
  smatchet::lua::ChargeLuaWork(ms->L, ms->work, (unsigned long long)(i & 0xFFFF));
]=]
        "max_expand scan")
    # A long character set is walked once per subject character.
    _smatchet_lua_edit_once(_str
        [=[      case '[': return matchbracketclass(c, p, ep-1);]=]
        [=[      case '[':
        if (ep - p > 8)
          smatchet::lua::ChargeLuaWork(ms->L, ms->work, (unsigned long long)(ep - p) / 4);
        return matchbracketclass(c, p, ep-1);]=]
        "character set")
    _smatchet_lua_edit_once(_str
        [=[    while (++s < ms->src_end) {
      if (*s == e) {]=]
        [=[    while (++s < ms->src_end) {
      smatchet::lua::ChargeLuaWork(ms->L, ms->work, 1);
      if (*s == e) {]=]
        "balanced match scan")
    _smatchet_lua_edit_once(_str
        [=[  if ((size_t)(ms->src_end-s) >= len &&
      memcmp(ms->capture[l].init, s, len) == 0)
    return s+len;
  else return NULL;]=]
        [=[  if ((size_t)(ms->src_end-s) < len)  /* also a position capture: its 'len' is a negative mark */
    return NULL;
  smatchet::lua::ChargeLuaWork(ms->L, ms->work, len / 16);
  if (memcmp(ms->capture[l].init, s, len) == 0)
    return s+len;
  else return NULL;]=]
        "back-reference compare")
    # A set is walked to its end to find where the pattern item stops, once per matcher step.
    _smatchet_lua_edit_once(_str
        [=[      } while (*p != ']');
      return p+1;]=]
        [=[      } while (*p != ']');
      if (p - set > 8)
        smatchet::lua::ChargeLuaWork(ms->L, ms->work, (unsigned long long)(p - set) / 8);
      return p+1;]=]
        "set end scan")
    _smatchet_lua_edit_once(_str
        [=[    case '[': {
      if (*p == '^') p++;
      do {  /* look for a ']' */]=]
        [=[    case '[': {
      const char *set = p;  /* SMATCHET: where the set starts */
      if (*p == '^') p++;
      do {  /* look for a ']' */]=]
        "set start")
    # A frontier tests its set twice without going through 'singlematch'.
    _smatchet_lua_edit_once(_str
        [=[            previous = (s == ms->src_init) ? '\0' : *(s - 1);
]=]
        [=[            previous = (s == ms->src_init) ? '\0' : *(s - 1);
            if (ep - p > 8)
              smatchet::lua::ChargeLuaWork(ms->L, ms->work, (unsigned long long)(ep - p) / 2);
]=]
        "frontier set")
    # Stock Lua leaves the depth counter of a kept gmatch iterator lowered when a match ends in an error,
    # so a second error could take it below zero, where it no longer stops the recursion.
    _smatchet_lua_edit_once(_str
        [=[  ms->level = 0;
  lua_assert(ms->matchdepth == MAXCCALLS);]=]
        [=[  ms->level = 0;
  ms->matchdepth = MAXCCALLS;]=]
        "depth counter reset")
    # A repeat of nothing would loop 'n' times to build an empty string.
    _smatchet_lua_edit_once(_str
        [=[  if (n <= 0) lua_pushliteral(L, "");
  else if (l + lsep < l || l + lsep > MAXSIZE / n)  /* may overflow? */]=]
        [=[  if (n <= 0 || (l == 0 && lsep == 0)) lua_pushliteral(L, "");
  else if (l + lsep < l || l + lsep > MAXSIZE / n)  /* may overflow? */]=]
        "empty repeat")
    # gsub: the replacement text is walked once per match, and a capture it names is pushed and converted
    # even when it is empty; a replacement function is called once per match.
    _smatchet_lua_edit_once(_str
        [=[  const char *news = lua_tolstring(L, 3, &l);
  for (i = 0; i < l; i++) {]=]
        [=[  const char *news = lua_tolstring(L, 3, &l);
  smatchet::lua::ChargeLuaWork(L, ms->work, 1 + l / 8);
  for (i = 0; i < l; i++) {]=]
        "gsub replacement text")
    _smatchet_lua_edit_once(_str
        [=[        push_onecapture(ms, news[i] - '1', s, e);
        luaL_tolstring(L, -1, NULL);]=]
        [=[        smatchet::lua::ChargeLuaWork(L, ms->work, 16);
        push_onecapture(ms, news[i] - '1', s, e);
        luaL_tolstring(L, -1, NULL);]=]
        "gsub replacement capture")
    _smatchet_lua_edit_once(_str
        [=[    case LUA_TFUNCTION: {
      int n;
      lua_pushvalue(L, 3);]=]
        [=[    case LUA_TFUNCTION: {
      int n;
      smatchet::lua::ChargeLuaWork(L, ms->work, 64);  /* the function may be a built-in */
      lua_pushvalue(L, 3);]=]
        "gsub replacement call")
    # The pattern is read once before any matching to see whether it is plain text.
    _smatchet_lua_edit_once(_str
        [=[  /* explicit request or no special characters? */
]=]
        [=[  if (lp > 64)
    smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), lp / 4);
  /* explicit request or no special characters? */
]=]
        "pattern pre-scan")
    _smatchet_lua_edit_once(_str
        [=[        if (p == ms->p_end)
          luaL_error(ms->L, "malformed pattern (missing ']')");]=]
        [=[        if (p == ms->p_end) {
          smatchet::lua::ChargeLuaWork(ms->L, ms->work, (unsigned long long)(p - set) / 8);
          luaL_error(ms->L, "malformed pattern (missing ']')");
        }]=]
        "unclosed set scan")
    _smatchet_lua_edit_once(_str
        [=[    case LUA_TTABLE: {
      push_onecapture(ms, 0, s, e);]=]
        [=[    case LUA_TTABLE: {
      smatchet::lua::ChargeLuaWork(L, ms->work, 32);  /* a lookup, and a number found is converted to text */
      push_onecapture(ms, 0, s, e);]=]
        "gsub replacement table")
    # Plain search: the scan for the first byte, then each candidate compared in pieces, so a needle that
    # almost matches everywhere pays for what it compares.
    _smatchet_lua_edit_once(_str
        [=[static const char *lmemfind (const char *s1, size_t l1,
                               const char *s2, size_t l2) {
  if (l2 == 0) return s1;  /* empty strings are everywhere */
  else if (l2 > l1) return NULL;  /* avoids a negative 'l1' */
  else {
    const char *init;  /* to search for a '*s2' inside 's1' */
    l2--;  /* 1st char will be checked by 'memchr' */
    l1 = l1-l2;  /* 's2' cannot be found after that */
    while (l1 > 0 && (init = (const char *)memchr(s1, *s2, l1)) != NULL) {
      init++;   /* 1st char is already checked */
      if (memcmp(init, s2+1, l2) == 0)
        return init-1;
      else {  /* correct 'l1' and 's1' to try again */
        l1 -= init-s1;
        s1 = init;
      }
    }
    return NULL;  /* not found */
  }
}]=]
        [=[static const char *lmemfind (lua_State *L, const char *s1, size_t l1,
                               const char *s2, size_t l2) {
  if (l2 == 0) return s1;  /* empty strings are everywhere */
  else if (l2 > l1) return NULL;  /* avoids a negative 'l1' */
  else {
    smatchet::lua::LuaWorkCell *work = smatchet::lua::LuaWorkCellOf(L);
    const char *init;  /* to search for a '*s2' inside 's1' */
    l2--;  /* 1st char will be checked by 'memchr' */
    l1 = l1-l2;  /* 's2' cannot be found after that */
    while (l1 > 0) {
      size_t done = 0;  /* bytes after the 1st char that are known equal */
      init = (const char *)memchr(s1, *s2, l1);
      if (init == NULL) {
        smatchet::lua::ChargeLuaWork(L, work, l1 / 64);  /* what 'memchr' scanned */
        break;
      }
      smatchet::lua::ChargeLuaWork(L, work, (size_t)(init - s1) / 64);
      init++;   /* 1st char is already checked */
      for (;;) {
        size_t step = l2 - done < 256 ? l2 - done : 256;
        smatchet::lua::ChargeLuaWork(L, work, 4 + step / 16);
        if (memcmp(init + done, s2 + 1 + done, step) != 0)
          break;
        done += step;
        if (done == l2)
          return init-1;
      }
      l1 -= init-s1;  /* correct 'l1' and 's1' to try again */
      s1 = init;
    }
    return NULL;  /* not found */
  }
}]=]
        "plain search")
    _smatchet_lua_edit_once(_str
        [=[lmemfind(s + init - 1, ls - (size_t)init + 1, p, lp)]=]
        [=[lmemfind(L, s + init - 1, ls - (size_t)init + 1, p, lp)]=]
        "plain search call")
    _smatchet_lua_write_if_changed("${_out_dir}/lstrlib.c" "${_str}")

    # ---- ltablib.c: loops over an index range a script chooses ----
    file(READ "${_lua_src_dir}/src/ltablib.c" _tab)
    _smatchet_lua_edit_once(_tab "${_include}" "${_include_new}" "ltablib include")
    _smatchet_lua_edit_once(_tab
        [=[      luaL_argcheck(L, 1 <= pos && pos <= e, 2, "position out of bounds");
]=]
        [=[      luaL_argcheck(L, 1 <= pos && pos <= e, 2, "position out of bounds");
      if (e - pos > 64)  /* a short shift is not worth the lookup */
        smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), smatchet::lua::LuaWorkUnits(e - pos, 4));
]=]
        "table.insert shift")
    _smatchet_lua_edit_once(_tab
        [=[  lua_geti(L, 1, pos);  /* result = t[pos] */
]=]
        [=[  if (size - pos > 64)  /* a short shift is not worth the lookup */
    smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), smatchet::lua::LuaWorkUnits(size - pos, 4));
  lua_geti(L, 1, pos);  /* result = t[pos] */
]=]
        "table.remove shift")
    _smatchet_lua_edit_once(_tab
        [=[                  "destination wrap around");
]=]
        [=[                  "destination wrap around");
    if (n > 64)  /* a short move is not worth the lookup */
      smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), smatchet::lua::LuaWorkUnits(n, 4));
]=]
        "table.move range")
    _smatchet_lua_edit_once(_tab
        [=[  last = luaL_optinteger(L, 4, last);
]=]
        [=[  last = luaL_optinteger(L, 4, last);
  if (last / 2 - i / 2 > 32)  /* halves: 'last - i' may overflow */
    smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), smatchet::lua::LuaWorkUnits(last / 2 - i / 2, 64));
]=]
        "table.concat range")
    # Comparing two long strings is a pass over both.
    _smatchet_lua_edit_once(_tab
        [=[  if (lua_isnil(L, 2))  /* no function? */
    return lua_compare(L, a, b, LUA_OPLT);  /* a < b */]=]
        [=[  if (lua_isnil(L, 2)) {  /* no function? */
    if (lua_type(L, a) == LUA_TSTRING && lua_type(L, b) == LUA_TSTRING) {
      size_t la = lua_rawlen(L, a);
      size_t lb = lua_rawlen(L, b);
      size_t shorter = la < lb ? la : lb;
      if (shorter > 16)  /* a short compare is not worth the lookup */
        smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), shorter / 4);
    }
    return lua_compare(L, a, b, LUA_OPLT);  /* a < b */
  }]=]
        "table.sort string compare")
    # A built-in function as the order function runs no Lua instructions, and may read both operands whole.
    _smatchet_lua_edit_once(_tab
        [=[    lua_pushvalue(L, 2);    /* push function */]=]
        [=[    if (lua_iscfunction(L, 2)) {
      size_t la = lua_type(L, a) == LUA_TSTRING ? lua_rawlen(L, a) : 0;
      size_t lb = lua_type(L, b) == LUA_TSTRING ? lua_rawlen(L, b) : 0;
      smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L),
                                   64 + smatchet::lua::LuaWorkUnits((long long)(la / 2 + lb / 2), 2));
    }
    lua_pushvalue(L, 2);    /* push function */]=]
        "table.sort built-in order function")
    # n * log2(n) comparisons, charged before the sort starts.
    _smatchet_lua_edit_once(_tab
        [=[    luaL_argcheck(L, n < INT_MAX, 1, "array too big");
]=]
        [=[    luaL_argcheck(L, n < INT_MAX, 1, "array too big");
    if (n > 64) {  /* a short sort is not worth the lookup */
      unsigned int bits = 1;
      lua_Integer rest = n;
      while (rest >>= 1)
        bits++;
      smatchet::lua::ChargeLuaWork(L, smatchet::lua::LuaWorkCellOf(L), smatchet::lua::LuaWorkUnits(n, 8 * bits));
    }
]=]
        "table.sort")
    _smatchet_lua_write_if_changed("${_out_dir}/ltablib.c" "${_tab}")

    set(${_out_var} "${_out_dir}/lstrlib.c" "${_out_dir}/ltablib.c" PARENT_SCOPE)
endfunction()
