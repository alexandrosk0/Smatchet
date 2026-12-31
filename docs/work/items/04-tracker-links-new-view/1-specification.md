# 04 · Open GitHub, Linear and Plane links in a new view — Specification

> Signed off by the user on 2026-12-29, after three review rounds and a security review. Issue #3518.

Step S12 of [tracker-parity](../../../plans/active/tracker-parity.md). Follow-up of
[02-jira-link-drop-paste-view](../../closed/02-jira-link-drop-paste-view.md), which built this for Jira, and
[03-windows-link-drag](../../closed/03-windows-link-drag.md), which added the Windows drag. Both stay as they are.

## Goal

Pasting or dropping links to GitHub, Linear or Plane issues opens those issues in a new pane, as Jira links do today: one
saved `Links: …` view, and one message that says what was opened and what was not.

## Priorities

1. **A link never decides where Smatchet connects.** The text comes from whoever wrote the message. It can only pick
   issues on a tracker that the user has already set up. It never adds a site, changes a setting or moves an account.
2. **Jira links and bare Jira keys behave exactly as today** when no other tracker is set up.
3. **Every link is accounted for.** A link to a tracker the user has set up is opened, or the message says why not.
4. Offline-first: the pane opens on the cached rows of the named issues, with the freshness cue.

## Terms

- **Tracker link**: an `https` address of one issue on GitHub, Linear or Plane.
- **Configured tracker**: a tracker with an address and a token in Preferences.
- **Own place**: what the settings name on that tracker. GitHub: server and repository. Linear: workspace and team.
  Plane: server and workspace.

## Behaviour

### B1. Which links are read

| Tracker | Address | Key |
|---|---|---|
| GitHub | `https://<server>/<owner>/<repo>/issues/<n>` and `…/pull/<n>` | `owner/repo#n` |
| Linear | `https://linear.app/<workspace>/issue/<TEAM-n>`, with or without a title after it | `TEAM-n` |
| Plane | `https://<server>/<workspace>/browse/<PROJ-n>` | `PROJ-n` |

1. A query, a fragment (a link to one comment) and a trailing slash are ignored.
2. The host is read by the strict grammar that Jira links use: no login part, no escapes, no non-ASCII bytes, `https`
   only. A link that fails it is not a tracker link.
3. The rest of the address is read just as strictly. A key is rebuilt from its checked parts. No other text of the link
   reaches the query, the view's name, a message or the log.
4. Every other address on those servers (a project, a commit, a Plane address with only ids) is not a tracker link.
5. A self-hosted Plane that lives under a path, such as `https://<server>/plane/`, is read with the path that
   Preferences name. A server set up with `http` never matches.

### B2. Which links are opened

1. A link is opened only when it is in the tracker's own place. Hosts, owners, repositories, workspaces and team keys
   compare without regard to case.
2. A link to a configured tracker outside its own place is not opened, and nothing is sent for it. The message counts
   such links, says that they are for another repository, workspace or team than the one that is set up, and names the
   place to change it: Preferences > Tracker. It does not repeat the address in the link.
   A link on `github.com` or `app.plane.so` also counts as outside when that tracker is set up for another server. Any
   other server is an ordinary web address.
3. A tracker that is not configured is ignored, as other web addresses are today: in a Jira-only setup nothing
   changes.
