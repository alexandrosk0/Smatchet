# Withheld tracker token: review leftovers

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: the code review of the change that ties a stored tracker token to its site.
- **Status**: open

## What happened

1. `cache_keys::WaitsForWithheldToken` pauses replay by the active Jira site's token, not the token of the site the queue key names. If the first site's token is withheld and the user switches to an extra site with its own token, a pane still keyed to the first site can replay its rows until it syncs. They are refused for want of a token and archived; the user can restore them.
2. No test pins the call to `ForgetWithheldTokensReplaced` in the Preferences save (`SmatchetPreferencesUi.cpp`). Only the helper and the save path are tested.
3. The Preferences help text for the MCP Lua setting names only `run_lua`, not `debug.lua_eval` and `debug.lua_log_test`. It is a visual change, so it waits for a UI pass.

## Proposed fix

1. Also pause when `cfg.ApiTokenWithheld` and `IsOffActiveJiraSite(key, ActiveJiraSiteCacheKey(cfg))`. Such a pane is about to sync with the active site, so no row is stranded.
2. Drive the save in a bucket-E test: enter a token, remove it, and check the config file holds none.
3. Name the three commands in the help text.

**Done when**: a case in `CacheBackendKeyPure.test.cpp` covers the site switch, the bucket-E test fails without the call, and the help text lists the three commands.
