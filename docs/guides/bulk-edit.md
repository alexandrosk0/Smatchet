# Editing one field on many rows (bulk edit)

Select several rows in a ticket grid and set one field on all of them in a single step, for example reassigning five tickets or moving ten tickets to the same status. Each row is still saved, queued offline, audited and reported on its own, exactly as if you had edited that cell by hand.

## Quick start

1. **Select the rows.** Click the ID column, then Shift+click or Ctrl+click for more, or drag down the ID column. `Ctrl+A` selects every row in the view.
2. **Right-click a cell** in a selected row, in the column you want to change. A selection of one row shows the normal menu. With two or more selected rows the menu also shows **Set \<Field\> for N rows…**.
3. **Pick a value** in the dialog that opens, then press **Apply** (or `Enter` in the list).
4. **Read the summary toast**: how many rows were saved, queued, failed, not confirmed or skipped.

The selection survives the edit. When the grid re-sorts after the first save, the same tickets stay selected, so you can follow up with a second bulk edit straight away.

## Which fields

| Field kind | Examples | Picker |
|---|---|---|
| Single choice | Assignee, Priority, Status, single-select custom fields | One value from a searchable list |
| Multi choice | Components, Versions, multi-select custom fields | Tick-box list with **Replace / Add / Remove** |
| Labels | Labels | Tick-box list with **Replace / Add / Remove** |
| Typed value | Summary and other plain text, numbers, durations, dates, date-times | The same input the cell's own editor uses, including the calendar for dates. A duration typed as a number alone is minutes, or hours when **Preferences > Editing > Time estimates** says so |

Rich-text (ADF), cascading and special columns are not offered; the menu item does not appear for them.

- **Replace** sets every row to exactly the ticked values.
- **Add** keeps each row's existing values and adds the ticked ones.
- **Remove** keeps each row's existing values and drops the ticked ones.

The dialog header shows what the rows hold now: `N rows · <value>` when they all agree, `N rows · mixed (k values)` when they do not.

### Status offers only the moves that are allowed

A status is changed by a workflow transition, not by writing a value, so not every status is reachable from every ticket. The status picker in a bulk edit lists only statuses that **every** selected row can move to right now, the same rule the status dropdown follows on a single ticket:

- Allowed moves are read live from the tracker when it is reachable. Until the answer arrives, the picker shows the workflow Smatchet has learned before, then the project's status catalog.
- A small cue above the list says where the options came from (live, learned, catalog) and how fresh they are, the same cue as the single-ticket status dropdown.
- A row that is already in the status you pick is skipped as *already has this value*, not treated as an error. When the same status has a different id in two projects' workflows, a row may instead attempt the move to its own status and the tracker decides.
- If the selected rows share no status they can all move to, the list says `(no status that every selected row can move to)`. Select fewer or more similar tickets, or change the status in smaller groups.
- With a very large selection the picker asks the tracker for one ticket per group of rows that share a project, issue type and status, and at most six requests at a time. The other rows use the workflow learned from that answer, and the cue says so until each row has its own live answer.
- In a split pane over two trackers, the transitions come from the focused pane's tracker. Bulk-edit the status from the pane you are working in.

If a transition is still refused at save time (a required field, a permission), that row fails with the tracker's message and the other rows are unaffected.

## Guardrails

- **Skipped rows.** Before anything is sent, every row is checked. A row is skipped, and listed with a reason, when the field is not editable on that ticket, when it already holds the value, when it is no longer in the view, or when its current value cannot be matched to the option list. Skipped rows are never sent.
- **Confirmation above 10 rows.** A selection of more than 10 rows shows a confirm step first: `Apply to N rows? K will be skipped.` with the value you chose. Nothing is sent until you confirm.
- **Read-only grid.** If the grid is read-only the dialog reports `Nothing was changed: the grid is read-only.` and sends nothing.
- **A disallowed value still fails per row.** The tracker's own message appears in the summary for that row; the rest of the job continues.

## Reverting a bulk edit

A finished bulk edit can be taken back, and each row gets **its own** previous value, not one shared value.

- **The toast's Undo button** on the summary toast. A job in which some rows failed keeps the button: it reverts only the rows that saved or queued.
- **Right-click any cell → Revert last bulk edit (N rows)**. It takes back the newest bulk edit made in that pane, even when you edited single cells after it, and leaves those later edits alone. Pressing `Ctrl+Z` still undoes the newest step, whatever it was.
- `Ctrl+Y` redoes a reverted bulk edit.

A row you (or a sync) changed after the bulk edit is left alone, so a revert never overwrites newer work; so is a cell with a newer edit that is still being sent. A row whose previous value cannot be written back is not part of the revert. Offline, the old value is queued behind the new one and both replay in that order.

