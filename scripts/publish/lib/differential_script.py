"""differential_script.py -- what release gate R5 sends to both builds (scripts/publish/differential-run.py).

The driver reads the CANDIDATE's own command list and sends, for each command it lists, the
steps this file gives for it. A command the candidate lists that is named nowhere here is not
called and FAILS the run, and a bats case compares this file with tests/contracts/commands.snap
and lua-api.snap, so the pull request that adds a command or a Lua binding has to classify it.

Every command is in exactly one of three places:

  SWEEP      steps for the `reads` or the `interface` session, sent in command-name order
  SEQUENCES  steps whose order matters (the writes, the queue, the pane and view life cycle)
  EXCLUDED   never sent, with the reason

A step is {"command", "arguments", "class", "expect", ...}:

  class   call         sent and compared value by value
          dry-run      sent with __dry_run
          unconfirmed  a destructive command sent WITHOUT __confirm: it must be refused, and is
                       sent only to a build that lists the command as destructive
          shape        sent; the answer is compared by keys and JSON types (timings, process facts)
          listing      sent; the answer is not compared as an answer because the surface stream
                       compares the same list entry by entry
  expect  what the step must come to in the candidate: "ok", or an error code such as
          "confirm-required". Two builds that fail a step in the same way would compare equal
          while the command never ran, so a candidate step that comes to anything else fails
          the run.

An argument {"$from": <command>, "path": [...]} is taken from that build's latest answer to
<command> in the same session (an id the build chose).

Tracker data is the stand-in's (scripts/publish/lib/recording_jira.py): project UPG, issues
UPG-1 to UPG-3. Nothing here names a real tracker, account or token.
"""

import re
import urllib.parse

PROJECT = "UPG"
FIRST, SECOND = "UPG-1", "UPG-2"
VIEW_NAME = "Differential view"
VIEW_JQL = "project = %s ORDER BY created DESC" % PROJECT
QUEUED_SUMMARIES = ("Differential queued create one", "Differential queued create two \u2014 \u00e9\u00f1\u00fc \u65e5\u672c")
NO_SUCH_SCRIPT = "differential-no-such-script.lua"
NO_UNSAVED_QUERY = "has no unsaved query change"

GITHUB_PROJECT = "fixture/differential"
GITHUB_FIRST, GITHUB_SECOND = GITHUB_PROJECT + "#1", GITHUB_PROJECT + "#2"
PLANE_PROJECT = "DIF"
PLANE_FIRST, PLANE_SECOND = "DIF-1", "DIF-2"
LINEAR_PROJECT = "DIF"
LINEAR_FIRST, LINEAR_SECOND = "DIF-1", "DIF-2"

SESSIONS = ("setup", "reads", "writes", "queue", "replay", "interface")
# The second set, against lib/differential_github.py, on a profile of its own. Only what goes through the tracker
# client: the interface, the endpoint, the command line and the pictures do not depend on it.
GITHUB_SESSIONS = ("github-reads", "github-writes", "github-queue", "github-replay")
# The third, against lib/differential_plane.py, on another profile of its own.
PLANE_SESSIONS = ("plane-reads", "plane-writes", "plane-queue", "plane-replay")
# The fourth, against lib/differential_linear.py, likewise.
LINEAR_SESSIONS = ("linear-reads", "linear-writes", "linear-queue", "linear-replay")
OWN_PROFILE_SESSIONS = GITHUB_SESSIONS + PLANE_SESSIONS + LINEAR_SESSIONS


def step(command, arguments=None, cls="call", expect="ok", confirm=False, settle=False, note="", shape=False, lead=(),
         timings=(), timed_flags=(), refusal="", uncovered=""):
    """`shape`: the answer is compared by its keys and types (it holds a process id or a path of the run).
    `timings`: the members of the answer that are measured durations, compared by type; the rest stays exact.
    `timed_flags`: its members that say whether such a duration met a target, compared by type too.
    `lead`: steps sent first when this one is sent on its own, to a build whose predecessor lacks the command.
    `refusal`: text the refusal's message must hold, for a step that can only be driven to a refusal; any other
    refusal fails the step. `uncovered`: what of the command no step reaches, printed with every report."""
    assert cls in ("call", "dry-run", "unconfirmed", "shape", "listing"), cls
    if cls == "unconfirmed":
        assert expect == "ok" and not confirm
        expect = "confirm-required"
    assert not refusal or (expect != "ok" and uncovered), command
    return {"command": command, "arguments": dict(arguments or {}), "class": cls, "expect": expect,
            "confirm": bool(confirm), "settle": bool(settle), "note": note, "shape": bool(shape or cls == "shape"),
            "lead": list(lead), "timings": list(timings), "timed_flags": list(timed_flags),
            "refusal": refusal, "uncovered": uncovered}


def lua(code, expect="ok", note=""):
    """A Lua snippet on the build's main Lua state, through debug.lua_eval."""
    return step("debug.lua_eval", {"code": code}, expect=expect, confirm=True, settle=True, note=note)


def _from(command, *path):
    return {"$from": command, "path": list(path)}


def _reads(*steps):
    return {"session": "reads", "steps": list(steps)}


def _interface(*steps):
    return {"session": "interface", "steps": list(steps)}


# --------------------------------------------------------------------------- commands never sent

EXCLUDED = {
    "app.check_updates": "asks github.com for the latest release: a real network service, and its answer changes with every release",
    "attach.download_preview": "downloads a URL and opens a preview window; the stand-in serves no attachment",
    "automation.run-script": "needs a selection in the grid, which no command makes; the Lua bindings are driven through debug.lua_eval",
    "debug.lua_log_test": "evaluates Lua only to write log lines; logs are not compared",
    "fields.refresh_catalog": "v0.7.0 and older replace the field list while the window draws from it, and die of every "
                              "third to fifth refresh (fixed by #2375); each build still reads the catalog at its start",
    "ai.probe": "contacts the configured AI provider",
    "ai.send-once": "contacts the configured AI provider",
    "whisper.download-model": "downloads a speech model from the network",
    "whisper.transcribe-once": "records from a microphone",
    "whisper.simulate-press": "starts a microphone recording",
    "whisper.simulate-release": "ends a microphone recording and sends it for transcription",
}

# --------------------------------------------------------------------------- the two sweeps

_TOGGLES = ("backend_audit", "bulk_export", "bulk_import", "left_view_history", "log", "notifications", "performance",
            "plan_doc_viewer", "preferences", "source_annotate", "views_dashboard", "mcp_server", "scripts")

