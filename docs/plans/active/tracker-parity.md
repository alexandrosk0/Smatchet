# Plan — Tracker parity: GitHub, Plane and Linear next to Jira

> **Slug**: `tracker-parity` (matches this file's basename without `.md`).
>
> **Status**: `active` — audit done, waiting for the user's approval. No product code changes before that.
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

The user asked to "check the parity of github, plane and linear panels with jira and create a plan to make any recent added functionality universal and not jira specific if possible". Most features of the last eight weeks (mentions, attachments, the link gesture, left-view reasons, delta sync) were built on shared seams, but only `JiraClient` implements them. The audit also found that several older basics lose data or are refused on the other trackers. Those come first, because a new feature on top of a create that does not work helps nobody.

After this lands: a GitHub, Plane or Linear user can create, edit, comment on and open issues without silent data loss, gets the recent features wherever the service offers them, and gets a clear refusal where it does not.

**How the audit was done.** The code was read at develop `213aac28`. Nothing was built, run or sent to a live tracker, so every defect below is a code-reading result, and each slice starts with a test that shows it. Paths without a prefix are under `Source/Core/src/`; `include/` means `Source/Core/include/`.

**Service facts.** The vendor docs sites (docs.github.com, developers.plane.so, linear.app) were blocked from the audit session. Facts marked **[src]** were read in the vendor's own files on GitHub: GitHub's REST description and GraphQL schema, Linear's SDK schema, and the source of Plane's open-source Community Edition (CE). Facts marked **[search]** come from a search summary of the official page and must be re-checked by the slice that uses them. Plane Cloud can differ from CE.

### Parity table

Works / Partial / Missing / n/a (the service has no equivalent). "D" numbers refer to the defect list below.

| Capability | Jira | GitHub | Plane | Linear |
|---|---|---|---|---|
| Grid, saved views, cached rows | Works (`include/Tracker/JiraClient.h:140`) | Works (`include/Tracker/GitHubClient.h:66`) | Works (`include/Tracker/PlaneClient.h:45`) | Works (`include/Tracker/LinearClient.h:57`) |
| Query language | Full JQL | Partial: AND-only subset of JQL (`Tracker/GitHubQueryFromJql.cpp:330`) | Partial: project and one key only (`Tracker/PlaneIssueSearch.cpp:504`, `Tracker/PlaneIssueMappingPure.cpp:222`) | Partial: AND-only, no `key`, no dates (`Tracker/LinearQueryFromJql.cpp:284`) |
| Search suggestions, facet chips | Works | Works | Missing: chips disabled (`Ui/SmatchetGridFacetChipsUi.cpp:388`) | Works |
| "Open in browser" for a view | Works | Wrong URL (D10) | Disabled (`Ui/SmatchetViewsDashboardUi.cpp:544`) | Wrong URL (D10) |
| Open one issue in the browser | Works (`JiraClient.h:105`) | Works (`GitHubClient.h:86`) | Works (`PlaneClient.h:66`) | Works from the row's cached `url` (`Tracker/LinearClient.cpp:364`) |
| Create issue (row, quick create) | Works | Broken (D1, D2) | Partial (D4) | Broken (D1) |
| Edit title, description | Works | Works (`Tracker/GitHubClient.cpp:421`) | Works (`Tracker/PlaneFieldCatalog.cpp:436`) | Missing: read-only (D7) |
| Edit status | Works, workflow-aware (`JiraClient.h:116`) | Partial: open / closed typed as text, no close reason (`Tracker/GitHubMutationPure.cpp:113`) | Works | Works |
| Edit assignee | Works | Partial: text box, drops co-assignees (D3) | Broken (D3, D4) | Works, first 50 members only (D7) |
| Edit labels | Works | Partial: text box, no picker (`GitHubClient.cpp:425`) | Works | Works, first 50 labels only (D7) |
| Edit priority | Works | n/a | Partial: text box; clearing sets "medium" (D4) | Works |
| Sprint / cycle / milestone | Works (`JiraClient.h:88`) | Partial: milestone as text (`GitHubClient.cpp:429`) | Broken (D4) | Partial: cycle shown, not editable (`Tracker/LinearIssueMappingPure.cpp:142`) |
| Custom fields | Works | Partial: Projects v2 fields shown | Broken: offered, then refused (D13) | n/a |
| Dates, estimate | Works | n/a on plain issues | Missing; the service has them [src] | Missing; the service has them [src] |
| Bulk edit, paste, undo | Works | Works per editable field | Works per editable field | Works per editable field |
| Bulk update from a file or Lua, by key | Works (`JiraClient.h:63`) | Missing (`Tracker/IssueCreatePipeline.cpp:338`) | Broken: resets fields left out (D4) | Missing |
| Comments: read | Works (`JiraClient.h:220`) | Works (`GitHubClient.h:111`) | Works (`PlaneClient.h:96`) | Missing (`include/ITrackerCollaboration.h:47` default) |
| Comments: post, and queue when offline | Works | Works | Partial: a replay after a restart is refused (D5) | Broken offline (D6) |
| @-mentions | Works (`JiraClient.h:51`) | Missing; possible [src] | Missing; undocumented, user decided "off" | Missing; possible [search] |
| Attachments: upload, list, drop, paste | Works (`JiraClient.h:79`) | n/a: no public upload API [src] | Missing; possible [src] | Missing; possible [src] |
| Watch | Works (`JiraClient.h:127`) | Missing; own subscription only [src] | Missing; v2 API only [search] | Missing; possible [src] |
| Votes | Works (`JiraClient.h:134`) | n/a (reactions differ) | v2 API only [search] | n/a |
| Worklog | Works (`JiraClient.h:222`) | n/a | Paid plans only [search] | n/a |
| Parent and children | Works (`JiraClient.h:166`) | Missing; sub-issues exist [src] | Missing: `parent` not read; CE has no children call [src] | Missing; possible [src] |
| Links dropped or pasted into a new view | Works (`Ui/SmatchetLinkGestureUi.cpp:46`) | Missing | Missing | Missing |
| Left-view reasons | Works (`JiraClient.h:148`) | Missing (generic reason shown) | Missing | Missing |
| Cheap refresh (delta) | Works (`JiraClient.h:184`) | Partial: changed-since only | Partial: filter ignored by CE (D14) | Missing: full read each poll |
| User activity window | Works | Works (`GitHubClient.h:122`) | Works (`PlaneClient.h:118`) | Missing (`Tracker/LinearClient.cpp:117`) |
| Annotate: find a person and assign | Works | Missing: no user search (`Ui/AnnotateAnalysisUi_Modals.cpp:57`) | Missing | Missing |
| Preferences, setup | Works, several sites | Works, one repository (`Ui/SmatchetPreferencesUi.cpp:620`) | Works, one workspace | Works, one team |
| CLI, palette, MCP, Lua | Works | Partial: follows the rows above | Partial | Partial |

Commands need no separate work: all front-ends run the same registry and services, so `users.watchers`, `users.votes` and `ticket.add_worklog` already return "not supported by this backend" when online (`Commands/Builtin/BuiltinCommands_Users.cpp:34`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp:134`).

### Defects found

- **D1 — create is refused on GitHub and Linear.** `AppController::GetRequiredFieldSet` clears the issue-type requirement for Plane only (`AppController_IssueCreateOffline.cpp:92`), and it reads the global configuration. `IssueDraftHelpers::MissingRequiredFields` (`Tracker/IssueDraft.cpp:193`) then reports "Issue Type", a field those catalogs do not have. The row draft (`Ui/SmatchetNewIssueDraftUi.cpp:429`), quick create (`Ui/SmatchetQuickCreateIssueUi.cpp:430`) and offline replay (`Sync/OfflineQueueService.cpp:1705`) are affected. Only the hand-edited `default_issue_type_*` keys avoid it. `ticket.create` passes because it defaults the type to "Task". On Linear a second refusal follows: create needs the team id (`Tracker/LinearIssueMutation.cpp:176`), while setup accepts a team key alone (`Tracker/TrackerSetupPure.cpp:68`).
- **D2 — GitHub create drops the assignee and milestone.** It reads the draft key `assignees`; the field id is `assignee` (`GitHubClient.cpp:985`).
- **D3 — co-assignees are lost.** GitHub asks for `assignees(first: 1)` (`Tracker/GitHubIssueSearch.cpp:80`, `:99`) and maps one (`Tracker/GitHubIssueSearchMapping.cpp:173`), and Plane maps `assignees[0]` (`PlaneIssueMappingPure.cpp:56`). A write replaces the whole set (`GitHubMutationPure.cpp:122`), so changing the one name shown removes the others.
- **D4 — Plane writes use names the API does not have.** `assignee`, `cycle` and `properties` (`Tracker/PlaneIssueMutation.cpp:229`, `:240`, `:455`, `:491`, `:501`) are not fields of CE's serializer, which wants `assignees` and a separate cycle call [src]. Unknown names are normally ignored with a success reply, so the edit would look saved until the next sync. That last step is framework knowledge, not a test. Create leaves out labels and sends the parent's visual key where a UUID is needed (`:487`). `BuildUpdatePayload` reuses the create payload (`:507`), so an update that leaves out priority resets it to "medium" (`:474`) and one that leaves out the summary sends an empty title.
- **D5 — Plane edits and comments cannot replay after a restart.** The key-to-UUID map lives in memory. A miss is a permanent `InvalidRequest` (`PlaneIssueMutation.cpp:98`, `:545`).
- **D6 — a Linear comment written offline can be refused instead of queued.** `AddIssueCommentPlain` turns every failure into `InvalidRequest` (`LinearIssueMutation.cpp:247`, `:258`), which breaks Pillar 6.
- **D7 — Linear title and description cannot be edited, and pickers stop at 50 entries.** The catalog has five fields (`LinearClient.cpp:518`), and an unknown field is drawn read-only. The option lists have no `first:` (`:488`), and Linear's default page is 50 [src].
- **D8 — the shared create step sends a Jira-shaped status to every tracker** (`IssueCreatePipeline.cpp:58`). GitHub rejects it, Plane ignores it, Linear logs a false warning.
- **D9 — User Info "set query" fails outside Jira and GitHub.** `Ui/SmatchetUI.cpp:1554` compares with `"plane"`; the key is `"Plane"`. Linear's translator has no `key` clause.
- **D10 — "Open in browser" builds a Jira address for a GitHub or Linear view** when a Jira domain is configured (`Ui/SmatchetViewsDashboardUi.cpp:539-552`), under the label "JQL".
- **D11 — a worklog or watch is queued offline for trackers that have none**, then rejected on replay (`Sync/PendingActionQueueService.cpp:71`).
- **D12 — no audit pair** for Plane creates and updates or Linear updates.
- **D13 — Plane custom fields are offered as editable** (`PlaneFieldCatalog.cpp:511-545`) **and then refused** (`PlaneIssueMutation.cpp:246`).
- **D14 — Plane's `updated_at__gte` filter is ignored by CE** [src] (`PlaneIssueSearch.cpp:240`). There are no false change notices, but each poll reads the whole project, and past the probe cap the monitor stops reporting.

### Recent work that is Jira-only

| Feature (merged PRs) | Seam | What is missing elsewhere |
|---|---|---|
| @-mentions (#2791) | Neutral: `SupportsMentions` plus the `[@Name](mention:<id>)` token | User search and a converter per client → S8 |
| Attachments (#2710 to #2797, open #2816) | Neutral: `SupportsAttachments`, `UploadIssueAttachment`, `ListIssueAttachments` | Linear and Plane uploads → S10, S11 |
| Links into a new view (#2719, #2756) | Jira-only by design: `Tracker/JiraLinkGesturePure.h`, `KnownJiraProjects.cpp:119` | Recognition and multi-key views → S12 |
| Left-view reasons (#2407), delta sync | Neutral virtuals, Jira implements | → S13 |
| Bulk status offers allowed moves only (#2488), status merging (#2410) | Neutral flag / Jira data | Nothing: the other services have no workflow graph |
| Several sites (#2659, #2667) | Jira configuration | Not planned; Issue #2445 covers Jira panes |

Other places that assume Jira: catalog fixups run for every tracker but Plane (`AppController_CatalogAndFieldEdit.cpp:1350`; harmless, they supply the Comments column); query suggestions have only `JiraJql` and `PlaneFilter` (`Ui/SmatchetViewsDashboardUi_widgets.cpp:329`), so GitHub and Linear views run a user search that always fails; the grid search box never recognises a Plane key (`include/Ui/GridSearchInputClassifier.h:86`); annotate and network-usage texts say "Jira" (`Ui/AnnotateAnalysisUi_Window.cpp:434`, `Ui/SmatchetPerfUi.cpp:353`). ADF is built only inside Jira payloads, plus the D8 step. No capability flag defaults to on.

## Approach

Fix each concrete client first (S1 to S4), then make the shared code honest (S5, S6), then bring over the recent features one tracker at a time (S7 to S13). The shared seams already fit: most work is implementing existing virtuals, not adding new ones. Five small virtuals are added, each used at once by at least two trackers or needed to stop a wrong refusal or a doomed queue row.

The trade-off: some features stay different on purpose. GitHub gets no attachments and no worklog, and reactions are not presented as votes.

## Interface contracts

All are C++14, with a default that means "not offered". Approving this plan approves exactly these.

```cpp
// include/ITrackerIssueMutations.h
/// True when a create must name an issue type.
virtual bool RequiresIssueType() const { return false; }

// include/ITrackerCollaboration.h
virtual bool SupportsWorklog() const { return false; }
/// True when AddIssueWatcher works. A watcher list may still be unavailable (GitHub).
virtual bool SupportsWatch() const { return false; }

// include/ITrackerIssueReader.h
/// The service's own search page for a view query; empty when there is none.
virtual std::string BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const { return {}; }
/// A view query, in this tracker's syntax, that returns exactly this issue; empty when it cannot be written.
virtual std::string BuildIssueKeyQuery(const TrackerConfig& cfg, const std::string& issueKey) const { return {}; }
```

| Member | Implemented by | Path to its use |
|---|---|---|
| `RequiresIssueType` | Jira: true | `IssueCreatePipeline::Run` holds the target client and uses `required.RequiresIssueType && client.RequiresIssueType()`; this covers replay. `AppController::GetRequiredFieldSet` reads it from the backend instead of the configuration, for the row draft and quick create. |
| `SupportsWorklog` | Jira: true | `CanSend` in `PendingActionQueueService.cpp`, reached from `SubmitOrQueue` and replay |
| `SupportsWatch` | Jira: true; GitHub and Linear in S9 | Same as above |
| `BuildQueryBrowseUrl` | Jira, GitHub | A new `AppController` accessor replaces the static `BuildJqlSearchUrl`; read by the views dashboard |
| `BuildIssueKeyQuery` | All four | `Ui/SmatchetUI.cpp:1554`, through the **target pane's** backend. It takes `cfg` because Plane's query also carries the project. |

Existing virtuals gain real bodies: `FetchIssueComments`, `UploadIssueAttachment`, `ListIssueAttachments`, `SearchUsersByQuery`, `AddIssueWatcher`, `FetchIssueWatchers`, `BuildUpdatePayload`, `FetchChildrenOfKeys`, `FetchIssuesChangedSince`, `ProbeIssueExists`, `FetchIssueFieldChanges`.

**Deliberately not added:** a comment-read flag (Linear, the only gap, implements it); a votes flag (the column exists only where the catalog has it, and the command already refuses clearly); a user-search flag (S8 gives all four a search); a link-recognition interface (see S12); issue-type, component or multi-site abstractions.

No MCP schema, Lua binding, configuration, view-storage or SQLite format changes.

## Files to modify

Grouped by slice; tests are in § Verification.

1. **S1**: `Source/Core/include/ITrackerIssueMutations.h`, `Source/Core/include/Tracker/JiraClient.h` (flag); `Source/Core/src/Tracker/IssueCreatePipeline.cpp` (requirement check; status through `client.BuildFieldPayload`); `Source/Core/src/AppController_IssueCreateOffline.cpp` (ask the backend); `Source/Core/src/Tracker/GitHubClient.cpp` (`assignee`, milestone); `Source/Core/src/Tracker/LinearIssueMutation.cpp` (team id from the key).
2. **S2**: `Source/Core/src/Tracker/PlaneIssueMutation.cpp`, `Source/Core/src/Tracker/PlaneFieldCatalog.cpp`, `Source/Core/include/Tracker/PlaneClient.h`.
3. **S3**: `Source/Core/src/Tracker/GitHubIssueSearch.cpp`, `Source/Core/src/Tracker/GitHubIssueSearchMapping.cpp`, `Source/Core/src/Tracker/GitHubClient.cpp`, `Source/Core/src/Tracker/PlaneIssueMappingPure.cpp`, `Source/Core/src/Tracker/PlaneFieldCatalog.cpp`.
4. **S4**: `Source/Core/src/Tracker/LinearClient.cpp`, `Source/Core/include/Tracker/LinearClient.h`, `Source/Core/src/Tracker/LinearIssueMutation.cpp`, `Source/Core/src/Tracker/LinearIssueMappingPure.cpp`, `Source/Core/src/Tracker/LinearMutationPure.cpp`.
5. **S5**: `Source/Core/include/ITrackerCollaboration.h`, `Source/Core/include/Tracker/JiraClient.h`, `Source/Core/src/Sync/PendingActionQueueService.cpp`.
6. **S6**: `Source/Core/include/ITrackerIssueReader.h`, the four client headers and sources, `Source/Core/src/Tracker/LinearQueryFromJql.cpp`, `Source/Core/include/AppController.h`, `Source/Core/src/AppController_CatalogAndFieldEdit.cpp`, `Source/Core/src/Ui/SmatchetUI.cpp`, `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`, `Source/Core/include/Ui/GridSearchInputClassifier.h`, `Source/Core/src/SmatchetLocalization.cpp`.
7. **S7**: `Source/Core/src/Tracker/GitHubClient.cpp`, `Source/Core/src/Tracker/GitHubMutationPure.cpp`, `Source/Core/src/Tracker/LinearIssueMutation.cpp`, `Source/Core/src/Tracker/LinearMutationPure.cpp`.
8. **S8, S9**: the three client headers and sources; `Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp` and `Source/Core/src/SmatchetLocalization.cpp` for the Jira-worded texts.
9. **S10, S11**: `Source/Core/src/Tracker/LinearIssueMutation.cpp` and `Source/Core/src/Tracker/PlaneIssueMutation.cpp`, or one companion file per client if the 1,200-line ceiling is near.
10. **S12**: settled by its own work item.
11. **S13**: the three clients' search and mapping files.
12. **Docs**: `Source/Core/src/Tracker/AGENTS.md` and `Source/Core/src/Tracker/CONTEXT.md` (new flags; the glossary still says a Plane key is a UUID and does not list Linear), `docs/guides/mcp.md` and `docs/guides/cli.md` where a command's answer changes, `docs/guides/parent-hierarchy.md` in S13.

## Existing utilities reused

- `TrackerFieldFamily::UserMulti` (`include/TrackerFieldSchema.h:18`): already drawn as a multi-select (`TicketGridModel.cpp:77`) and stored as comma-joined names, so S3 needs no new type.
- `RunLinearMutation`'s `outClassified` (`LinearIssueMutation.cpp`): the create path already keeps the error kind; S4 uses it for comments.
- `ResolveCatalogTeamId` (`LinearClient.cpp:477`): turns a team key into the id create needs.
- `PlaneCommentMappingPure` and `GitHubCommentMappingPure`: the pattern for Linear's comment mapper.
- `PendingActionQueueService` and `AttachmentStagingStore`: queueing, claims and staged copies already work for any client that implements the upload.
- `smatchet::ui::composer` (`Ui/SmatchetComposerAssist.cpp`): the mention popup turns on through `SupportsMentions` alone.
- `BackendAuditTrail::AppendBegin` / `AppendResult`, as used by `GitHubClient.cpp`.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted. A slice that would take a file over 1,200 lines adds a companion file in the same PR.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: no per-frame work is added. S3 and S7 make more cells multi-selects, so they are re-measured.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: every new request runs on existing sync, catalog, queue or upload workers.
- **Pillar 3 (never crash)**: replies are parsed only through `json_safe::ParseBounded`; pagination loops have page caps.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: existing widgets only; pickers are easier to use by keyboard than exact text.
- **Pillar 6 (offline-first)**: improved by D5, D6 and D11. New option lists come through the saved field catalog, so they show offline. A failed list read keeps the last list and never saves an empty one.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

This PR is docs-only. The slices touch `Source/Core/`:

1. **PR-fast CI** — **fires**. S3 and S7: `cell-edit-burst` and `priority-grid-scroll`. S5 and S13: `concurrent-sync`. S6: `idle`. The rest: the `idle` fallback of `scripts/dev/perf-scenario-map.json`.
2. **Pillar 2 static scanner** — **fires** for each new request: worker only, with `/* PILLAR2_WORKER_ONLY */ // est-latency: <N>ms`.
3. **Dispatcher drain** — N/A: `MainThreadDispatcher::Drain()` is not touched.
4. **Visible-cue bucket-E harness** — N/A: no new blocking path; comments and uploads already have cues.
5. **Marker inventory** — N/A: no new markers.

**Pre-push local check**: `docs/guides/perf-workflow.md` Step 7 against the named scenarios. **Override**: none expected.

## Risks / non-goals

- **Plane's real behaviour is unproven.** CE source is not Plane Cloud, and no live server was used. Mitigation: S2 sends only documented v1 fields; one live check of S2 happens before S11.
- **A repeated comment on Linear.** Once a comment can be queued, a lost reply may mean it was posted. The queue's duplicate check needs `FetchIssueComments`, so both ship together in S4.
- **Worklogs and watches already queued for a tracker without them.** Today they are archived after a rejected send. With the new check, replay would skip them forever; S5 archives them with a reason instead, visible in the Offline Queue panel.
- **First sync after S3** changes the assignee text of issues with several people. The change monitor must not report that as someone's edit: S3 checks `TicketChangeDiffPure`, the facet chips and the saved filters. A display name with a comma cannot be stored in the joined form; GitHub logins cannot contain one, and S3 tests the Plane case.
- **S1 changes a shared step that Jira uses.** A test fixes Jira's current status payload first.
- **Presigned uploads** send files to an address the service returns. S10 and S11 need `security-review`: https only, no tracker credentials to the storage host, size limit before reading, as in #2858.
- **Dual target.** No GLFW or OpenGL; every slice builds `SmatchetCore_DX12`.
- **Non-goals:** reactions as votes; GitHub uploads through its undocumented endpoint; workflow transitions for services without them; several sites for the other trackers; the Plane v2 API.

## Implementation handoff

One PR per slice, tests first. All slices also touch `tests/`; the owner is Tracker unless stated.

| Slice | User value | Depends on | Risk |
|---|---|---|---|
| **S1** Create works on GitHub and Linear (D1, D2, D8) | High: broken today | — | Medium: shared create step |
| **S2** Plane writes are correct (D4, D5, D12, D13) | High: edits lost | — | Medium: no live test |
| **S3** Several assignees (D3) | High: people removed | S2 | Medium |
| **S4** Linear title, description, comments (D6, D7, D12) | High | — | Low |
| **S5** No queueing of unsupported actions (D11). *Owner: Sync*; two flag declarations in Tracker | Medium | — | Low |
| **S6** Right query and right browser page (D9, D10). *Owner: Ui*; one PR because the virtuals have no other use | Medium | #2816 merged | Low |
| **S7** GitHub pickers; update by key on GitHub and Linear | Medium | S1, S3 | Low |
| **S8** User search and @-mentions on GitHub and Linear; user search on Plane | High: recent feature | S4 | Medium |
| **S9** Watch on GitHub and Linear | Low | S5 | Low |
| **S10** Attachments on Linear | High: recent feature | S4, #2816, live test account | High |
| **S11** Attachments on Plane | High: recent feature | S2, #2816, live test account | High |
| **S12** Links into a new view for the other trackers. *Owner: Ui* | Medium: recent feature | S6 | High: untrusted text |
| **S13** Parents, cheaper refresh, left-view reasons, Linear activity; one PR per tracker | Medium | S3, S4 | Medium |

S1, S2, S4 and S5 touch different clients and can run side by side, except that S1 and S4 share `LinearIssueMutation.cpp`; the second one rebases.

**Decisions already taken per slice**

- **S1**: the status step builds its value with `client.BuildFieldPayload` and `client.UpdateIssueFields`, so each tracker gets its own shape. Clients that already set the status in create accept the same value again. GitHub cannot create a closed issue, so there the step is needed.
- **S2**: send `assignees`, `labels`, `type_id` and a UUID `parent`; clearing priority sends `none`; priority gets its five options; the cycle goes through `cycles/{id}/cycle-issues/`, and `BuildFieldPayload` must not mix it with other fields. An update contains only fields present in the draft. An unknown key is looked up with `GET work-items/<KEY>/`, and a network failure there stays retryable. Custom fields become read-only, and a create that carries one is refused with a message, until a live check of the values endpoint (question 4).
- **S3**: GitHub reads up to 10 assignees, which is GitHub's own limit per issue (to be re-checked by the slice), and uses `UserMulti` with options from `GET /repos/{o}/{r}/assignees`. If the options are missing the cell stays a text box, which already accepts a comma list. If an issue has more assignees than were read, the cell is read-only, so nobody is removed unseen.
- **S4**: catalog gains title and description; option lists use `first: 250` and follow the next page up to a cap; `IssueCreatePipeline` is untouched. Due date, estimate and cycle join as editable fields if the PR stays small, else as S4b.
- **S5**: the refusal names the action and the tracker. Old rows are archived with that text.
- **S6**: an empty address disables the button. The label is "Query" for GitHub and Linear. Linear's translator learns `key`. The search box recognises `PROJ-12` on Plane.
- **S7**: options for labels, milestones and open / closed come from the repository; `BuildUpdatePayload` includes only fields present in the draft.
- **S8**: search reads the project's member list and filters it. GitHub turns the token into `@login`; Linear looks up the person's profile address on the sending worker, and the slice re-checks that rule in Linear's docs. Each client converts tokens before sending, then sets `SupportsMentions`. Plane keeps `false`. GitHub and Linear query suggestions then find people too.
- **S9**: GitHub can only subscribe the signed-in user and has no list, so its list call stays unsupported.
- **S10, S11**: implement `UploadIssueAttachment` and `ListIssueAttachments`; drop, paste, queue and previews follow without UI work. Linear's address expires after one minute [src], so it is requested right before each upload. Previews must send credentials only where the service needs them.
- **S12**: the user-gated loop applies (`docs/work/items/`), because it opens new handling of untrusted text. Starting point: recognise a link only when its host and repository, workspace or team match the tracker already configured; never add a site or an account from a link; keep `jira_links` as it is and move only the authority grammar to a shared place. It needs queries that name several keys: Linear by `number`, Plane by a key list, GitHub by separate handling because its search has no key list.
- **S13**: map `parent` as `"KEY - Summary"` through `ParentHierarchyPure`; Linear gets `updatedAt` filtering and `issue.history`; GitHub gets sub-issues and timeline events; Plane filters `updated` in the client and stops paging once an ordered page is older than the window.

**Open PRs in the same files**: #2816 (`include/AppController.h`, `SmatchetLocalization.cpp`, `tests/support/FakeTrackerClient.h`) before S6, S10 and S11; #2820 owns the new-issue and quick-create pickers, so S1 is re-tested on top of it; #2835 and every slice touch `tests/CMakeLists.txt`; #2861 adds second-tracker panes to the UI tests, which S6 uses.

## Verification

- **Test-first (keep this bullet)**: each slice starts with a tests-only commit on unchanged code. S1: `tests/Core/IssueCreatePipelineIntegration.test.cpp` (Jira's status payload; the refusal without a type), `tests/Core/GitHubIssueMutationHttp.test.cpp`, `tests/Core/LinearIssueMutationHttp.test.cpp`. S2: `tests/Core/PlaneIssueMutationHttp.test.cpp`, whose `properties` case is changed on purpose. S3: `tests/Core/GitHubIssueSearchMapping.test.cpp`, `tests/Core/PlaneIssueMappingPure.test.cpp`. S4: `tests/Core/LinearIssueMutationHttp.test.cpp:246`. S5: `tests/Core/PendingActionQueueService.test.cpp`. S6: `tests/Core/LinearQueryFromJql.test.cpp`. S7: `tests/Core/GitHubMutationPure.test.cpp`, `tests/Core/LinearMutationPure.test.cpp`.
- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: every request body and reply mapper through the local HTTP fixtures (`tests/support/FakeGitHubFixture.h`, `tests/support/FakePlaneFixture.h`). Must-have cases: read, edit and write an issue with three assignees; a Plane edit after a restart; a Linear comment with the network down is queued and replays once; a 200 reply with GraphQL errors is not success; pagination caps; a mention token becomes the right text. Each flag: `false` by default, `true` where offered.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: S1 creates a row on the second-tracker pane; S4 opens Linear comments through `tests/ui/linear_deterministic_backend.test.cpp`; S6 checks the button and label; S10 reuses `attachment_comments` from #2816. The existing backlog entry `2026-12-05-bucket-e-has-no-github-or-linear-grid-pane` is closed by #2861; if that PR does not land, S1 takes it over.
- **Bash-driver scenario / screenshot / sanitizer**: the sanitizer build for S1, S2, S10 and S11; `bash scripts/dev/test-ui-offline-first.sh` for S4 and S5.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `bash scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: see § Stress-test record.
- **Manual residue**: live checks of Plane (S2, S11), Linear (S10) and GitHub mentions (S8) need accounts. Automation is tracked by `docs/self-improvement/categories/tooling/2026-08-03-credentialled-setup-smoke.md`.

### Stress-test record

Run by the author against `Source/Core/src/Tracker/CONTEXT.md`, the leaf rules and the code; the questions meant for the user are in § Open questions.

| Question | Answer |
|---|---|
| Does "watch" mean the same everywhere? | No. On GitHub it is the user's own notification setting, so the flag covers adding a watch only. |
| Is a cycle a sprint? | Yes in this code: Plane maps cycles to the `sprint` field. Linear currently shows `cycle`; S4 keeps that id so saved views do not break. |
| Do reactions count as votes? | No; different meaning, not merged. |
| What does storage look like for queued actions? | Rows of `pending_actions` by `kind`, with a `pending_actions_dead` twin (`Persistence/LocalCacheManager.cpp`). S5 needs no schema change. |
| Can the create fix live in `GetRequiredFieldSet` alone? | No: offline replay passes no backend to it, so the pipeline must check too. |
| Is an ADR needed? | No: each virtual follows the existing flag rule and is easy to undo. |

## Open questions

Each has a default, so approval of the plan alone is enough to start S1 to S7.

1. **User — order.** Fix broken basics (S1 to S7) before the recent features (S8 to S13)? *Default: yes.*
2. **User — test accounts.** Can throwaway Plane, Linear and GitHub accounts be provided? *Default: S1 to S9 ship on fixtures; S10 and S11 wait for a live check.*
3. **User — Plane mentions.** The markup is undocumented, and CE sends no notification for a comment made through the API [src]. *Default: stay off, as decided on 2026-12-10.*
4. **User — Plane custom fields.** Make them read-only until the paid-plan endpoint can be tested? *Default: yes; today the edit is offered and fails.*
5. **User — links into a new view (S12).** Wanted for the other trackers, given its own security review? *Default: yes, last of the recent features.*
6. **User — features a service lacks.** Hide them, or show them disabled with a reason? *Default: hide columns and menu items, and let commands and drops answer with a reason, as today.*
7. **Probe (S2)** — does Plane Cloud's v1 accept the same body as CE?

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)**: `**/CONTEXT*.md`, `docs/adr/`, the agent prompts and `docs/self-improvement/categories/` were searched for the deferred items. Only the glossary lines named in § Files to modify item 12 are stale; S1 updates them.

- **Votes, worklog and watch on Plane** — need the v2 API or a paid plan; no action.
- **GitHub uploads** — no public API; no action.
- **Query OR, dates and ordering for GitHub and Linear, and real Plane filters** — follow-up plan. Plane CE has no server filters [src], so its chips would filter locally.
- **GitHub issue types, close reasons, dependencies; Linear relations** — follow-up when asked for.
- **Several repositories, workspaces or teams at once** — separate from Issue #2445.
- **Versioned roster for the other trackers** — stays with `docs/plans/delta-sync.md`.
- **Focused-pane lookups** — already tracked: `debt/2026-10-04-pane-display-value-resolution-uses-focused-backend`, `debt/2026-11-13-dropdown-recents-scope-uses-focused-backend`, and PRs #2820 and #2835.
- **S8 of the attachment plan** — stays with `docs/plans/input-ux-w3-attachments-drop-paste.md`; S10 and S11 here implement its two upload follow-ups.

## Implementation log
*(populated post-ship per `AGENTS.md` § Plan revision after implementation — bullet per shipped commit: `<sha> · <one-line summary>`)*

## Deviations from plan
*(populated post-ship — what changed, removed, or deferred relative to the original plan, with one-line rationale per item)*

## Verification (actual)
*(populated post-ship — what was actually tested + result, passed / failed / not-run)*

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
   > **Keep the literal `<slug>` placeholder in this committed step — do NOT
   > expand it to this plan's real filename.** Writing the actual basename here
   > manufactures a `docs/plans/shipped/<name>.md` path that points at a file
   > still living in `active/` (the move hasn't happened yet), which
   > `test-plan-ref-integrity.sh` reports as a dangling self-reference. The gate
   > carves out the *placeholder* form on the Archive `git mv` line; the
   > expanded form defeats that carve-out. Run the literal command with your
   > slug substituted at the shell — never bake the expansion into the file.
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*

*No ref-sweep — references use the tier-less form `docs/plans/<slug>.md` (the gates resolve it against any tier; PR #890), so the move can't break them. Write new plan references tier-less.*

*(Delete this `## Archive` block as part of step 2 — once moved to `shipped/`, the file is reference material and the checklist has served its purpose.)*