A palette, Lua or MCP job (`ticket.set_field_bulk`) is reverted with `ticket.revert_bulk --jobId=N`: the job id is in the command's result, and on the toast of a job that ran in the background. It skips rows that changed since, rows that are not loaded in the focused view (a later change could not be seen), and rows whose previous value was not known or is rich text (description, environment), because writing back the flattened text would lose its formatting. Rows it could not write stay under the same job id, so you can run it again; rows it wrote are not reverted twice. It returns a new job id when it wrote at least one row, so a revert can itself be reverted. For people fields such as Assignee, only rows that had nobody before can be reverted this way, and once a sync shows the person's name instead of the account id the row is skipped, because the command cannot tell whether it changed. Jobs are remembered by the running app only, the newest 50 of them; run the command from a pane on the same tracker.

## Offline and failures

Bulk edit never bypasses the offline queue.

- Online, rows are saved as normal ticket edits. On Linear, rows that get the same value go out together, up to 50 in one request, so a large selection saves much faster. On Jira Cloud (a site under `atlassian.net`) the same happens for 10 to 200 rows that get the same labels, priority, assignee, components, versions or select value; Jira works through them in the background, and Smatchet waits for its result. Clearing a value, and every other Jira field, is one request per row, and so is a Jira account without the "Make bulk changes" permission. Each row still gets its own result. On the other trackers each row is one request.
- **Not confirmed** means that a row was sent together with others and the tracker's answer never arrived, so the row may or may not have been saved. It is not queued and not sent again, because that could overwrite a newer change. Check it after the next sync; if it still shows the old value, edit it again. The toast's entry in the Notification Center selects these rows together with the failed ones. Undo and `ticket.revert_bulk` do not cover them.
- Offline, or when the tracker is unreachable, each row is **queued** and replayed when the connection returns. The toast counts these as *queued*, not *failed*.
- While Jira works on a bulk edit, a later edit of one of its cells waits in the offline queue, so that the older value cannot overwrite it. It is sent once Jira is done; if the cell shows the bulk edit's value by then, you are asked which one to keep. If Jira is still working after a few minutes, or its answer was lost, the open rows are shown as not confirmed. After a lost answer, a later edit of any of its cells waits for three minutes.
- Changing the Linear API key while a bulk edit runs stops it: the rows not sent yet go to the offline queue. A new key of the same Linear user and workspace sends them; with a key of another user or workspace they wait, because two Linear workspaces can have issues with the same keys.
- If someone changed a row's value after you selected it, a queued row that replays later raises the usual edit conflict instead of overwriting their change.
- Every row writes its own audit entry, visible in the backend audit trail.

Quitting the app while a grid bulk edit is still sending keeps the rows not yet sent: they go to the offline queue as the app closes and are sent on the next start, like any queued edit (GitHub Issue #2448). A row is still lost, with a warning in the log, in read-only mode or for a field the offline queue cannot hold. A job started from the command palette or a Lua ticket action (`ticket.set_field_bulk`) does the same (GitHub Issue #2697): once the app starts closing it queues each remaining row without sending it, so the quit waits only on local writes, and the row is reported as `queued` with its offline id. A row the queue cannot hold (read-only mode, or a field the offline queue cannot store) is reported as `failed` with the reason. An MCP call does the same (GitHub Issue #2698): the app starts closing before it stops the MCP server, so a running MCP job queues its remaining rows instead of making the quit wait for them. A palette or Lua job started in the last instant before a quit, whose worker had not begun yet, queues all of its rows as the app closes (GitHub Issue #2700).

## The summary toast

Titled `Bulk edit: <field>`, with the counts that apply, for example `12 saved, 2 queued, 1 failed, 3 skipped`. The first error message is added under the counts, cut to 160 characters. A one-shot `Saving N rows...` toast shows when the job starts; it does not count up. The toast is a success toast when everything saved, an info toast when some rows are queued, a warning when some are not confirmed, or when some failed and others saved, and an error when nothing could be saved.

## Command line, MCP and Lua

The same job runs from the command registry as `ticket.set_field_bulk`: at most 500 ids, `field`, `value` or `values`, and `mode` (`replace`, `add`, `remove`). It needs `--yes` because it writes, supports `--dry-run`, and returns a result for each row. Details and examples: [cli.md](cli.md#command-catalogue), [mcp.md](mcp.md) and [lua.md](lua.md). Status values go through the same transition rules; a row that cannot make the move reports `failed` with the tracker's message. `ticket.revert_bulk` takes a job back (see *Reverting a bulk edit*).

## Known limits

- Undo history and job ids are not kept across a restart.
- Offline, a row whose queued edit is still waiting while a sync shows the old value may be taken as changed and left out of a revert.
- No cancel button for a running job.
- Rows that are not sent together (see *Offline and failures*) are saved one after another, so a very large selection takes a while; the summary toast appears when the last row finishes.

Design and status: [plans/active/bulk-edit-rows.md](../plans/active/bulk-edit-rows.md).
