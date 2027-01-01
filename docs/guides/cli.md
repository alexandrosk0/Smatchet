<!-- tier: project -->
# Smatchet CLI Guide

The Smatchet CLI exposes the full [unified Command System](docs/plans/command-system-plan.md) from the shell. It connects to a running Smatchet instance over its MCP HTTP endpoint and dispatches any registered command — the same catalog that feeds the in-app Command Palette (Ctrl+Shift+P), MCP tools, and Lua automation.

## Contents

- [Quick start](#quick-start)
- [Connection and discovery](#connection-and-discovery)
- [Flags](#flags)
- [Exit codes](#exit-codes)
- [Output format](#output-format)
- [Command catalogue](#command-catalogue)
  - [commands](#commands) · [app](#app) · [sync](#sync) · [view](#view)
  - [tickets](#tickets) · [ticket](#ticket) · [fields](#fields) · [users](#users)
  - [attach](#attach) · [offline](#offline) · [config](#config)
  - [perf](#perf) · [lua](#lua) · [scenario](#scenario) · [debug](#debug)
- [Local-user-only commands and settings](#local-user-only-commands-and-settings)
- [Config overrides](#config-overrides)
- [Environment variables](#environment-variables)
- [Composability examples](#composability-examples)
- [Perf workflow](#perf-workflow)

---

## Quick start

```bash
# Requires a running Smatchet instance with MCP enabled (mcp_enabled: true in config); the last command is different.

# List all available commands
Smatchet.exe cmd commands.list --pretty

# Get full schema for one command
Smatchet.exe cmd commands.help --name=tickets.search_active

# Search tickets
Smatchet.exe cmd tickets.search_active --query=auth --limit=5

# Pipe ticket IDs into a second command
Smatchet.exe cmd tickets.list_active --quiet | head -10

# Preview a config change without applying it
Smatchet.exe cmd config.set --key=logMinLevel --value=debug --dry-run

# Run a perf benchmark scenario in an instance of its own (close any Smatchet window with MCP on first); the result
# holds the timings
Smatchet.exe cmd scenario.run --name=priority-grid-scroll --frames=600 --yes --spawn
```

---

## Connection and discovery

The CLI attaches to a **running** Smatchet instance over its MCP HTTP endpoint. No separate server process is needed.

**Endpoint discovery** (highest priority first):

| Source | How |
|---|---|
| Explicit flags | `--mcp-host=<host> --mcp-port=<port>` |
| Environment | `SMATCHET_MCP_HOST` / `SMATCHET_MCP_PORT` |
| `instance.json` | `<userData>/instance.json` written once the MCP server has its port, unless another running Smatchet of the profile is named in it (this one then stays unlisted until its MCP server restarts); PID is verified alive before the port is trusted |
| Default | `127.0.0.1:42360` |

**The saved MCP token.** When the profile has an MCP token (`mcp_auth_token`), the CLI sends it only to `127.0.0.1` (or `localhost`), and only when the port comes from `instance.json` or you named it with a flag or environment variable. On the default port it is withheld, because any program may listen there. For another host, or to send it anyway, add `--mcp-send-token`: it travels over plain HTTP. If the server then refuses the call, the error hint says that the token was withheld. Name only a port that you know is Smatchet's.

**Enable MCP in the app** by setting `"mcp_enabled": true` in `smatchet_config.json`, or via:

```bash
Smatchet.exe cmd config.set --key=mcpEnabled --value=true --spawn
```

If no instance is reachable, the CLI exits with code **6** (`not-connected`) and prints a structured error to stderr.

With `--spawn`, the CLI starts an instance of its own when nothing listens on the endpoint, and also when a program there gives no HTTP answer within 5 seconds; it names that endpoint in a `[spawn]` line on stderr. It does not check this when `instance.json` names the endpoint: a running app of the profile may only be busy, and is used.

---

## Flags

All flags apply to every `cmd` invocation.

| Flag | Description |
|---|---|
| `--pretty` | Indent the stdout JSON (2 spaces). Default is compact single-line. |
| `--quiet` / `-q` | Bare scalar output for shell pipelines. Lists print one id/name per line; scalars print the value alone. Errors still go to stderr. |
| `--yes` | Confirm a destructive command. Without it the command exits **5** (`confirm-required`) and never prompts. It does not unlock a [local-user-only](#local-user-only-commands-and-settings) command. |
| `--dry-run` | Preview a mutation: validate args, compute the `wouldDo` diff, return without mutating. Commands without dry-run support exit **9** (`dry-run-unsupported`). |
| `--tokens` | Estimate output size in tokens (`bytes ÷ 4`, ±30%) and print `{tokens_estimate, bytes}` to stderr. No stdout. Use to pre-check before pulling large results into agent context. |
| `--timeout=<ms>` | Cap async wait; passed as `__timeout_ms` to the server. Default: `SMATCHET_SPAWN_TIMEOUT_MS` or no cap; without a cap the CLI waits up to 10 minutes for the answer. |
| `--mcp-host=<host>` | Override the MCP host (default: `127.0.0.1` / `SMATCHET_MCP_HOST`). |
| `--mcp-port=<int>` | Override the MCP port (default: `SMATCHET_MCP_PORT` / `instance.json` / `42360`). |
| `--mcp-send-token` | Send the saved MCP token to any address. See [Connection and discovery](#connection-and-discovery). |
| `--help` / `-h` | After a command name: print human-readable schema. Without a name: print this flag summary. |

### Safe two-phase pattern for destructive commands

```bash
# 1. Preview what would change
Smatchet.exe cmd ticket.set_field --id=PROJ-1 --field=status --value=Done --dry-run

# 2. Execute only if the preview is acceptable
Smatchet.exe cmd ticket.set_field --id=PROJ-1 --field=status --value=Done --yes
```

---

## Exit codes

Stable across versions. Agents should branch on these.

| Code | Meaning |
|---|---|
| `0` | Success (`ok: true`) |
| `2` | Unknown command |
| `3` | Missing required arg or validation error |
| `4` | Handler error, backend error, or not found |
| `5` | Confirm required — destructive command without `--yes`. Also `forbidden`: a [local-user-only](#local-user-only-commands-and-settings) command or setting asked for through an open window; `--yes` does not change that, `--spawn` does |
| `6` | Not connected — no running instance reachable |
| `7` | Transport error — HTTP failed after connecting; the command may have run |
| `8` | Timeout — no answer or no result within the wait; the command may still be running |
| `9` | Dry-run unsupported — `--dry-run` passed to a read-only command |

---

## Output format

**Stdout** is always exactly one JSON document (canonical envelope):

```json
{ "ok": true,  "command": "tickets.list_active", "data": { "items": [...], "total": 38, "limit": 10, "offset": 0, "hasMore": true } }
{ "ok": false, "command": "tickets.serch_active", "error": { "code": "unknown-command", "message": "...", "suggestions": ["tickets.search_active"] } }
```

Dry-run responses add `"dryRun": true` and a `"wouldDo"` payload:

```json
{ "ok": true, "command": "ticket.set_field", "dryRun": true, "data": { "wouldDo": { "ticket": "X-1", "field": "status", "from": "In Progress", "to": "Done" } } }
```

**Stderr** is for errors, `--tokens` estimates, and diagnostics only. Stdout is always parseable JSON.

**Pagination**: list commands accept `--limit` (default 50, max 500) and `--offset` (default 0). They refuse a value outside the signed 32-bit range (-2147483648 to 2147483647) with `validation-error`. Every list response includes `{items, total, limit, offset, hasMore}`.

---

## Command catalogue

### commands

Agent discovery entry points.

| Command | Params | Notes |
|---|---|---|
| `commands.list` | `category?`, `limit?`, `offset?`, `full?` | Full catalog; filter by category name. With `--full`, a parameter that takes a JSON list has `"array": true` |
| `commands.help` | `name` *(required)* | Full schema + helpText + examples |
| `commands.search` | `query` *(required)*, `limit?` | Fuzzy match by name or summary |
| `commands.recents` | `limit?` | Most recently dispatched names |

```bash
Smatchet.exe cmd commands.list --category=perf --quiet
Smatchet.exe cmd commands.help --name=scenario.run --pretty
Smatchet.exe cmd commands.search --query=sync
```

---

### app

| Command | Params | Notes |
|---|---|---|
| `app.version` | — | `{version, releaseRepo}` |
| `app.quit` | — | Destructive (`--yes`). Requests graceful shutdown. |
| `app.check_updates` | — | Queries GitHub for a newer release. Prereleases count when "Include prerelease builds" is on; `includesPrereleases` in the answer says so |
| `app.set_readonly` | `on` *(bool, required)* | Destructive (`--yes`). Persists to config. Dry-run supported. Turning it off is [local-user-only](#local-user-only-commands-and-settings). |

---

### sync

| Command | Params | Notes |
|---|---|---|
| `sync.incremental` | — | Delta reload: when delta sync is enabled (`DeltaSyncEnabled`) and the tracker can list ticket versions (Jira today), lists the view's tickets with their last-updated times and downloads only the ones that changed (the rest come from the cache). Otherwise it runs a full fetch, which is not an error: delta sync disabled, a tracker without a version list, no cached versions yet, a version-list or body-download error, or a change set larger than half the view (and over 100 tickets). Async. Dry-run supported. |
| `sync.full` | — | Forces a full re-download of the active view and overrides stored version stamps, so every row is re-fetched. The cache and the offline queue (queued edits and creates) are not wiped, but rows that left the view are still removed when the sync completes. **Behaviour change:** `sync.full` used to wipe the cache first; callers that relied on the old wipe must now call `cache.recreate` (destructive, asks for confirmation). Async. Dry-run supported. |
| `sync.stats` | — | What the last finished sync session cost: `{valid, requestId, mode (full/delta), rosterSize, bodiesFetched, unchanged, requests, downloadBytes, uploadBytes, durationMs, fallbackReason, completed, error, errorKind}`. `errorKind` is the kind of `error` (`ok` when `error` is empty; otherwise `transport`, `auth`, `rate_limited`, `not_found`, `invalid_request`, `server_error`, `parse`, `cancelled` or `unknown`). `requests`, `downloadBytes` and `uploadBytes` are approximate: they sample a traffic counter shared by every pane, so two panes syncing at once cross-count each other. |
| `cache.recreate` | — | Destructive (`--yes`). Wipes the local cache database **including queued offline edits**, and the downloaded attachment copies and field icons, then re-fetches the active view in full. If the recreate fails it returns an error (`handler-error`) and no follow-up full re-fetch starts; the message says whether the cache files were already deleted ("was not recreated" means nothing changed, "was wiped" means the cached issues and queued edits are gone and the new database could not be set up — the panes and the queue view are refreshed, and `sync.full` or a restart refills them). A failure that did wipe the files still re-syncs every pane other than the focused one: each is re-read from the database that is open and re-armed to sync on its next frame, because a wiped cache is worth refilling; the focused pane is re-read too and starts no follow-up re-fetch, so run `sync.full` for it, except that a sync the focused pane itself requested while the recreate ran (a views load that finished meanwhile, for instance) is still replayed with the mode it asked for. A failure that wiped nothing re-arms nothing. The wipe runs on a worker behind a "recreating" gate: the UI thread never waits for a pane's in-flight sync (each is cancelled and joined on the worker, which takes up to one request timeout), a sync requested meanwhile (a pane opened during the recreate, for instance) is held back and runs when the new database is in place, other cache readers see no cache until then, and an edit, comment or new issue that would be queued offline in that window fails at once with a "being recreated, retry in a moment" message instead of being queued into the file that is about to be deleted (queued offline rows are wiped by the recreate by design). A second `cache.recreate` meanwhile is refused (`handler-error`, "already being recreated"). **Result:** a caller on another thread (CLI, MCP, Lua) waits off the UI thread for the outcome and gets the final result, `{triggered, completed: true, wiped}`; if the recreate is still running after the command timeout (`--timeout`, 5 minutes by default) it returns `{triggered, started: true, completed: false}` and the completion toast and the log report the rest. A caller already on the UI thread (the command palette) cannot wait, so it gets `{triggered, started: true, completed: false}` at once and a toast reports the outcome. The one-shot in-process CLI (`Smatchet.exe cmd cache.recreate --yes` in a build without MCP) runs the command on the UI thread but draws no frame, so it pumps the UI-thread queue itself until the recreate has finished and returns the final result `{triggered, completed: true, wiped}` (bounded by `--timeout`, 5 minutes by default; if it has not finished by then the command fails, because the process would abandon the recreate on exit). That one-shot process also exits before the follow-up re-fetch below runs (its config and views are read on a worker and the sync starts from a later UI-thread post, which a process that draws no frame never reaches), so it leaves the new cache empty and the next app start syncs. The follow-up full re-fetch of the focused pane is started by the recreate itself (on success only) when the new database is ready, not before, and a sync that pane had requested while the recreate ran (a views load that finished meanwhile, for instance) rides on that re-fetch with Full winning, so one session runs, not two; a failed recreate runs no follow-up re-fetch (see the failure paragraph above for which panes re-sync anyway). Dry-run supported. |
| `sync.refresh_local` | — | Rebuild in-memory list from SQLite; no network. Fire-and-forget: returns `{triggered: true}` once the read is started, before the list is rebuilt; the grid updates when it lands. |
| `sync.fetch_active_view` | — | Fetch active view inline (no cache write). Returns tickets directly. When nothing could be fetched it fails (`backend-error`, `details.transient` says whether a retry may help); a page that failed after others arrived returns those with `error`. |
| `sync.tracker_status` | — | `{state, syncWarning, fieldCatalogError}` |

In the one-shot in-process CLI (`Smatchet.exe cmd ...` in a build without MCP), `sync.incremental`, `sync.full` and the `view.*` commands that sync report `triggered`, but no sync starts before the process exits: the config or views are read on a worker and the sync starts from a later UI-thread post, which a process that draws no frame never reaches.

---

### view

Registered once `ViewState` is loaded (first render frame). Returns `{id, name, jql, fields, columns}` objects
— `columns` is the ordered `[{key, width}, …]` source of truth (`"id"` or `"field:<id>"` keys); `fields` is
derived from it (same order, ids only) and kept for existing consumers.

| Command | Params | Notes |
|---|---|---|
| `view.list` | `limit?`, `offset?` | All configured views |
| `view.get` | `id` *(required)* | Single view by id |
| `view.current` | — | Currently active view |
| `view.activate` | `id` *(required)* | Switch active view + trigger sync. `{activated}`, plus `unchanged: true` when that view is active already: nothing is synced then, use `view.refresh_active` for that. Asks first on unapplied Views-editor edits, like `view.next` (`{activated: null, pendingConfirm}`) |
| `view.switcher` | — | Open the app's command palette on the saved views, picked by name (`Enter` runs `view.activate`). `{opened: true}` |
| `view.next` | — | Switch to the next view in the view list (wraps) + trigger sync. `{activated}`. Default key `Ctrl+PageDown`. With unapplied edits in the Views editor it asks "Discard changes?" instead and returns `{activated: null, pendingConfirm}` |
| `view.previous` | — | Switch to the previous view (wraps) + trigger sync. `{activated}`. Default key `Ctrl+PageUp`. Asks first on unapplied editor edits, like `view.next` |
| `view.refresh_active` | `full` (bool, default false) | Re-run the active view's query and refresh its tickets (what F5 does); `full=true` downloads every ticket again (Ctrl+Shift+R). `{triggered, full}`; `triggered` is false when the focus is about to move and no pane shows the active view: nothing runs then |
| `view.save_active` / `view.save_as_new` | — | Save the active view's unsaved query change, or open the Save as new dialog for it. Fails when there is no unsaved change. `{requested: true}` |
| `view.dashboard.new_view` / `view.dashboard.apply` | — | New view, or Apply & Sync, in the open Views dashboard. Fails when the dashboard is closed. `{requested: true}` |
| `issue.new_draft` | — | Start a new-issue draft row in the focused grid pane (what Ctrl+N does). Fails in read-only mode. `{requested: true}` |
| `view.create` | `name` *(required)*, `jql?`, `fields?` *(JSON array)*, `columns?` *(JSON array, see below)*, `triggerSync?` | Create a new view (auto-activated). Refuses a `name` over 1,024 bytes or a `jql` over 32,767. `columns` takes precedence over `fields` when both are given. Dry-run supported. |
| `view.update` | `name?`, `jql?`, `fields?` *(JSON array)*, `columns?` *(JSON array, see below)* | Edit the currently active view in place. Same limits on `name` and `jql` as `view.create`. Omitted keys preserve current value. `columns` takes precedence over `fields` when both are given; `fields` alone keeps each surviving field's position/width and appends new ones. Dry-run supported. |
| `view.set_column_order` | `order` *(required, JSON array of keys)*, `id?` | Reorder columns without touching which exist or their widths. A key not naming an existing column is reported in `ignored`, not dropped; a column omitted from `order` keeps its position, appended after the ordered ones. Defaults to the active view. Dry-run supported. |
| `view.set_column_width` | `key` *(required)*, `width` *(required, number, `<=0` resets to default)*, `id?` | Set one column's width. Defaults to the active view. Dry-run supported. |
| `left_view.list` | `limit?` *(integer; omitted, negative, non-integer or above 2147483647 returns every row, `0` returns none)* | Issues that left a view, newest first: `{rows: [{id, issueKey, summary, kind (left_view/deleted), reasonKind, reason, author, viewId, viewName, domain, browseUrl, leftAtUnixSec, listedAtUnixSec}]}`. Read-only; no tracker request. |
| `view.delete` | `id` *(required)* | Destructive (`--yes`). Refuses to delete the last remaining view. Dry-run supported. |
| `view.toggle.<id>` | `action?` | Toggle a side-bar / panel window. `action` is `show`, `hide`, or `toggle` (default), for any `<id>`. `<id>` is one of `views_dashboard`, `source_annotate`, `log`, `notifications`, `left_view_history`, `backend_audit`, `performance`, `bulk_import`, `bulk_export`, `preferences`, `mcp_server`, `scripts`. Returns `{open: bool}`. |
| `view.toggle.notifications` | `action` | Open / toggle the Notification Center (the newest-first log of every toast the app has raised). `action` is `show`, `hide`, or `toggle` (default). Returns `{open: bool}`. The bare name `notifications` survives as an alias. |

`columns` (on `view.create` / `view.update`) is a JSON array of either key strings
(`["id","field:summary"]`) or `{"key":...}` objects — it is the full REPLACEMENT column set, in
display order; widths default and `"id"` is added automatically if omitted. A bare field id
(`"summary"`, the shape `fields` takes) is read as `"field:summary"`. `view.set_column_width`
rejects a non-finite width or one above 10000 px with `ValidationError`.

```bash
# List existing views
Smatchet.exe cmd view.list --quiet

# Create a new view + trigger sync immediately
Smatchet.exe cmd view.create --name="High priority" --jql="priority=High" --triggerSync=true

# Preview a create without applying
Smatchet.exe cmd view.create --name=blockers --jql="status=Blocked" --dry-run

# Select (activate) a specific view — triggers sync from tracker
Smatchet.exe cmd view.activate --id=high_priority

# Update the currently active view's JQL
Smatchet.exe cmd view.update --jql="priority in (High, Highest)"

# Update fields (must pass as JSON array)
Smatchet.exe cmd view.update --fields='["summary","status","priority","assignee"]'

# Replace the column set + order in one call (columns wins over fields when both are given)
Smatchet.exe cmd view.update --columns='["id","field:status","field:summary"]'

# Reorder columns without changing which ones exist or their widths
Smatchet.exe cmd view.set_column_order --order='["id","field:status","field:summary"]'

# Resize one column (0 or negative resets it to the default)
Smatchet.exe cmd view.set_column_width --key=field:summary --width=320

# Delete a view (requires --yes)
Smatchet.exe cmd view.delete --id=high_priority --yes
```

---

### pane

Scripts the dockable grid panes (multi-grid-tabs). Registered once grid panes are loaded
(first render frame). All mutations route through the same request latches the pane UI uses,
applied by the host on the next frame — so a `pane.new` / `pane.close` takes effect one frame later.
A `view.create` or `view.activate` sent right after `pane.new`, `pane.reopen` or `pane.focus` applies to
the pane that is about to get the focus, and a `view.refresh_active` after that refreshes it there. A view of
another tracker than that pane's goes to the pane being left.

| Command | Params | Notes |
|---|---|---|
| `pane.list` | — | All open panes: `{id, title, backendKey, viewId, focused}` + `focusedId` |
| `pane.focus` | `id?`, `index?`, `last?` *(give exactly one)* | Focus a pane by id, by 1-based tab position, or the last one (activates its saved view). A position past the last pane fails with not-found |
| `pane.next` | — | Focus the next pane (wraps past the last) |
| `pane.prev` | — | Focus the previous pane (wraps past the first) |
| `pane.new` | — | Open a new pane duplicating the focused pane |
| `pane.duplicate` | — | Alias of `pane.new` |
| `pane.split` | `direction?` *(left/right/up/down — advisory)* | Opens a new pane; drag its tab to a window edge to split (native ImGui docking decides geometry) |
| `pane.close` | `id?` | Close a pane (focused pane when omitted). Refuses the last remaining pane |
| `pane.reopen` | — | Reopen the most recently closed pane (the last five are kept, newest first) on its backend and view, with its renamed label. Fails when none has been closed this session |
| `pane.rename` | `title` *(required)*, `id?` | Pin a custom tab label. Session-scoped override — not persisted across launch |

```bash
# List open panes
Smatchet.exe cmd pane.list --quiet

# Cycle focus to the next pane
Smatchet.exe cmd pane.next

# Open a duplicate of the focused pane
Smatchet.exe cmd pane.new

# Rename the focused pane's tab
Smatchet.exe cmd pane.rename --title="Blockers"

# Close a specific pane
Smatchet.exe cmd pane.close --id=pane-2
```

---

### tickets

Read-only queries against the active view's loaded ticket cache.

| Command | Params | Notes |
|---|---|---|
| `tickets.list_active` | `limit?`, `offset?` | Returns `{id, summary?, status?}` per item. Alias: `list_active_tickets` |
| `tickets.search_active` | `query` *(required)*, `limit?`, `offset?` | Case-insensitive substring across id + all field values. Alias: `search_active_tickets` |
| `tickets.get` | `id` *(required)* | Full field map `{id, fields:{fieldId: value, ...}}` |
| `tickets.exists` | `id` *(required)* | `{exists: bool, id}` |

---

### ticket

Mutations — all destructive (`--yes`), dry-run supported where noted.

From the palette, a palette shortcut or a script on the UI thread, a command that waits for the tracker, GitHub or an AI provider (`ticket.*` writes, `users.*`, `fields.refresh_catalog`, `attach.download_preview`, `app.check_updates`, `ai.probe`, `ai.send-once`) returns `{started:true, ...}` at once and shows its outcome as a toast. Edits, comments, worklogs and transitions are then sent one after another, in the order they were made; `ticket.create` runs beside them. The CLI and MCP wait for the result.

The audit trail names who made each write in the `caller` of its entries: `ui`, `lua`, `mcp`, `replay` for a queued write that is sent later, or `app` for a change Smatchet makes itself. Watching an issue is listed only when it is queued. What an MCP client runs with `run_lua`, or as a tool that a Lua script registered, is listed as `mcp`; a script it queues with `automation.run-script` or `automation.run-flat` is listed as `lua`. A command line that is attached to an open window, or that runs with `--spawn`, works over MCP and is listed as `mcp`. The `source` of an entry names what wrote it. For a field edit (a transition is one) and a write saved offline, that is the caller again. For a write that goes to the tracker, it is the tracker client (for example `jira_client`), and for the replay of a queued write, the replay (for example `offline_replay`). To see who made a queued write, look at the entry from when it was queued; for what a replayed create left over (a field or a file), that is the entry of the create. If the write then ran into a conflict, the value someone chose for it has no entry of its own. Entries of older versions have no `caller`. The **Backend Audit** window shows both, and its search finds them.

| Command | Params | Notes |
|---|---|---|
| `ticket.set_field` | `id`, `field`, `value` *(all required)* | Update one field. Dry-run returns `{wouldDo:{ticket, field, from, to}}`. A write saved offline returns `{queued:true, offlineId, message?}`; `message` is there when it waits until the settings hold its API key or name its tracker site again, not for the tracker. |
| `ticket.set_fields` | `id` *(required)*, `fields` *(JSON object)* | Update multiple fields in one call. Returns `{results:{<field>:{ok, error, queued?, offlineId?}}, saved, queued, failed}`; when no field was saved or queued it fails, with the same data in `error.details`. A write saved offline has the same fields as `ticket.set_field`. A null value is refused before anything is written. Dry-run supported. |
| `ticket.set_field_bulk` | `ids` *(JSON array, required, at most 500)*, `field` *(required)*, `value` or `values` *(JSON array)*, `mode?` (`replace` / `add` / `remove`) | Set one field on several tickets. Each ticket is saved or queued offline, and audited, like `ticket.set_field`; on Linear up to 50 tickets, and on Jira Cloud up to 200, go out in one request. `add` / `remove` merge into a multi-value field (labels, components, multi-select). Returns `{rows:[{id, state, message?}], saved, queued, failed, unconfirmed, skipped, jobId}`, without `jobId` when nothing was written. An `unconfirmed` ticket was sent but the answer is missing: check it after the next sync. From the palette it returns `{started:true, rowCount, jobId}` at once and saves in the background. Dry-run returns `{wouldDo:{rows:[{id, from, to, skip?}]}}`. |
| `ticket.revert_bulk` | `jobId` *(required)* | Write back the values a `ticket.set_field_bulk` job replaced. Needs `--yes`. Rows that changed since, are not loaded in the focused view, or whose previous value was not known (rich text included) are `skipped` with a reason. Rows not written stay under `jobId` to run again. Returns the same shape, with a new `jobId` when it wrote a row. Jobs live in the running app (newest 50), so the one-shot in-process CLI of a build without MCP has nothing to revert. Dry-run supported. |
| `ticket.transition` | `id`, `toStatus` *(both required)* | Change status. Dry-run supported. |
| `ticket.add_comment` | `id`, `body` *(both required)* | Post plain-text comment. Saved offline it returns the same fields as `ticket.set_field`. |
| `ticket.add_worklog` | `id`, `seconds` *(both required)*, `started?`, `comment?` | Log time. `seconds` is converted to `1h 30m` notation. Saved offline it returns the same fields as `ticket.set_field`. |
| `ticket.create` | `projectKey`, `summary` *(both required)*, `issueType?`, `offline?` | Create live (`{ok, issueKey}`) or queue offline (`{queued, offlineId, message?}`, as in `ticket.set_field`); a live create the tracker cannot be reached for is queued too. `error.details.mayHaveBeenCreated` means the tracker may have it: look before trying again. From the palette or a Lua ticket action it returns `{started:true, offline, projectKey}` at once, creates or queues in the background and shows the new key, or the error, as a toast. Dry-run supported. |

```bash
# Two-phase safe field edit
Smatchet.exe cmd ticket.set_field --id=PROJ-1 --field=priority --value=High --dry-run
Smatchet.exe cmd ticket.set_field --id=PROJ-1 --field=priority --value=High --yes

# Bulk field update
Smatchet.exe cmd ticket.set_fields --id=PROJ-1 --fields='{"priority":"High","labels":"needs-review"}' --yes

# One field on several tickets (preview, then apply)
Smatchet.exe cmd ticket.set_field_bulk --ids='["PROJ-1","PROJ-2"]' --field=labels --values='["needs-review"]' --mode=add --dry-run
Smatchet.exe cmd ticket.set_field_bulk --ids='["PROJ-1","PROJ-2"]' --field=labels --values='["needs-review"]' --mode=add --yes
# Take that job back (the jobId comes from its result)
Smatchet.exe cmd ticket.revert_bulk --jobId=1 --yes

# Queue a create for later
Smatchet.exe cmd ticket.create --projectKey=PROJ --summary="Fix auth bug" --offline=true --yes
```

---

### fields

| Command | Params | Notes |
|---|---|---|
| `fields.list_available` | `limit?`, `offset?` | Returns `{id, name, type}` per field |
| `fields.get` | `id` *(required)* | Single field metadata |
| `fields.refresh_catalog` | — | Re-fetch from backend |
| `fields.icon_for` | `field`, `value` *(both required)* | Resolve Lua icon map path/URL for a field+value |

---

### users

| Command | Params | Notes |
|---|---|---|
| `users.search` | `query` *(required)*, `limit?` | Search by display-name substring. Returns `{id, displayName, email}`. |
| `users.watchers` | `ticketId` *(required)* | List watchers for a ticket (Jira and Linear) |
| `users.votes` | `ticketId` *(required)* | `{voteCount, voters:[{id, displayName}]}` |

---

### attach

| Command | Params | Notes |
|---|---|---|
| `attach.open` | `url`, `filename` *(both required)*, `mimeType?` | Destructive (`--yes`). Downloads + opens in viewer. Returns `{opened, outcome}`; `outcome` is `viewer`, `browser` (the link was opened instead) or `folder` (a file type that is not opened directly: only its folder is shown, `opened` is `false`). A link the app will not open (not a well-formed `http`, `https` or `mailto` URL) fails with `validation-error`. |
| `attach.download_preview` | `url`, `filename` *(both required)*, `mimeType?` | Download to temp file for in-app preview. |

---

### offline

| Command | Params | Notes |
|---|---|---|
| `offline.list_pending` | `limit?`, `offset?` | Lists queued creates + field edits separately. From the palette it runs in the background and shows the totals as a toast, like the two below |
| `offline.replay_now` | — | Destructive (`--yes`). Send every change queued for every open tracker now, comments and worklogs included. Returns `{triggered, pendingCreates, pendingFieldEdits, pendingActions}`; `triggered: false` comes with `reason` (`cache-unavailable`, `no-tracker`, `read-only`, `token-withheld`, `nothing-queued`, `held-rows`, `no-frame-loop`, `tracker-offline`) and `message`. A one-shot CLI process cannot send (`no-frame-loop`): Smatchet sends the queue while it runs. Dry-run shows the counts and the same reason. |
| `offline.prune_dead` | — | Destructive (`--yes`). Delete all dead-letter items. Dry-run shows counts. |

---

### draft

| Command | Params | Notes |
|---|---|---|
| `draft.save` | `summary?`, `description?` *(at least one)* | Keep an unsent issue for the Create issue window, which shows it at once or when next opened, and says that a command saved it. Nothing is sent. Fails when the window already keeps a draft or the app keeps as many as it can: no draft this app keeps is replaced or dropped. A second running Smatchet keeps its own draft for its own Create issue window. |
| `draft.list` | `limit?`, `offset?` | Which unsent texts the app keeps: `surface`, `scope`, `textBytes`, `updatedUnixMs`. Never the texts. Some entries are notes about another one, such as `quickcreate.saved_by_command`. |

---

### config

| Command | Params | Notes |
|---|---|---|
| `config.get` | `key?` | One key or all safe keys. Never exposes credentials. |
| `config.set` | `key`, `value` *(both required)* | Persist to `smatchet_config.json`. See [Config overrides](#config-overrides). |
| `config.reload` | — | Invalidate cache; next `Load()` re-reads from disk. |
| `config.path` | — | `{userData, runtimeAssets, imGuiSettings, env:{observed:[...]}}` |

---

### perf

| Command | Params | Notes |
|---|---|---|
| `perf.snapshot` | — | Per-scope rows from the last drawn frame |
| `perf.dump` | `outPath?` | Write snapshot to JSON; returns `{file, count}` |
| `perf.reset` | — | Clear all accumulated measurements before a benchmark run |
| `perf.frame_count` | — | `{scopeCount, totalCalls}` from the last frame |
| `perf.toggle_panel` | `open?` *(bool)* | Show/hide the Performance Monitor panel. Omit to toggle. Dry-run supported. |

---

### lua

A script under `Scripts/` runs only after it is approved at its current content. Scripts that were already there when Smatchet first ran this check were approved automatically; `lua.list-script-approvals` shows them. The check is off when `lua_script_consent_enforced` is `false` in `smatchet_config.json`, or `SMATCHET_LUA_CONSENT` is `off`.

| Command | Params | Notes |
|---|---|---|
| `lua.list-script-approvals` | — | `{approved:[...], count}`: the paths of the approved scripts |
| `lua.approve-script` | `script` *(required)* | Approve a script at its current content; review it first. [Local-user-only](#local-user-only-commands-and-settings): use the command palette, or `--spawn` while no Smatchet window with MCP on is open (an open one receives the command and refuses it) |
| `lua.revoke-script` | `script` *(required)* | Take the approval back, from any source |

---

### scenario

Automated multi-frame test scenarios driven inside the render loop.

| Command | Params | Notes |
|---|---|---|
| `scenario.list` | — | Names of registered scenarios |
| `scenario.run` | `name` *(required)*, `frames?` (default 600), `outPath?` | Destructive (`--yes`). Starts scenario; result JSON written to `outPath`. Every built-in scenario is [local-user-only](#local-user-only-commands-and-settings): use the command palette, or `--spawn` while no Smatchet window with MCP on is open (an open one receives the command and refuses it). |
| `scenario.cancel` | — | Abort the active scenario. Local-user-only while a local-user-only scenario runs |

Built-in scenario: **`priority-grid-scroll`** — drives the priority grid at 8 px/frame for N frames, collecting per-scope perf timings.

```bash
# Each starts an instance of its own (close any Smatchet window with MCP on first)
Smatchet.exe cmd scenario.list --spawn
Smatchet.exe cmd scenario.run --name=priority-grid-scroll --frames=300 --yes --spawn
```

---

### debug

| Command | Params | Notes |
|---|---|---|
| `debug.log` | `message` *(required)*, `level?` (trace/debug/info/warn/error) | Emit a Logger entry from the agent. Useful as breadcrumbs. |
| `debug.log_tail` | `lines?` (1–300, default 100), `minLevel?` (trace/debug/info/warn/error), `contains?` | `{lines:[{tsMonotonic,level,message}], returned, totalMatched, ringSize, truncated}`. `tsMonotonic` is seconds since process start (monotonic), not wall clock. Reads the in-memory log ring (last 1000 entries), oldest-first, already redacted. Filtering runs **before** the tail, so `--lines=10 --contains=sync` returns the 10 most recent sync entries. |
| `debug.lua_eval` | `code` *(required)* | Destructive (`--yes`) and [local-user-only](#local-user-only-commands-and-settings). Evaluate a Lua snippet; returns `{result}`. From the command line it needs `--spawn` and `mcpAllowLuaExecution` turned on, because the CLI reaches the spawned instance over MCP. |
| `debug.lua_log_test` | `code` *(required)* | Destructive (`--yes`) and local-user-only. Run a Lua snippet and return what reached the log and error sinks. Same rules as `debug.lua_eval`. |
| `debug.mcp_status` | — | `{mcpEnabled, hasClientActivity, lastActivityMsAgo, activityLog:[...]}` |
| `debug.thread_dump` | — | `{hardwareConcurrency, note, selfDumpAvailable}`. No inline stacks — use `debug.dump_self` for those. |
| `debug.dump_self` | — | `{wrote, available, path}`, or `{wrote:false, available:false, reason}` where no writer exists (Unreal/DX12, Android). Writes `<userData>agent-dumps/ondemand-<epochMs>-<pid>.dmp` with every thread's stack; triage with `bash agent-layer/agents/scripts/core/dump-triage.sh <path>`. Supports `--dry-run`. |

**Lua over MCP.** `debug.lua_eval` and `debug.lua_log_test` run Lua the caller sends, so over MCP they obey the same setting as the `run_lua` tool: **Preferences → Connections → MCP server → Allow MCP run_lua tool (dangerous)**, or `mcpAllowLuaExecution` with a restart. While it is off they return `HandlerError`, confirmed or not, and `tools/list` leaves them out. The CLI hands a command to the running app, or to the instance `--spawn` starts, over MCP, so the setting of that instance applies to it. The command palette and Lua scripts do not depend on it.

**Diagnosing a hang.** `debug.log_tail`, `debug.dump_self`, `debug.log` and `debug.mcp_status` run inline on the calling thread, so they still answer while the UI thread is wedged. `debug.dock.dump`, `debug.dock.reset`, `debug.window.resize`, `debug.window.screenshot`, `debug.grid.edit-burst` and `debug.lua_eval` marshal to the UI thread and will block indefinitely — do not reach for them first when the app is unresponsive.

---

## Local-user-only commands and settings

Some actions are reserved for the person at the keyboard. An MCP client or a Lua script that asks for one gets `{"ok":false,"error":{"code":"forbidden",...}}` (exit code **5**), and no flag or confirmation changes that. (Two refusals come before it: `confirm-required` for a destructive command without a confirmation, and `handler-error` for `debug.lua_eval` / `debug.lua_log_test` while `mcpAllowLuaExecution` is off.) This is what stops an AI agent that has been steered by text it read from widening its own access or pointing Smatchet, and its credentials, at another server.

A command line **attached to an open window** talks to that window over MCP, so it is refused as well: the window cannot tell your shell from an agent's. Run these with `--spawn` (a private instance your command line starts), or use the window itself (Preferences, the command palette).

| Reserved | What |
|---|---|
| Commands | `debug.lua_eval`, `debug.lua_log_test`, `debug.crash`, `debug.grid.edit-burst`, `lua.approve-script`, `ai.probe`, `ai.send-once` |
| `scenario.run`, `ui_test.run`, `scenario.cancel` | Starting a scenario or the UI tests, and cancelling such a run. A scenario drives the window, settings and data as a test does, so each one is reserved unless its code says otherwise; none of the built-in ones does. All three stay in the MCP tool list; the first two answer `forbidden`, and `scenario.cancel` does while such a run is active, and so does starting any scenario over it |
| `bug.report` | Filing a report without showing the dialog |
| `app.set_readonly` | Turning read-only mode **off** (turning it on is open to every caller) |
| `config.set` | `domain`, `email`, `trackerType`, `planeUrl`, `planeWorkspaceSlug`, `mcpPort` (any value); turning **on** `mcpEnabled`, `mcpAllowRemote`, `mcpAllowLuaExecution`, `logTrackerHttpBodies`; turning **off** `readOnlyMode`. A `--dry-run` of one of these is refused the same way |

The commands in the first row are also left out of the MCP tool list.

`debug.lua_eval` and `debug.lua_log_test` need `mcpAllowLuaExecution` turned on as well as `--spawn`. The settings that decide where the tracker token goes (`domain`, `planeUrl`, `trackerType`) also need `--yes`.

```bash
Smatchet.exe cmd config.set --key=mcpPort --value=8765 --spawn --yes
```

## Config overrides

`config.set` writes to `smatchet_config.json` and, in a running app, also updates the settings the UI holds in memory, so the change applies at once and the UI's next settings save keeps it. A key that a `SMATCHET_*` environment variable overrides keeps the variable's value for that run. Values from environment variables and from command-line options such as `--mcp-port` are never written to the file: when the app saves its settings, such a key keeps the value the file has, unless you change it in the app during the run.

Keys marked *restart required* are only written to the file. The running app keeps using the old value until it restarts, and its settings saves leave the new value in the file; `config.get` reports the new value. Preferences shows these settings at their running value. Editing one there before the restart keeps what Preferences shows and drops the value `config.set` wrote, once that save reaches the file: an MCP setting counts on its own (changing only the port keeps a pending `mcpAllowLuaExecution`), while an edit of the tracker connection (site, login, type) counts for all of its keys, so new credentials never go to a site `config.set` left pending. A setting Preferences saves without an edit keeps the value `config.set` wrote.

### Allowlisted keys

Keys that require a plugin or app restart to take effect are noted.

| Key | Type | Default | Notes |
|---|---|---|---|
| `logMinLevel` | string | `info` | `trace`/`debug`/`info`/`warn`/`error`. Applies to the open window at once, so it needs confirmation from the CLI (`--yes`), MCP (`"__confirm": true` in the arguments) or Lua (`__confirm = true`) |
| `logTrackerHttpBodies` | bool | `false` | Log truncated HTTP bodies at Trace. Applies to the open window at once. Turning it on is [local-user-only](#local-user-only-commands-and-settings) and needs `--yes`; turning it off needs confirmation from the CLI (`--yes`), MCP (`"__confirm": true` in the arguments) or Lua (`__confirm = true`) |
| `readOnlyMode` | bool | `false` | Disable all tracker mutations. Applies to the open window at once. Turning it on needs confirmation from the CLI (`--yes`), MCP (`"__confirm": true` in the arguments) or Lua (`__confirm = true`), like `app.set_readonly`; turning it off is [local-user-only](#local-user-only-commands-and-settings) |
| `enableFieldOverflowTooltips` | bool | `true` | Show overflow tooltips on hover |
| `bareDurationIsHours` | bool | `false` | A duration typed or pasted without a unit is hours instead of minutes (Preferences > Editing > Time estimates). Applies to the open window at once |
| `showPerformance` | bool | `false` | Show Performance Monitor panel |
| `showLogWindow` | bool | `false` | Show Runtime Log panel |
| `jqlQuery` | string | `assignee=currentUser()` | JQL for a sync without a view. A running window syncs the query of its active view instead, and its settings saves keep the value written here |
| `domain` | string | — | First Jira instance origin/URL *(restart required, [local-user-only](#local-user-only-commands-and-settings))*. Decides where the stored token goes (see [Changing the tracker site](#changing-the-tracker-site)), so the command line also needs `--yes`. Extra Jira sites live in `jira_backends`; `active_jira_domain` selects which origin Views - Jira talks to. |
| `email` | string | — | Tracker email *(restart required, local-user-only)* |
| `trackerType` | string | `Jira` | `Jira`, `Plane`, `GitHub`, or `Linear` *(restart required, local-user-only)*. Decides which tracker gets `SMATCHET_TRACKER_TOKEN`, so the command line also needs `--yes` |
| `planeUrl` | string | — | Plane API origin with its scheme, such as `https://api.plane.so` *(restart required, local-user-only)*. Without a scheme it is called over `https://`, unless it is this machine, and counts as another site. Decides where the stored API key goes (see [Changing the tracker site](#changing-the-tracker-site)), so the command line also needs `--yes` |
| `planeWorkspaceSlug` | string | — | Plane workspace slug *(restart required, local-user-only)* |
| `mcpEnabled` | bool | `false` | Start MCP plugin *(restart required)*. Turning it on is local-user-only |
| `mcpPort` | int | `42360` | MCP listen port *(restart required, local-user-only)* |
| `mcpAllowRemote` | bool | `false` | Bind all interfaces *(restart required)*. Turning it on is local-user-only and needs `--yes`; turning it off is open to every caller |
| `mcpAllowLuaExecution` | bool | `false` | Allow `run_lua` over MCP, and `debug.lua_eval` / `debug.lua_log_test` from a `--spawn` command line *(restart required)*. Turning it on is local-user-only and needs `--yes`; turning it off is open to every caller |
| `vsync` | bool | `true` | Vertical sync, applied immediately to a running instance. Accepts only a boolean: `true`, `false`, `on`, `off`, `1` or `0`; anything else is refused with a validation error and nothing is written (the same rule as every boolean key) |

#### Changing the tracker site

The app remembers which site (scheme, host and port) each stored Jira token and Plane API key was saved for. If `domain` or `planeUrl` names another site at the next start, the token is not sent there: the app starts without it and logs a warning. Enter the token again in **Preferences → Tracker** to use it with the new site. It stays in the file until then, so setting the old site back restores it at the next start. A token from `SMATCHET_TRACKER_TOKEN` is always used as given, and a stored token is sent to the site `SMATCHET_TRACKER_BASE_URL` names. Queued offline changes wait until the token is entered. Extra Jira sites (`jira_backends`) keep their own tokens, since `config.set` cannot change those sites; an extra site without a token of its own uses the first site's, so it goes without one too. If you edit the config file by hand to change both the site and the token, also delete `token_site` (Jira) or `plane_api_key_site` (Plane), or the new token is left unused. A token saved by an older version has no recorded site; it gets one the next time the app saves its settings, or when `config.set` changes the site.

**Credentials are not in this table** — pass them via environment variables (see below).

**Only Jira and Plane have per-backend `config.set` keys.** GitHub (`github_owner`, `github_repo`, `github_base_url`) and Linear (`linear_team_key`, `linear_team_id`, `linear_base_url`, `linear_workspace_url`) settings are edited in **Preferences → Tracker** or directly in `smatchet_config.json`; `trackerType` plus the shared `SMATCHET_TRACKER_*` env vars below still route to whichever backend is active.

> **Project is now per-operation.** Pass `--projectKey` on `ticket.create` (already required); for views and grids, the project is inferred from the view's JQL or chosen via the in-app picker. The legacy `config set project_key …` / `config set plane_project_id …` commands were removed in this release. `config.get_all` still returns `projectKey = ""` / `planeProjectId = ""` for one release so existing scripts don't break on the field access.

```bash
# Change the JQL filter, then trigger a sync
Smatchet.exe cmd config.set --key=jqlQuery --value="project=BLOOP AND status != Done"
Smatchet.exe cmd sync.incremental --yes

# Preview a change without applying
Smatchet.exe cmd config.set --key=mcpPort --value=8765 --dry-run --spawn
Smatchet.exe cmd config.set --key=domain --value=acme.atlassian.net --yes --spawn
```

---

## Environment variables

Applied by the app at startup. All are stable API — renaming is a breaking change.

**Precedence**: explicit CLI flag > env var > config file > built-in default.

| Variable | Maps to | Notes |
|---|---|---|
| `SMATCHET_TRACKER_TOKEN` | `cfg.ApiToken` (Jira) / `cfg.PlaneApiKey` (Plane) / `cfg.GitHubPat` (GitHub) / `cfg.LinearApiKey` (Linear) | Never pass as argv — always use env |
| `SMATCHET_TRACKER_BASE_URL` | `cfg.Domain` (Jira) / `cfg.PlaneUrl` (Plane) / `cfg.GitHubBaseUrl` (GitHub) / `cfg.LinearBaseUrl` (Linear) | Tracker origin URL, **except Linear** — that one is the full GraphQL POST endpoint (`https://api.linear.app/graphql`), used verbatim with no path appended, so an origin-only value fails. Routed by `trackerType` (case-insensitive). For Jira this overrides the **first** instance only; extra `jira_backends` rows are unchanged. |
| `SMATCHET_LOG_LEVEL` | `cfg.LogMinLevel` | `trace`/`debug`/`info`/`warn`/`error` |
| `SMATCHET_USER_DATA` | `ConfigManager::GetUserDataDirectory()` | Applied before first `Load()`; redirects config, DB, views, recents. Beats both the platform profile and portable mode, and an older cache found elsewhere is not imported |
| `SMATCHET_MCP_PORT` | `cfg.McpPort` | Override MCP listen port |
| `SMATCHET_MCP_ALLOW_REMOTE` | `cfg.McpAllowRemote` | `true`/`1` to bind all interfaces |
| `SMATCHET_DB_PATH` | `cfg.DbPath` | Override SQLite database path |
| `SMATCHET_BACKEND_TYPE` / `SMATCHET_TRACKER_TYPE` | `cfg.TrackerType` | `Jira`, `Plane`, `GitHub`, or `Linear` |
| `SMATCHET_MCP_HOST` | CLI endpoint discovery only | Override host for CLI → app connection |
| `SMATCHET_SPAWN_TIMEOUT_MS` | CLI `--timeout` default | `0` = no cap (default) |
| `SMATCHET_UPDATE_CHECK` | `cfg.UpdateCheckEnabled` | `0`/`false` turns the startup update check off |
| `SMATCHET_MERGE_WATCH_NOTIFY` | Developer notification listener | `1`/`true`/`yes`/`on` starts the merge-watcher toast listener on `127.0.0.1:7679`. Off when unset |

Some variables switch a safeguard off and should not be set on a machine in normal use: `SMATCHET_MCP_ALLOW_REMOTE`, `SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK`, `SMATCHET_LUA_CONSENT` and `SMATCHET_UPDATE_ALLOW_UNSIGNED`. The [deployment guide](../security/ENTERPRISE_DEPLOYMENT.md#environment-variables-to-control) lists what each does.

`config.path` lists which `SMATCHET_*` vars were observed at startup (token values redacted as `***`):

```bash
Smatchet.exe cmd config.path --pretty
```

---

## Composability examples

```bash
# Search active tickets then fetch full detail for each
Smatchet.exe cmd tickets.search_active --query=auth --quiet \
  | xargs -I{} Smatchet.exe cmd tickets.get --id={}

# Pre-check output size before pulling into agent context
Smatchet.exe cmd tickets.list_active --limit=500 --tokens
# stderr: {"tokens_estimate":12450,"bytes":49800}

# Pipe command names into help
Smatchet.exe cmd commands.list --category=perf --quiet \
  | xargs -I{} Smatchet.exe cmd commands.help --name={}

# Machine-readable discovery — count all commands
Smatchet.exe cmd commands.list | jq '.data.total'

# Filter by category
Smatchet.exe cmd commands.list | jq '.data.items[] | select(.category=="tickets") | .name'

# Paginate through all tickets
Smatchet.exe cmd tickets.list_active --limit=50 --offset=0 --quiet
Smatchet.exe cmd tickets.list_active --limit=50 --offset=50 --quiet
```

---

## Perf workflow

Measure UI performance without a human driver.

```bash
# 1. Instrument hot paths (add SMATCHET_UI_PERF_SCOPE("perf_temp:...") markers)
# 2. Build
cmake --build --preset ninja-iter-msvc --target SmatchetStandalone

# 3. Run the scenario in an instance of its own (close any Smatchet window with MCP on first) and keep the result
Smatchet.exe cmd scenario.run --name=priority-grid-scroll --frames=600 --yes --spawn > perf-before.json

# Sort by dominant scope
jq '.data.rows | sort_by(-.lastTotalMs) | .[0:5]' perf-before.json

# After the fix: remove the perf_temp: markers, build, run step 3 again into perf-after.json, and check that it has rows
# and that none of them is such a marker
jq '.data.rows | {rows: length, temp: map(select(.name | startswith("perf_temp:"))) | length}' perf-after.json   # → "temp": 0
```

See [`docs/guides/perf-workflow.md`](perf-workflow.md) for the full profiling methodology.

---

## See also

- [MCP Guide](mcp.md) — using Smatchet as an MCP server for AI agents
- [Lua Scripting Guide](lua.md) — `commands.invoke()` from Lua
- [Build Guide](../../BUILD.md) — building the standalone executable