4. Linear's workspace is the one Linear itself names for the API key, not the address typed in Preferences. While Smatchet
   does not know it yet it cannot tell whose issue a link names, so it does not open Linear links, and the message says to
   refresh a Linear view while online. When the settings know the team only by its id, the message points to the team key.
   (Changed after sign-off: #3441 made the workspace known, and a typed address may not match the token.)
5. Smatchet never offers to add a repository, workspace or team from a link.

### B3. One gesture opens one tracker

1. When the text has links for several trackers, the focused pane's tracker wins if any link that can be opened is on
   it. Otherwise the first link that can be opened decides.
2. The message counts the links left out. The user can focus a pane of the other tracker and paste again.
3. Among Jira sites, today's rules decide. A Jira link that would open the Add site dialog does not count as one that can
   be opened, so it loses to a link that can be; alone, it opens the dialog as today.
4. Bare keys such as `BLOOP-109` stay Jira only. Linear and Plane keys look the same and nothing in the text says which
   tracker is meant. When a link opens, bare keys in the same text are left alone.

### B4. The view

1. The pane shows exactly the named issues, open or closed, pull requests included when a link names one. Parents and
   sub-issues are not added (a Jira link view does add them; that stays). An archived Linear issue shows like any other;
   a deleted one, which Linear keeps in its trash for a while, is reported as not returned. (Changed after sign-off:
   the trash; and an ordinary Linear view now shows the parent of a listed issue even when that parent is archived.)
2. The same set of links, in any order, finds the same saved view again.
3. The view belongs to the tracker of its links. It works like any other view: refresh, edit, reopen after a restart.
4. An issue that does not exist or that the account may not see is missing from the pane, and the message says how many of
   the issues came back. A failed request is reported as a failure, never as a missing issue.
5. An issue that the tracker does not answer for, such as a GitHub issue moved to another repository, is reported as one
   that could not be read. The others still open. Linear and Plane report a moved issue as not returned.
6. A view reopened after the settings changed to another server, repository, workspace or team shows no issues, reads
   none and says why. (Changed after sign-off: it said "sends nothing", but the pane still asks for its field lists.)
7. A `Links: …` view never removes anything from the local cache. Filters cannot be added to it; its list is fixed.

### B5. Safety while it runs

1. The settings are read again just before the pane opens. If the tracker's own place changed in the meantime, nothing is
   opened and the message says so.
2. The limits of the Jira gesture apply: 64 KiB of text, 200 links, 8,192 bytes per link. One view
   holds at most 20 issues; the message counts the rest.
3. Opening links sends only read requests, to the configured server, for the named issues, the titles of
   their parents, and the lists of states and fields that every view reads.
4. A Linear view of links is read only with an API key of the workspace it was made for.
5. Paste and drop are accepted under the same conditions as today: no text field in use, no dialog open, no gesture still
   running.

### B6. Wording

Texts that say "Jira links" become neutral, in English and French, when the links are not Jira's. The keyboard guide lists
the new addresses.

## Out of scope

- Adding a repository, workspace, team or server from a link.
- Several repositories, workspaces or teams per tracker.
- Bare keys for GitHub, Linear and Plane, including `owner/repo#12` as plain text.
- Plane addresses that hold only ids: turning one into a key needs a request for each link.
- A command that opens links. It would let automation feed untrusted text into the gesture.

## Acceptance criteria

- **A1** Each address form in B1 opens its issue, with and without a query, a fragment and a trailing slash.
- **A2** A look-alike host, a login part, `http`, an escape in the path, another port and an overlong key each open nothing
  and send nothing.
- **A3** A link to another repository, workspace or team opens nothing and sends nothing. The message counts it, gives the
  reason and points to Preferences > Tracker.
- **A4** Text with GitHub and Jira links opens the focused pane's tracker, and the message counts the others.
- **A5** The existing Jira tests of items 02 and 03 pass unchanged.
- **A6** Several links on one tracker give one view with exactly those issues, closed ones included; other issues of the
  repository, team or project never appear.
- **A7** The same links in another order reuse the saved view.
- **A8** Offline, cached issues show at once with the freshness cue. Issues that are not cached are not reported as missing.
- **A9** A settings change between paste and opening opens nothing on the new place.
- **A13** A view reopened after its place changed reads no issue. No sync of a links view deletes a cached row, whatever
  the tracker answers.
- **A10** Linear links open nothing while the workspace of the API key is not known, and the message says how to change that.
- **A11** The link reader is fuzzed for all four trackers. No token and no text of a rejected link reaches a log.
- **A12** Manual, with test accounts: one real link per tracker opens its issue.

## Decisions by the user

- **Q1, scope (2026-12-28):** "Yes, only what is already set up" (B2).
- **Q2, bare keys:** Jira only (B3.4), confirmed at sign-off.

## Open questions handed to design

- **How a view names several issues.** Linear's and GitHub's queries take one key, and Plane's list is filtered after it
  is read. All three clients can already read a list of keys by another call; design decides whether a view uses it.
- **Pull requests.** How a view that names one shows it, since a GitHub view leaves them out by default.
- **Shared code.** `jira_links` stays as it is; only its host grammar and the reading of one web
  address move to a shared place.
- **Reopened views.** A Linear or Plane key does not name its workspace, so a view reopened after a settings change could
  show another workspace's issue with the same key (compare DEF-03).
