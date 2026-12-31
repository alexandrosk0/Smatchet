# 04-tracker-links-new-view — closed

> Status: Closed (2026-12-31)

## Shipped

Pasting or dropping links to GitHub, Linear or Plane issues opens them in one saved `Links: …` view, as Jira links did before
([02-jira-link-drop-paste-view](02-jira-link-drop-paste-view.md), [03-windows-link-drag](03-windows-link-drag.md)). Issue #3518, step
S12 of `docs/plans/tracker-parity.md`, in three PRs:

- **#3531, views that name their issues.** A query that is a list of keys at a named place, `key in ("ENG-7","ENG-12") AND place =
  "linear.app/acme/eng"`, or for Plane a `key` array with a `place`. The three clients serve it with their read by key. Units:
  `include/NamedView.h`, `Tracker/NamedIssueView`, `Tracker/TrackerWebAddressPure` (`PlaceId`, the web address of a server),
  `Sync/PaneRowRule` (which saved rows such a pane may show), `GitHubNamedIssues.cpp`, `PlaneNamedIssues.cpp`, and
  `TrackerIssueFetchSummary::UnansweredKeys`.
- **#3541, opening links.** `Tracker/HttpsAuthorityPure` (the strict host grammar, moved out of the Jira reader),
  `Tracker/TrackerLinkGesturePure` (reads and plans links), `Sync/TrackerLinkPlaces.cpp` (the places in the settings),
  `Ui/SmatchetLinkGestureTrackers.cpp` (the stages), `linkgesture::OpenedView` (the view to open, one value for all trackers), the
  fuzz target `fuzz_tracker_links`, and `tests/ui/tracker_link_gesture.test.cpp`, run by `scripts/dev/test-ui-jira-link-gesture.sh`.
- **#3561, archived Linear issues.** Linear's read by key sends `includeArchived: true`, asks for `trashed`, and drops trashed rows.

No command, config key, MCP tool, Lua function or stored format changed, and no virtual was added to a tracker client.

**Verification.** Unit, scripted-server, fuzz and UI tests in the three PRs; Windows and DX12 builds in CI. **Nothing ran against a
live tracker** (A12): see Spawned work. Three planned UI cases were not written: the empty request log for refused addresses (A2), a
paste with a GitHub pane focused (A4), and a view reopened after its place changed (A13). Unit and scripted-server tests cover their rules.

## Key decisions & reasons

**Decided by the user**

- **Scope (2026-12-28):** "Yes, only what is already set up." A link never adds a server, repository, workspace or team, and never changes a
  setting. A link to another place of a configured tracker is counted in the message, with where to change the setting, and nothing is
  sent for it.
- **Bare keys stay Jira's.** Linear and Plane keys look the same, and nothing in the text says which tracker is meant.
- **Sign-off** before the build on 2026-12-29, of the finished work on 2026-12-31. Changed in between: the Linear workspace is the one Linear
  names for the API key; deleted Linear issues are left out and archived parents show in ordinary views; a view of another place "reads no
  issue", since its pane still asks for its field lists.

**A view is a list of keys at a place**

- **Read by key, not search and filter.** GitHub search stops at 1,000 results and Plane walks one project, so an issue past the cap would look
  missing. OR is refused by both query translators. A new field in the saved view would break the views file.
- **The place marks the query and guards it.** It holds the server with port and path, and the repository, workspace and team. A list
  without a place keeps its old meaning. With a place, the query must have exactly the written form, or it is refused before any request:
  a damaged place must never become an unchecked read or a whole-repository read. GitHub's check uses the translator's own tokens
  (`JqlHasConditionOn`), so the two cannot disagree on where a condition starts.
- **The client compares the place just before it sends**, with the address the request will really use. The checks of the gesture only give better
  messages. For Linear the team is part of the place, because its read by key does not look at the configured team. After a workspace is
  renamed, older views of links are refused and must be made again.
- **20 issues per view.** Plane looks up at most 20 keys one by one, and each GitHub pull request costs one request per read. A longer list is
  refused, not cut.
- **An older Smatchet** shows the whole repository, team or project for such a view, with its usual warning. Accepted.

**Rows**

- **A links view never removes a saved row.** A list of keys says nothing about other rows, and "no such issue" is also what an account
  without access gets. The key list for the monitor is an error for such a view, so nothing is reported as having left.
- **One rule for saved rows** (`PaneRowRule`): the place is the current one and the id is a named key. The asked view is set at the one point
  in `TicketSyncService` that every sync request passes, not at each view switch. Its mutex is a leaf, taken inside `activeTicketsMutex_`
  where a roster is written: a rule read before that lock could let one read of the old view through.
- **Recorded ids change only after an answer**, so going offline through a links view loses nothing of the ordinary one.
- **Missing and unanswered are different.** GitHub 404 or 410, no Linear row and a Plane 404 mean missing. A redirect and a Plane project that answers
  403 mean unanswered: the other issues open, and the message says one could not be read. No row at all is never a complete answer.
- **Pull request columns** that only the search fills stay empty in such a view, and in the shared cache until a search runs again. Every read by
  key does that; accepted.

**Links**

- **Text is untrusted.** Limits: 64 KiB, 200 links, 8,192 bytes per link. The shared strict host grammar comes first, then an exact comparison of the
  host and a match of the whole path. A key is rebuilt from checked parts; owner, repository, workspace and team text comes from the
  settings. No text of a link that is not opened reaches a query, a message or the log. `LinkIsOnAnotherSite` is not used: it ignores a
  leading `api.`, `app.` or `www.`, too loose for untrusted text.
- **Tracker links are claimed before the Jira reader runs**, overwritten at the same length with an ordinary address. `/browse/KEY` matches on any
  host there, so a Plane link would otherwise open the dialog for an unknown Jira site. With only Jira set up, the reader gets the
  original text. On a host that is also a Jira site, only a link in its place is claimed.
- **What stays with the Jira reader:** forms the strict grammar refuses, and `?selectedIssue=KEY` on a tracker's server. At most they show
  the dialog about an unknown site, which adds and asks nothing by itself.
- **Counted, not opened:** a number followed by a non-ASCII byte or `...`, a Linear title with an escape or a dot segment, a Plane link with more after
  the key. The number may be cut short, and dropping such a link without a word would break the rule that every link is accounted for.
- **One gesture opens one tracker:** the focused pane's, if it can open something, else the first that can. A tracker plan that fails
  never falls back to Jira.
- **The place is read again** before the view is made and before the pane is filled; a change ends the gesture and closes the pane.

**Linear's archive**

- **All reads by key include archived issues**, because they share one function: re-reads after an edit, parents, and the details of an issue that left
  a view. An offline edit of an issue archived meanwhile is therefore compared and sent. Lists and sub-issues still leave them out.
- **The trash is dropped.** Linear counts a deleted issue as archived; without the check a view would show it as an open one.

**Review conclusions.** Three rounds and a security review before the build: every finding was fixed, except that ordinary Linear views could show rows
of another workspace (since fixed by #3441) and that pull request columns go blank (accepted). `code-review` and `security-review` ran on every
PR. The round after the build found one Medium and four Low: the Plane status of a second project, `ghe.com` links and the repository's
spelling offline were deferred, the missing sheet of live checks was fixed, and the three missing UI cases were accepted. Every round ran
on the authoring harness, so there is no independent score. The files of the last round and the sheet of live checks are in the first commit of
the pull request that closed this item, not in develop's own history.

## Spawned work

- Bugs: [#3586](https://github.com/alexandrosk0/Smatchet/issues/3586) a Plane status picked for an issue of the second project is refused;
  [#3587](https://github.com/alexandrosk0/Smatchet/issues/3587) links to `<name>.ghe.com` are ignored;
  [#3588](https://github.com/alexandrosk0/Smatchet/issues/3588) two servers on one host share their saved issues.
- Backlog: [BL-05](../BACKLOG.md) field lists of a refused view; [BL-06](../BACKLOG.md) English texts of a links view;
  [BL-07](../BACKLOG.md) why an archived Linear issue left its view; [BL-08](../BACKLOG.md) match a pane to its view by tracker too;
  [BL-09](../BACKLOG.md) two UI cases; [BL-10](../BACKLOG.md) two comments.
- Deferred: [DEF-08](../DEFERRED.md) a repository spelled in another case, offline.
- Live checks: `docs/self-improvement/categories/test/2026-12-30-tracker-links-live-qa-not-run.md` has the seven steps.