SWEEP = {
    # ---- reads: nothing below changes the profile or the tracker
    "app.version": _reads(step("app.version")),
    "app.quit": _reads(step("app.quit", cls="unconfirmed", note="every session also ends with a confirmed app.quit")),
    "app.set_readonly": _reads(step("app.set_readonly", {"on": True}, cls="dry-run")),
    "attach.open": _reads(step("attach.open", {"url": "http://127.0.0.1:9/none.txt", "filename": "none.txt"},
                               cls="unconfirmed", note="confirmed, it opens another program")),
    "automation.list-globals": _reads(step("automation.list-globals")),
    "bug.report": _reads(step("bug.report", {"description": "differential run"}, cls="dry-run",
                              note="executed, it files an issue on github.com")),
    "cache.recreate": _reads(step("cache.recreate", cls="unconfirmed"), step("cache.recreate", cls="dry-run")),
    "commands.help": _reads(step("commands.help", {"name": "tickets.get"}),
                            step("commands.help", {"name": "differential.no-such-command"}, expect="not-found")),
    "commands.list": _reads(step("commands.list", {"full": True, "limit": 500}, cls="listing")),
    "commands.recents": _reads(step("commands.recents")),
    "commands.search": _reads(step("commands.search", {"query": "ticket"})),
    "config.get": _reads(step("config.get"), step("config.get", {"key": "trackerType"})),
    "config.path": _reads(step("config.path")),
    "config.reload": _reads(step("config.reload")),
    "debug.crash": _reads(step("debug.crash", cls="unconfirmed"), step("debug.crash", cls="dry-run")),
    "debug.dock.dump": _reads(step("debug.dock.dump", cls="shape")),
    "debug.dump_self": _reads(step("debug.dump_self", cls="dry-run", shape=True,
                                   note="executed, it writes a minidump of the process; the dry run names the file "
                                        "it would write, with the process id")),
    "debug.log": _reads(step("debug.log", {"message": "differential run"})),
    "debug.log_tail": _reads(step("debug.log_tail", {"lines": 5}, cls="shape")),
    "debug.mcp_status": _reads(step("debug.mcp_status", cls="shape")),
    "debug.thread_dump": _reads(step("debug.thread_dump", cls="shape")),
    "fields.get": _reads(step("fields.get", {"id": "summary"})),
    "fields.icon_for": _reads(step("fields.icon_for", {"field": "status", "value": "Done"})),
    "fields.list_available": _reads(step("fields.list_available")),
    "left_view.list": _reads(step("left_view.list")),
    "lua.list-script-approvals": _reads(step("lua.list-script-approvals")),
    "offline.prune_dead": _reads(step("offline.prune_dead", cls="unconfirmed"), step("offline.prune_dead", cls="dry-run")),
    "offline.replay_now": _reads(step("offline.replay_now", cls="unconfirmed"), step("offline.replay_now", cls="dry-run")),
    "pane.list": _reads(step("pane.list")),
    "perf.frame_count": _reads(step("perf.frame_count", cls="shape")),
    "perf.memory": _reads(step("perf.memory", cls="shape")),
    "perf.snapshot": _reads(step("perf.snapshot", cls="shape")),
    "scenario.cancel": _reads(step("scenario.cancel")),
    "scenario.list": _reads(step("scenario.list", cls="listing")),
    "scenario.run": _reads(step("scenario.run", {"name": "idle"}, cls="unconfirmed"),
                           step("scenario.run", {"name": "idle"}, cls="dry-run",
                                note="the seven screenshot scenarios are run from the command line")),
    "sync.refresh_local": _reads(step("sync.refresh_local", settle=True)),
    "sync.stats": _reads(step("sync.stats", cls="shape")),
    "sync.tracker_status": _reads(step("sync.tracker_status")),
    "tickets.exists": _reads(step("tickets.exists", {"id": FIRST}), step("tickets.exists", {"id": "UPG-999"})),
    "tickets.get": _reads(step("tickets.get", {"id": FIRST}), step("tickets.get", cls="call", expect="missing-required-arg")),
    "tickets.list_active": _reads(step("tickets.list_active", {"limit": 200})),
    "tickets.monitor": _reads(step("tickets.monitor", cls="dry-run")),
    "tickets.search_active": _reads(step("tickets.search_active", {"query": "issue"})),
    "ui_test.run": _reads(step("ui_test.run", cls="dry-run", note="the UI test engine is not compiled into a shipped build")),
    "users.search": _reads(step("users.search", {"query": "fixture"})),
    "users.votes": _reads(step("users.votes", {"ticketId": FIRST})),
    "users.watchers": _reads(step("users.watchers", {"ticketId": FIRST})),
    "view.current": _reads(step("view.current")),
    "view.get": _reads(step("view.get", {"id": _from("view.current", "id")})),
    "view.list": _reads(step("view.list", {"limit": 200})),
    "ai.list-models": _reads(step("ai.list-models")),
    "ai.validate-prefs": _reads(step("ai.validate-prefs")),
    "ai.dump-request": _reads(step("ai.dump-request", {"provider": "openai", "prompt": "differential run"}, cls="shape",
                                   note="builds the request it would send, and sends nothing")),
    "whisper.cancel-download": _reads(step("whisper.cancel-download", note="no download is running; it says so")),
    "whisper.status": _reads(step("whisper.status", cls="shape")),
    "whisper.model-progress": _reads(step("whisper.model-progress", cls="shape")),

    # ---- interface: each changes what the window shows; the driver reads pane.list and view.current after each
    "app.about.open": _interface(step("app.about.open")),
    "app.bug_report.open": _interface(step("app.bug_report.open")),
    "app.dock_debug.toggle": _interface(step("app.dock_debug.toggle"), step("app.dock_debug.toggle")),
    "app.fullscreen.toggle": _interface(step("app.fullscreen.toggle"), step("app.fullscreen.toggle")),
    "app.shortcuts.open": _interface(step("app.shortcuts.open")),
    "automation.reload-hooks": _interface(step("automation.reload-hooks")),
    "automation.run-flat": _interface(step("automation.run-flat", {"script": NO_SUCH_SCRIPT},
                                           note="queues the script; a script that is not there ends in the log")),
    "debug.dock.reset": _interface(step("debug.dock.reset", cls="unconfirmed"), step("debug.dock.reset", confirm=True)),
    "debug.window.resize": _interface(step("debug.window.resize", {"width": 1280, "height": 800})),
    "grid.clear_selection": _interface(step("grid.clear_selection")),
    # A column is named by its key, as view.set_column_order names it: "id" or "field:<id>".
    "grid.column.move_left": _interface(step("grid.column.move_left", {"column": "field:status"})),
    "grid.column.move_right": _interface(step("grid.column.move_right", {"column": "field:status"})),
    "grid.column.narrow": _interface(step("grid.column.narrow", {"column": "field:summary"})),
    "grid.column.widen": _interface(step("grid.column.widen", {"column": "field:summary"})),
    "grid.search.add_filter": _interface(step("grid.search.add_filter")),
    "grid.search.focus": _interface(step("grid.search.focus")),
    "grid.sort.edit": _interface(step("grid.sort.edit")),
    "issue.new_draft": _interface(step("issue.new_draft")),
    "issue.quick_create.open": _interface(step("issue.quick_create.open")),
    "lua.approve-script": _interface(step("lua.approve-script", {"script": NO_SUCH_SCRIPT}, expect="validation-error")),
    "lua.revoke-script": _interface(step("lua.revoke-script", {"script": NO_SUCH_SCRIPT})),
    "perf.dump": _interface(step("perf.dump", cls="shape")),
    "perf.reset": _interface(step("perf.reset")),
    "perf.toggle_panel": _interface(step("perf.toggle_panel", {"open": True}), step("perf.toggle_panel", {"open": False})),
    "preferences.search.focus": _interface(step("preferences.search.focus")),
    "ui.list.move_down": _interface(step("ui.list.move_down")),
    "ui.list.move_up": _interface(step("ui.list.move_up")),
    "ui.list.remove": _interface(step("ui.list.remove")),
    "ui.mode": _interface(step("ui.mode")),
    "ui.open_view": _interface(step("ui.open_view")),
    "ui.splitter.grow": _interface(step("ui.splitter.grow")),
    "ui.splitter.shrink": _interface(step("ui.splitter.shrink")),
    "ui.table.column_grow": _interface(step("ui.table.column_grow")),
    "ui.table.column_shrink": _interface(step("ui.table.column_shrink")),
    "ui.zoom.in": _interface(step("ui.zoom.in")),
    "ui.zoom.out": _interface(step("ui.zoom.out")),
    "ui.zoom.reset": _interface(step("ui.zoom.reset")),
    "view.dashboard.apply": _interface(step("view.dashboard.apply")),
    "view.dashboard.new_view": _interface(step("view.dashboard.new_view")),
    "view.next": _interface(step("view.next", settle=True)),
    "view.panel.bottom": _interface(step("view.panel.bottom")),
    "view.panel.grow": _interface(step("view.panel.grow", {"panel": "bottom"})),
    "view.panel.shrink": _interface(step("view.panel.shrink", {"panel": "bottom"})),
    "view.previous": _interface(step("view.previous", settle=True)),
    # Both act on a query typed into the grid and not saved yet. No command types one, so what is driven is the refusal.
    "view.save_active": _interface(step("view.save_active", expect="handler-error", refusal=NO_UNSAVED_QUERY,
                                        uncovered="the saving path is not covered")),
    "view.save_as_new": _interface(step("view.save_as_new", expect="handler-error", refusal=NO_UNSAVED_QUERY,
                                        uncovered="the saving path is not covered")),
    "view.sidebar.primary": _interface(step("view.sidebar.primary")),
    "view.sidebar.secondary": _interface(step("view.sidebar.secondary")),
    "view.switcher": _interface(step("view.switcher")),
    "view.assistant": _interface(step("view.assistant")),
}
SWEEP.update({"view.toggle.%s" % name: _interface(step("view.toggle.%s" % name)) for name in _TOGGLES})

# --------------------------------------------------------------------------- steps whose order matters

_BULK = {"ids": [FIRST, SECOND], "field": "summary", "value": "Differential bulk edit"}

SEQUENCES = {
    # The tracker keys need a restart, so this session only sets them and quits (as release gate R3 does).
    "setup": [
        step("config.set", {"key": "readOnlyMode", "value": "false"}, confirm=True),
        step("config.set", {"key": "trackerType", "value": "Jira"}, confirm=True),
        step("config.set", {"key": "domain", "value": {"$tracker": "url"}}, confirm=True),
        step("config.set", {"key": "email", "value": "fixture@example.invalid"}, confirm=True),
        step("config.set", {"key": "logMinLevel", "value": "debug"}, confirm=True),
        step("config.set", {"key": "logMinLevel", "value": "info"}, cls="dry-run"),
        step("config.set", {"key": "differentialNoSuchKey", "value": "1"}, confirm=True, expect="validation-error"),
    ],
    # After the reads sweep, still changing nothing a later session reads: the syncs, and the Lua bindings.
    "reads": [
        step("sync.incremental", cls="dry-run"),
        # sync.full is sent as a dry run only: v0.7.0 and older list it as destructive, and confirmed it
        # recreates the cache database from the endpoint's thread.
        step("sync.full", cls="dry-run"),
        step("sync.incremental", settle=True),
        step("sync.fetch_active_view", settle=True),
        step("view.refresh_active", settle=True),
        step("ticket.create", {"projectKey": PROJECT, "summary": "Differential dry run"}, cls="dry-run"),
        step("ticket.create", {"projectKey": PROJECT, "summary": "Differential unconfirmed"}, cls="unconfirmed"),
        step("ticket.set_field", {"id": FIRST, "field": "summary", "value": "Differential dry run"}, cls="dry-run"),
        step("ticket.set_fields", {"id": FIRST, "fields": {"summary": "Differential dry run"}}, cls="dry-run"),
        step("ticket.set_field_bulk", _BULK, cls="dry-run"),
        step("ticket.transition", {"id": FIRST, "toStatus": "In Progress"}, cls="dry-run"),
        step("ticket.add_comment", {"id": FIRST, "body": "Differential unconfirmed"}, cls="unconfirmed"),
        step("ticket.add_worklog", {"id": FIRST, "seconds": 60}, cls="unconfirmed"),
        step("view.create", {"name": "Differential dry run"}, cls="dry-run"),
        step("view.update", {"name": "Differential dry run"}, cls="dry-run"),
        step("view.delete", {"id": _from("view.current", "id")}, cls="dry-run", expect="handler-error",
             note="the only view: the refusal comes before the dry run"),
        step("view.set_column_order", {"order": ["field:summary", "field:status"]}, cls="dry-run"),
        step("view.set_column_width", {"key": "id", "width": 240}, cls="dry-run"),
        lua("return tracker.get_type()"),
        lua("local list = smatchet.get_active_tickets() local ids = {} for i, t in ipairs(list) do ids[#ids + 1] = t.id end "
            "table.sort(ids) return table.concat(ids, ',')"),
        lua("local t, err = smatchet.get_ticket('%s') if not t then error('get_ticket: ' .. tostring(err)) end "
            "return t.id .. '|' .. tostring(t:get_field('summary'))" % FIRST),
        lua("local t, err = smatchet.get_ticket('UPG-999') return tostring(t) .. '|' .. tostring(err)"),
        lua("local v = decode_json('{\"a\":[1,2,3]}') return v.a[2]"),
        lua("local v, err = decode_json('not json') return tostring(v) .. '|' .. type(err)"),
        lua("log_info('differential run') return 'logged'"),
        lua("local r = commands.invoke('view.current', {}) return type(r) .. '|' .. tostring(r.ok)"),
        lua("return type(os.time()) .. '|' .. type(os.clock()) .. '|' .. type(os.date()) .. '|' .. tostring(os.difftime(5, 3))"),
        lua("ui.register_global_action('Differential action', 'differential_action') return 'registered'"),
        lua("ui.register_ticket_action('Differential ticket action', 'differential_ticket_action') return 'registered'"),
        lua("ui.register_window('Differential window', function() end) ui.invalidate_window('Differential window') "
            "ui.unregister_window('Differential window') return 'done'"),
        lua("ui.invalidate_field_cache() ui.invalidate_field_cache_for('%s') return 'done'" % FIRST),
        lua("register_field_display_cached('summary', function(v) return v end) unregister_field_display_cached('summary') "
            "register_field_display_cached_by_name('Summary', function(v) return v end) "
            "unregister_field_display_cached_by_name('Summary') return 'done'"),
        lua("register_field_icon_map('status', {Done = 'check'}) unregister_field_icon_map('status') return 'done'"),
        lua("mcp.register_tool({name = 'differential_tool', description = 'differential run'}, function() return 'x' end) "
            "return 'registered'"),
        lua("return undefined_differential_function()", expect="handler-error"),
        step("automation.list-globals", note="after the Lua snippets registered an action"),
    ],
    # Real requests at the stand-in. One write at a time, each waited for.
    "writes": [
        step("ticket.create", {"projectKey": PROJECT, "summary": "Differential create"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": FIRST, "field": "summary", "value": "Differential edit"}, confirm=True, settle=True),
        step("ticket.set_fields", {"id": SECOND, "fields": {"summary": "Differential edit two"}}, confirm=True, settle=True),
        step("ticket.set_field_bulk", _BULK, confirm=True, settle=True),
        step("ticket.revert_bulk", {"jobId": _from("ticket.set_field_bulk", "jobId")}, confirm=True, settle=True),
        step("ticket.add_comment", {"id": FIRST, "body": "Differential comment"}, confirm=True, settle=True),
        step("ticket.add_worklog", {"id": FIRST, "seconds": 60, "comment": "Differential worklog"}, confirm=True, settle=True),
        step("ticket.transition", {"id": FIRST, "toStatus": "In Progress"}, confirm=True, settle=True),
        lua("local key, err = tracker.create_issue({project = '%s', summary = 'Differential Lua tracker create'}) "
            "return tostring(key) .. '|' .. tostring(err)" % PROJECT),
        lua("local t, err = smatchet.create_issue({project = '%s', summary = 'Differential Lua create'}) "
            "return type(t) .. '|' .. tostring(err)" % PROJECT),
        lua("local t, e = smatchet.get_ticket('%s') if not t then error('get_ticket: ' .. tostring(e)) end "
            "local ok, err = t:set_field('summary', 'Differential Lua edit') "
            "return tostring(ok) .. '|' .. tostring(err)" % SECOND),
        lua("local t, e = smatchet.get_ticket('%s') if not t then error('get_ticket: ' .. tostring(e)) end "
            "local ok, err = t:transition('Done') "
            "return tostring(ok) .. '|' .. tostring(err)" % SECOND),
        step("debug.grid.edit-burst", {"count": 1, "issue": "UPG-3", "field": "summary", "value": "Differential grid edit"},
             timings=("per_event_max_ms", "per_event_mean_ms", "per_event_p50_ms", "per_event_p95_ms",
                      "per_event_p99_ms", "wall_clock_ms"),
             timed_flags=("ok_mean", "ok_p99"),
             settle=True),
        step("sync.incremental", settle=True),
        step("tickets.get", {"id": FIRST}),
        step("tickets.list_active", {"limit": 200}),
        step("offline.list_pending", {"limit": 200}),
    ],
    # The tracker is taken out of reach before this session's steps (one pane, so the published builds' exit
    # defect #2282 is not provoked). The session quits with the rows queued and the database is read.
    "queue": [
        step("ticket.create", {"projectKey": PROJECT, "summary": QUEUED_SUMMARIES[0], "offline": True}, confirm=True),
        step("ticket.create", {"projectKey": PROJECT, "summary": QUEUED_SUMMARIES[1], "offline": True}, confirm=True),
        step("offline.list_pending", {"limit": 200}),
        step("sync.tracker_status"),
    ],
    # The tracker is back; the driver waits until it has received both creates before these steps.
    "replay": [
        # The sync at start may have listed the issues before the queue delivered them and store its answer after. The
        # issues just made then have no status and no stored fields until the next sync, in either build.
        step("sync.incremental", settle=True),
        step("offline.list_pending", {"limit": 200}),
        step("offline.prune_dead", cls="dry-run"),
        step("tickets.list_active", {"limit": 200}),
    ],
    # Before the interface sweep: panes and views are made, used and removed in an order that works.
    "interface": [
        step("view.create", {"name": VIEW_NAME, "jql": VIEW_JQL, "fields": ["summary", "status"], "triggerSync": False}),
        step("view.activate", {"id": _from("view.create", "id")}, settle=True),
        step("view.update", {"name": VIEW_NAME + " renamed"}),
        step("view.set_column_order", {"order": ["field:status", "field:summary"]}),
        step("view.set_column_width", {"key": "id", "width": 240}),
        step("pane.new"),
        step("pane.rename", {"title": "Differential pane"}),
        step("pane.duplicate"),
        step("pane.split", {"direction": "right"}),
        step("pane.next"),
        step("pane.prev"),
        # By id: the one form every release takes (v0.7.0 has no `index` or `last`).
        step("pane.list"),
        step("pane.focus", {"id": _from("pane.list", "focusedId")}),
        # Four panes. Three closes at most, so the sequence holds with and without the reopen: the last pane
        # cannot be closed, and pane.reopen is newer than v0.7.0. Against that release it is sent on its own,
        # after a pane of its own to reopen.
        step("pane.close"),
        # Settled: the grid.column steps need the columns the reopened pane has drawn, and they may follow at once.
        step("pane.reopen", lead=[step("pane.new"), step("pane.close")], settle=True),
        step("pane.close"),
        step("pane.close"),
        step("view.delete", {"id": _from("view.create", "id")}, cls="unconfirmed"),
        step("view.delete", {"id": _from("view.create", "id")}, confirm=True),
        step("view.list", {"limit": 200}),
        step("tickets.monitor"),
        step("app.set_readonly", {"on": True}, cls="unconfirmed"),
        step("app.set_readonly", {"on": True}, confirm=True),
        step("ticket.create", {"projectKey": PROJECT, "summary": "Differential refused"}, confirm=True, expect="backend-error"),
        step("app.set_readonly", {"on": False}, confirm=True),
        # An unsent issue, kept on disk: the settings files after this session hold it. The second save must be
        # refused, because a kept draft is never replaced. The sweep then opens the Create issue window on it.
        step("draft.list"),
        step("draft.save", {"summary": "Differential draft", "description": "Kept, never sent \u2014 \u00e9\u00f1\u00fc"}),
        step("draft.save", {"summary": "Differential second draft"}, expect="handler-error"),
        step("draft.list"),
    ],
    # After the interface sweep: an image of the window through the command, then the state read back.
    "interface-end": [
        step("debug.window.screenshot", {"path": "differential.png"}, cls="shape"),
        step("pane.list"),
        step("view.current"),
        step("view.list", {"limit": 200}),
        step("config.get"),
    ],
}

_GITHUB_BULK = {"ids": [GITHUB_FIRST, GITHUB_SECOND], "field": "summary", "value": "Differential bulk edit"}

SEQUENCES.update({
    "github-reads": [
        step("config.get"),
        step("sync.tracker_status"),
        step("tickets.list_active", {"limit": 200}),
        step("tickets.get", {"id": GITHUB_FIRST}),
        step("tickets.exists", {"id": GITHUB_FIRST}),
        step("fields.list_available"),
        # users.search is not sent here: v0.7.0 has no people search for GitHub, and later builds do. A step has one
        # expected outcome, and v0.7.0 is the candidate of the pull-request lane.
        step("users.votes", {"ticketId": GITHUB_FIRST}, expect="backend-error", note="GitHub has no votes"),
        step("users.watchers", {"ticketId": GITHUB_FIRST}, expect="backend-error", note="GitHub does not list them"),
        step("view.current"),
        step("sync.incremental", settle=True),
        # The default view asks for issues only: a view of its own brings the pull request in, and is removed.
        step("view.create", {"name": VIEW_NAME, "jql": "repo:%s is:pr" % GITHUB_PROJECT, "triggerSync": True},
             settle=True),
        step("tickets.list_active", {"limit": 200}),
        step("view.activate", {"id": _from("view.current", "id")}, settle=True),
        step("view.delete", {"id": _from("view.create", "id")}, confirm=True),
        step("sync.fetch_active_view", settle=True),
        step("view.refresh_active", settle=True),
        step("ticket.create", {"projectKey": GITHUB_PROJECT, "summary": "Differential dry run"}, cls="dry-run"),
        step("ticket.transition", {"id": GITHUB_FIRST, "toStatus": "closed"}, cls="dry-run"),
        lua("return tracker.get_type()"),
    ],
    "github-writes": [
        step("ticket.create", {"projectKey": GITHUB_PROJECT, "summary": "Differential create"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": GITHUB_FIRST, "field": "summary", "value": "Differential edit"}, confirm=True, settle=True),
        step("ticket.set_fields", {"id": GITHUB_SECOND, "fields": {"summary": "Differential edit two", "labels": "bug"}},
             confirm=True, settle=True),
        step("ticket.set_field", {"id": GITHUB_FIRST, "field": "labels", "value": "enhancement"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": GITHUB_SECOND, "field": "assignee", "value": "fixture-user"}, confirm=True, settle=True),
        step("ticket.set_field_bulk", _GITHUB_BULK, confirm=True, settle=True),
        step("ticket.revert_bulk", {"jobId": _from("ticket.set_field_bulk", "jobId")}, confirm=True, settle=True),
        step("ticket.add_comment", {"id": GITHUB_FIRST, "body": "Differential comment"}, confirm=True, settle=True),
        step("ticket.transition", {"id": GITHUB_FIRST, "toStatus": "closed"}, confirm=True, settle=True),
        # Labels and assignee are given: what a create from Lua is not told it takes from the last row of the view,
        # and whether the issue made above is that row yet is a race.
        lua("local key, err = tracker.create_issue({project = '%s', summary = 'Differential Lua tracker create', "
            "labels = 'bug', assignee = 'fixture-user'}) return tostring(key) .. '|' .. tostring(err)" % GITHUB_PROJECT),
        step("sync.incremental", settle=True),
        step("tickets.get", {"id": GITHUB_FIRST}),
        step("tickets.list_active", {"limit": 200}),
        step("offline.list_pending", {"limit": 200}),
    ],
    "github-queue": [
        step("ticket.create", {"projectKey": GITHUB_PROJECT, "summary": QUEUED_SUMMARIES[0], "offline": True}, confirm=True),
        step("ticket.create", {"projectKey": GITHUB_PROJECT, "summary": QUEUED_SUMMARIES[1], "offline": True}, confirm=True),
        step("offline.list_pending", {"limit": 200}),
        step("sync.tracker_status"),
    ],
    "github-replay": [
        # In a build before #3569 (0.7.0 and older) the sync at start drops the two issues just made from the view when
        # it began before them and ended after them. A second sync brings them back; `sync.fetch_active_view` would
        # not, it only returns what it fetched.
        step("sync.incremental", settle=True),
        step("offline.list_pending", {"limit": 200}),
        step("tickets.list_active", {"limit": 200}),
    ],
})

_PLANE_BULK = {"ids": [PLANE_FIRST, PLANE_SECOND], "field": "summary", "value": "Differential bulk edit"}

SEQUENCES.update({
    "plane-reads": [
        step("config.get"),
        step("sync.tracker_status"),
        step("tickets.list_active", {"limit": 200}),
        step("tickets.get", {"id": PLANE_FIRST}),
        step("tickets.exists", {"id": PLANE_FIRST}),
        step("fields.list_available"),
        step("users.votes", {"ticketId": PLANE_FIRST}, expect="backend-error", note="Plane has no votes"),
        step("users.watchers", {"ticketId": PLANE_FIRST}, expect="backend-error", note="Plane does not list them"),
        step("view.current"),
        step("sync.incremental", settle=True),
        step("view.create", {"name": VIEW_NAME, "jql": '{"project_id":"%s"}' % PLANE_PROJECT, "triggerSync": True}, settle=True),
        step("tickets.list_active", {"limit": 200}),
        step("view.activate", {"id": _from("view.current", "id")}, settle=True),
        step("sync.fetch_active_view", settle=True),
        step("view.refresh_active", settle=True),
        step("ticket.create", {"projectKey": PLANE_PROJECT, "summary": "Differential dry run"}, cls="dry-run"),
        step("ticket.transition", {"id": PLANE_FIRST, "toStatus": "Done"}, cls="dry-run"),
        lua("return tracker.get_type()"),
        # The later sessions start with this view. v0.6.9 and v0.7.0 look for the project of a queued create in the view's
        # query and not in the draft: with the default view, which names none, their first attempts fail until a sync has
        # found the project, and which of the two creates is delivered first is chance.
        step("view.activate", {"id": _from("view.create", "id")}, settle=True),
    ],
    "plane-writes": [
        step("ticket.create", {"projectKey": PLANE_PROJECT, "summary": "Differential create"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": PLANE_FIRST, "field": "summary", "value": "Differential edit"}, confirm=True, settle=True),
        step("ticket.set_fields", {"id": PLANE_SECOND, "fields": {"summary": "Differential edit two", "labels": "bug"}},
             confirm=True, settle=True),
        step("ticket.set_field", {"id": PLANE_FIRST, "field": "labels", "value": "enhancement"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": PLANE_SECOND, "field": "assignee", "value": "fixture-user"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": PLANE_SECOND, "field": "priority", "value": "urgent"}, confirm=True, settle=True),
        step("ticket.set_field_bulk", _PLANE_BULK, confirm=True, settle=True),
        step("ticket.revert_bulk", {"jobId": _from("ticket.set_field_bulk", "jobId")}, confirm=True, settle=True),
        step("ticket.add_comment", {"id": PLANE_FIRST, "body": "Differential comment"}, confirm=True, settle=True),
        step("ticket.transition", {"id": PLANE_FIRST, "toStatus": "Done"}, confirm=True, settle=True),
        lua("local key, err = tracker.create_issue({project = '%s', summary = 'Differential Lua tracker create', "
            "labels = 'bug', assignee = 'fixture-user', priority = 'high'}) return tostring(key) .. '|' .. tostring(err)" % PLANE_PROJECT),
        step("sync.incremental", settle=True),
        step("tickets.get", {"id": PLANE_FIRST}),
        step("tickets.list_active", {"limit": 200}),
        step("offline.list_pending", {"limit": 200}),
    ],
    "plane-queue": [
        step("ticket.create", {"projectKey": PLANE_PROJECT, "summary": QUEUED_SUMMARIES[0], "offline": True}, confirm=True),
        step("ticket.create", {"projectKey": PLANE_PROJECT, "summary": QUEUED_SUMMARIES[1], "offline": True}, confirm=True),
        step("offline.list_pending", {"limit": 200}),
        step("sync.tracker_status"),
    ],
    # Syncs before it lists, for the reason given at github-replay.
    "plane-replay": [
        step("sync.incremental", settle=True),
        step("offline.list_pending", {"limit": 200}),
        step("tickets.list_active", {"limit": 200}),
    ],
})

_LINEAR_BULK = {"ids": [LINEAR_FIRST, LINEAR_SECOND], "field": "summary", "value": "Differential bulk edit"}

SEQUENCES.update({
    "linear-reads": [
        step("config.get"),
        step("sync.tracker_status"),
        step("tickets.list_active", {"limit": 200}),
        step("tickets.get", {"id": LINEAR_FIRST}),
        step("tickets.exists", {"id": LINEAR_FIRST}),
        step("fields.list_available"),
        step("users.votes", {"ticketId": LINEAR_FIRST}, expect="backend-error", note="Linear has no votes"),
        step("view.current"),
        step("sync.incremental", settle=True),
        step("view.create", {"name": VIEW_NAME, "jql": "status = Done", "triggerSync": True}, settle=True),
        step("tickets.list_active", {"limit": 200}),
        step("view.activate", {"id": _from("view.current", "id")}, settle=True),
        step("view.delete", {"id": _from("view.create", "id")}, confirm=True),
        step("sync.fetch_active_view", settle=True),
        step("view.refresh_active", settle=True),
        step("ticket.create", {"projectKey": LINEAR_PROJECT, "summary": "Differential dry run"}, cls="dry-run"),
        step("ticket.transition", {"id": LINEAR_FIRST, "toStatus": "Done"}, cls="dry-run"),
        lua("return tracker.get_type()"),
    ],
    "linear-writes": [
        step("ticket.create", {"projectKey": LINEAR_PROJECT, "summary": "Differential create"}, confirm=True, settle=True),
        # v0.6.9 and v0.7.0 do not list the title among Linear's editable fields; the bulk edit below covers it in
        # a build that has the command.
        step("ticket.set_field", {"id": LINEAR_FIRST, "field": "priority", "value": "Low"}, confirm=True, settle=True),
        step("ticket.set_fields", {"id": LINEAR_SECOND, "fields": {"priority": "Medium", "labels": "bug"}},
             confirm=True, settle=True),
        step("ticket.set_field", {"id": LINEAR_FIRST, "field": "labels", "value": "enhancement"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": LINEAR_SECOND, "field": "assignee", "value": "fixture-user"}, confirm=True, settle=True),
        step("ticket.set_field", {"id": LINEAR_SECOND, "field": "priority", "value": "High"}, confirm=True, settle=True),
        step("ticket.set_field_bulk", _LINEAR_BULK, confirm=True, settle=True),
        step("ticket.revert_bulk", {"jobId": _from("ticket.set_field_bulk", "jobId")}, confirm=True, settle=True),
        step("ticket.add_comment", {"id": LINEAR_FIRST, "body": "Differential comment"}, confirm=True, settle=True),
        step("ticket.transition", {"id": LINEAR_FIRST, "toStatus": "Done"}, confirm=True, settle=True),
        lua("local key, err = tracker.create_issue({project = '%s', summary = 'Differential Lua tracker create', "
            "issuetype = 'Task', "
            "labels = 'bug', assignee = 'fixture-user', priority = 'High'}) return tostring(key) .. '|' .. tostring(err)" % LINEAR_PROJECT),
        step("sync.incremental", settle=True),
        step("tickets.get", {"id": LINEAR_FIRST}),
        step("tickets.list_active", {"limit": 200}),
        step("offline.list_pending", {"limit": 200}),
    ],
    "linear-queue": [
        step("ticket.create", {"projectKey": LINEAR_PROJECT, "summary": QUEUED_SUMMARIES[0], "offline": True}, confirm=True),
        step("ticket.create", {"projectKey": LINEAR_PROJECT, "summary": QUEUED_SUMMARIES[1], "offline": True}, confirm=True),
        step("offline.list_pending", {"limit": 200}),
        step("sync.tracker_status"),
    ],
    # Syncs before it lists, for the reason given at github-replay.
    "linear-replay": [
        step("sync.incremental", settle=True),
        step("offline.list_pending", {"limit": 200}),
        step("tickets.list_active", {"limit": 200}),
    ],
})

# The driver sends these itself around the steps above; they count as driven.
DRIVER_COMMANDS = ("app.quit", "commands.list", "tickets.list_active", "offline.list_pending", "scenario.list")
# Read after every interface step, so two steps that cancel each other out are still seen one by one.
OBSERVE = ("pane.list", "view.current")

# --------------------------------------------------------------------------- the JSON-RPC envelope

RPC_READS = ("app.version", "config.path", "pane.list", "view.current", "view.list", "offline.list_pending")
RPC = [
    {"id": "initialize", "method": "initialize", "expect": "ok", "class": "call",
     "params": {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "differential-run", "version": "1"}}},
    {"id": "tools-list", "method": "tools/list", "params": {}, "expect": "ok", "class": "listing"},
    {"id": "resources-list", "method": "resources/list", "params": {}, "expect": "ok", "class": "call"},
    {"id": "resources-read", "method": "resources/read", "params": {"uri": "smatchet://commands"}, "expect": "ok",
     "class": "listing"},
    {"id": "unknown-method", "method": "differential/no-such-method", "params": {}, "expect": "rpc-error -32601",
     "class": "call"},
]

# --------------------------------------------------------------------------- the command-line client

# `Smatchet.exe cmd ...` with --spawn: the client parses the arguments, starts an instance, prints the
# envelope and maps the outcome to an exit code. Every command above goes through the endpoint this client
# uses; these runs cover the client itself.
CLI = [
    {"id": "version", "arguments": ["cmd", "app.version", "--spawn"], "expect": "exit 0"},
    # The same answer as the step above, on several lines: compared by layout. `layout` names the step whose
    # values stand for both; the run fails when this one prints other values.
    {"id": "pretty", "arguments": ["cmd", "app.version", "--spawn", "--pretty"], "expect": "exit 0", "layout": "version"},
    {"id": "argument", "arguments": ["cmd", "commands.search", "--query=ticket", "--spawn"], "expect": "exit 0"},
    {"id": "unknown-command", "arguments": ["cmd", "differential.no-such-command", "--spawn"], "expect": "exit 2"},
    {"id": "missing-argument", "arguments": ["cmd", "tickets.get", "--spawn"], "expect": "exit 3"},
    # offline.prune_dead: destructive, with a dry run, in every release compared (cache.recreate is newer than v0.7.0).
    {"id": "unconfirmed", "arguments": ["cmd", "offline.prune_dead", "--spawn"], "expect": "exit 5"},
    {"id": "dry-run", "arguments": ["cmd", "offline.prune_dead", "--spawn", "--dry-run"], "expect": "exit 0"},
    {"id": "help", "arguments": ["cmd", "--help"], "expect": "exit 0"},
]

# --------------------------------------------------------------------------- screenshots

# The scenarios of scripts/dev/test-screenshot-diff.sh: the ones that write an image. Every other
# registered scenario is listed and compared by name (its output is timings), not run.
SCREENSHOT_SCENARIOS = ("dock-gap-sentinel", "command-palette-fuzzy", "code-syntax-coloring", "user-info-desktop-unified",
                        "user-info-desktop-separate", "user-info-narrow-unified", "user-info-narrow-separate")
SCREENSHOT_CAPTURES = 2
# Drawn again, at most this often, by an OLD build whose two captures disagree (see Driver.settled).
SCREENSHOT_EXTRA_CAPTURES = 2

# --------------------------------------------------------------------------- Lua bindings

# Lua's own library, as the sandbox leaves it: compared by name and type, not called.
LUA_STANDARD = frozenset((
    "_G", "_VERSION", "assert", "base", "collectgarbage", "error", "getmetatable", "ipairs", "load", "math", "next",
    "pairs", "pcall", "print", "rawequal", "rawget", "rawlen", "rawset", "select", "setmetatable", "string", "table",
    "tonumber", "tostring", "type", "xpcall", "utf8", "coroutine"))
# Smatchet's bindings that are not called, with the reason. Each is still compared by name and type.
LUA_EXCLUDED = {
    "imgui": "draw calls, valid only inside a window callback while a frame is drawn",
    "SmatchetDrawList": "draw calls, valid only inside a window callback while a frame is drawn",
    "ai": "ai.prompt contacts the configured AI provider; the context calls only feed it",
    "print": "Lua's own; writes to the log",
    "Ticket.new": "the sandbox blocks the Ticket table; tickets come from smatchet.get_ticket",
}
# binding -> the text that must appear in a Lua step above. The coverage check fails for a binding of
# tests/contracts/lua-api.snap that is neither here, nor in LUA_EXCLUDED, nor Lua's own.
LUA_BINDINGS = {
    "Ticket.get_field": ":get_field(", "Ticket.set_field": ":set_field(", "Ticket.transition": ":transition(",
    "commands.invoke": "commands.invoke(", "decode_json": "decode_json(", "log_info": "log_info(",
    "mcp.register_tool": "mcp.register_tool(", "os.clock": "os.clock(", "os.date": "os.date(",
    "os.difftime": "os.difftime(", "os.time": "os.time(", "smatchet.create_issue": "smatchet.create_issue(",
    "smatchet.get_active_tickets": "smatchet.get_active_tickets(", "smatchet.get_ticket": "smatchet.get_ticket(",
    "tracker.create_issue": "tracker.create_issue(", "tracker.get_type": "tracker.get_type(",
    "ui.invalidate_field_cache": "ui.invalidate_field_cache(", "ui.invalidate_field_cache_for": "ui.invalidate_field_cache_for(",
    "ui.invalidate_window": "ui.invalidate_window(", "ui.register_global_action": "ui.register_global_action(",
    "ui.register_ticket_action": "ui.register_ticket_action(", "ui.register_window": "ui.register_window(",
    "ui.unregister_window": "ui.unregister_window(",
    "register_field_display_cached": "register_field_display_cached(",
    "register_field_display_cached_by_name": "register_field_display_cached_by_name(",
    "register_field_icon_map": "register_field_icon_map(",
    "unregister_field_display_cached": "unregister_field_display_cached(",
    "unregister_field_display_cached_by_name": "unregister_field_display_cached_by_name(",
    "unregister_field_icon_map": "unregister_field_icon_map(",
}
# Globals asked for by name besides the ones above: a sandbox reaches what it lets a script use through a lookup
# that `pairs` does not list, and holds `false` for what it blocks.
LUA_PROBED_ALSO = ("debug", "dofile", "io", "loadfile", "loadstring", "os", "package", "require")


LUA_BY_LOOKUP = " (by lookup, not listed)"


def lua_probed_names():
    """Every top-level name the walk looks up: Lua's own, and the first part of each binding this file names."""
    names = set(LUA_STANDARD) | set(LUA_PROBED_ALSO)
    for binding in list(LUA_BINDINGS) + list(LUA_EXCLUDED):
        names.add(binding.split(".")[0])
    assert all(re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name) for name in names), sorted(names)
    return sorted(names)


# The walk that lists a state's globals and the members of its tables, as "name=type" joined by commas, after
# its length in bytes and a colon. A name is listed when `pairs` finds it, or when lua_probed_names() has it and
# it holds a value: then its type ends in `*`, read as LUA_BY_LOOKUP, because a script that lists the globals
# does not see it and a script that calls it does. For every probed name the value is the one a script gets by
# that name: a state whose `_G` lists Lua's own `load` while the sandbox holds `false` for it reports `boolean`. Every byte of a name outside [A-Za-z0-9_] is written as a percent sign and two hex digits, so a slice never ends inside
# a character and a name may hold a comma, a dot or an equals sign. A result is cut at 800 characters by
# debug.lua_eval, so the driver asks for it a slice at a time, until it holds the length the build stated.
LUA_WALK = (
    "local function e(n) return (string.gsub(n, '[^%%w_]', function(c) return string.format('%%%%%%02X', string.byte(c)) "
    "end)) end local g, h, out = {}, {}, {} for k, v in pairs(_G) do if type(k) == 'string' then g[k] = v end end "
    "for n in string.gmatch('%(probed)s', '[^ ]+') do local v = _ENV[n] if v ~= nil then "
    "if g[n] == nil then h[n] = '*' end g[n] = v end end for k, v in pairs(g) do out[#out + 1] = e(k) .. '=' .. type(v) .. (h[k] or '') "
    "if type(v) == 'table' and k ~= '_G' and k ~= 'base' then for m, mv in pairs(v) do if type(m) == 'string' then "
    "out[#out + 1] = e(k) .. '.' .. e(m) .. '=' .. type(mv) end end end end table.sort(out) "
    "local s = table.concat(out, ',') return #s .. ':' .. string.sub(s, %(first)d, %(last)d)")


def lua_walk_code(first, last):
    return LUA_WALK % {"probed": " ".join(lua_probed_names()), "first": first, "last": last}


_LUA_NAME_PART = r"(?:[A-Za-z0-9_]|%[0-9A-F]{2})+"
_LUA_LISTED_NAME = re.compile(r"^%s(?:\.%s)?$" % (_LUA_NAME_PART, _LUA_NAME_PART))


def lua_walk_names(text):
    """name -> Lua type from the walk's whole text. Raises ValueError for text the walk cannot have written."""
    names = {}
    for pair in filter(None, text.split(",")):
        name, sep, kind = pair.partition("=")
        if not sep or not name or not re.match(r"^[a-z]+\*?$", kind) or not _LUA_LISTED_NAME.match(name):
            raise ValueError("not a name and its type: %r" % pair[:60])
        top, dot, member = name.partition(".")
        decoded = ".".join(urllib.parse.unquote(part, errors="replace") for part in ((top, member) if dot else (top,)))
        if decoded in names:
            raise ValueError("listed twice: %r" % decoded[:60])
        names[decoded] = kind[:-1] + LUA_BY_LOOKUP if kind.endswith("*") else kind
    return names


LUA_WALK_SLICE = 700
LUA_WALK_MAX_SLICES = 60


# --------------------------------------------------------------------------- classification


def all_steps():
    """Every step this file defines, with its session."""
    for name in sorted(SWEEP):
        for entry in SWEEP[name]["steps"]:
            yield SWEEP[name]["session"], entry
    for session, entries in SEQUENCES.items():
        for entry in entries:
            yield session.replace("-end", ""), entry


def refusal_only():
    """(command, what is not covered) for every step that can only be driven to its refusal."""
    return sorted({(entry["command"], entry["uncovered"]) for _, entry in all_steps() if entry["refusal"]})


def classified_commands():
    """command -> how it is driven: "sent" or "excluded"."""
    known = {name: "excluded" for name in EXCLUDED}
    for _, entry in all_steps():
        known[entry["command"]] = "sent"
    for name in DRIVER_COMMANDS:
        known[name] = "sent"
    return known


def check_consistent():
    """Fails on a table that contradicts itself: a command both sent and excluded, a sweep entry under the wrong name."""
    problems = []
    for name, entry in SWEEP.items():
        if entry["session"] not in ("reads", "interface"):
            problems.append("%s: the sweep has only the reads and interface sessions" % name)
        problems.extend("%s: lists a step for %s" % (name, item["command"]) for item in entry["steps"] if item["command"] != name)
    sent = set(entry["command"] for _, entry in all_steps())
    problems.extend("%s is both excluded and sent" % name for name in sorted(sent & set(EXCLUDED)))
    lua_text = " ".join(entry["arguments"].get("code", "") for _, entry in all_steps() if entry["command"] == "debug.lua_eval")
    problems.extend("Lua binding %s: no step calls it (looked for %r)" % (name, marker)
                    for name, marker in sorted(LUA_BINDINGS.items()) if marker not in lua_text)
    return problems
