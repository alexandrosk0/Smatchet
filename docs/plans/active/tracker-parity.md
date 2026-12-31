# Plan — Tracker parity: GitHub, Plane and Linear next to Jira

> **Slug**: `tracker-parity` (matches this file's basename without `.md`).
>
> **Status**: `active` — approved 2026-12-23; S1 to S4 (#3342), S6 (#3354), S7 (#3357), S8a (#3388), S8b and S8c (#3397) merged, S13a part 1 (#3410) merged, S13b part 1 (#3427) merged, part 2 of both (#3435) merged, S13c (#3440) merged, S13a part 3 (#3439) merged, S9 (#3450) merged, S12 (#3531, #3541, #3561) merged. S10 and S11 wait for test accounts (§ Implementation log).
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

The user asked to "check the parity of github, plane and linear panels with jira and create a plan to make any recent added functionality universal and not jira specific if possible". Most features of the last eight weeks (mentions, attachments, the link gesture, left-view reasons, delta sync) were built on shared interfaces, but only `JiraClient` implements them. The audit also found that several older basics lose data or are refused on the other trackers. Those come first, because a new feature on top of a create that does not work helps nobody.

After this lands: a GitHub, Plane or Linear user can create, edit, comment on and open issues without silent data loss, gets the recent features wherever the service offers them, and gets a clear refusal where it does not.

**How the audit was done.** The code was read at develop `213aac28`. Nothing was built, run or sent to a live tracker, so every defect below is a code-reading result, and each slice starts with a test that shows it. Paths without a prefix are under `Source/Core/src/`; `include/` means `Source/Core/include/`.

**Service facts.** The vendor docs sites (docs.github.com, developers.plane.so, linear.app) were blocked from the audit session. Facts marked **[src]** were read in the vendor's own files on GitHub: GitHub's REST description and GraphQL schema, Linear's SDK schema, and the source of Plane's open-source Community Edition (CE). Facts marked **[search]** come from a search summary of the official page and must be re-checked by the slice that uses them. Plane Cloud can differ from CE.

### Parity table

Works / Partial / Missing / n/a (the service has no equivalent). "D" numbers refer to the defect list below.

| Capability | Jira | GitHub | Plane | Linear |
|---|---|---|---|---|
| Grid, saved views, cached rows | Works (`include/Tracker/JiraClient.h:140`) | Works (`include/Tracker/GitHubClient.h:66`) | Works (`include/Tracker/PlaneClient.h:45`) | Works (`include/Tracker/LinearClient.h:57`) |
| Query language | Full JQL | Partial: AND-only subset of JQL (`Tracker/GitHubQueryFromJql.cpp`) | Partial: project and one key only (`Tracker/PlaneIssueSearch.cpp:504`, `Tracker/PlaneIssueMappingPure.cpp:222`) | Partial: AND-only, no `key`, no dates (`Tracker/LinearQueryFromJql.cpp:284`) |
| Search suggestions, facet chips | Works | Works | Missing: chips disabled (`Ui/SmatchetGridFacetChipsUi.cpp:388`) | Works |
| "Open in browser" for a view | Works | Wrong URL (D10) | Disabled (`Ui/SmatchetViewsDashboardUi.cpp:544`) | Wrong URL (D10) |
| Open one issue in the browser | Works (`JiraClient.h:105`) | Works (`GitHubClient.h:86`) | Works (`PlaneClient.h:66`) | Works from the row's cached `url` (`Tracker/LinearClient.cpp:364`) |
| Create issue (row, quick create) | Works | Broken (D1, D2) | Partial (D4) | Broken (D1) |
| Edit title, description | Works | Works (`Tracker/GitHubClient.cpp:421`) | Works (`Tracker/PlaneFieldCatalog.cpp:436`) | Missing: read-only (D7) |
| Edit status | Works, workflow-aware (`JiraClient.h:116`) | Partial: open / closed typed as text, no close reason (`Tracker/GitHubMutationPure.cpp:113`) | Works | Works |
| Edit assignee | Works | Partial: text box, drops co-assignees (D3) | Broken (D3, D4) | Works, first 50 members only (D7) |
| Edit labels | Works | Partial: text box, no picker (`GitHubClient.cpp:425`) | Works | Works, first 50 labels only (D7) |
| Edit priority | Works | n/a | Partial: text box; clearing sets "medium" (D4) | Works |
| Sprint / cycle / milestone | Works (`JiraClient.h:88`) | Partial: milestone as text (`GitHubClient.cpp:429`) | Broken (D4) | Partial: cycle shown, not editable (`Tracker/LinearIssueMappingPure.cpp:145`) |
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
| CLI, palette, MCP, Lua | Works | Same as the rows above | Same as the rows above | Same as the rows above |

Commands need no separate work: all front-ends run the same registry and services. For example `users.watchers` and `users.votes` (`Commands/Builtin/BuiltinCommands_Users.cpp:63`, `:85`) and `ticket.add_worklog` (`Commands/Builtin/BuiltinCommands_TicketMutations.cpp:134`) reach the client's default reply, "not supported by this backend" (`include/ITrackerCollaboration.h:55`), when online.

### Defects found

- **D1 — create is refused on GitHub and Linear.** `AppController::GetRequiredFieldSet` clears the issue-type requirement for Plane only (`AppController_IssueCreateOffline.cpp:92`), and it reads the global configuration. `IssueDraftHelpers::MissingRequiredFields` (`Tracker/IssueDraft.cpp:193`) then reports "Issue Type", a field those catalogs do not have. The row draft (`Ui/SmatchetNewIssueDraftUi.cpp:429`), quick create (`Ui/SmatchetQuickCreateIssueUi.cpp:430`) and offline replay (`Sync/OfflineQueueService.cpp:1705`) are affected. Only the hand-edited `default_issue_type_*` keys avoid it. `ticket.create` passes because it defaults the type to "Task". On Linear a second refusal follows: create needs the team id (`Tracker/LinearMutationPure.cpp:142`), while setup accepts a team key alone (`Tracker/TrackerSetupPure.cpp:68`).
- **D2 — GitHub create drops the assignee and milestone.** It reads the draft key `assignees`; the field id is `assignee` (`GitHubClient.cpp:985`).
- **D3 — co-assignees are lost.** GitHub asks for `assignees(first: 1)` (`Tracker/GitHubIssueSearch.cpp:80`, `:99`) and maps one (`Tracker/GitHubIssueSearchMapping.cpp:173`), and Plane maps `assignees[0]` (`PlaneIssueMappingPure.cpp:56`). A write replaces the whole set (`GitHubMutationPure.cpp:122`), so changing the one name shown removes the others.
- **D4 — Plane writes use names the API does not have.** `assignee`, `cycle` and `properties` (`Tracker/PlaneIssueMutation.cpp:229`, `:240`, `:455`, `:491`, `:501`) are not fields of CE's serializer, which wants `assignees` and a separate cycle call [src]. Unknown names are normally ignored with a success reply, so the edit would look saved until the next sync. That last step is framework knowledge, not a test. Create leaves out labels and sends the parent's visual key where a UUID is needed (`:487`). `BuildUpdatePayload` reuses the create payload (`:507`), so an update that leaves out priority resets it to "medium" (`:474`) and one that leaves out the summary sends an empty title.
- **D5 — a Plane comment can be refused for good after a restart.** The key-to-UUID map lives in memory and is filled by reading issues. A comment replayed before the first sync, or a write to an issue outside the loaded project, misses it and gets a permanent `InvalidRequest` (`PlaneIssueMutation.cpp:98`, `:545`). Queued field edits usually escape, because the conflict check re-reads the issue first.
- **D6 — a Linear comment written offline can be refused instead of queued.** `AddIssueCommentPlain` turns every failure into `InvalidRequest` (`LinearIssueMutation.cpp:247`, `:258`), which breaks Pillar 6.
- **D7 — Linear title and description cannot be edited, and pickers stop at 50 entries.** The catalog has five fields (`LinearClient.cpp:518`), and an unknown field is drawn read-only. The option lists have no `first:` (`:488`), and Linear's default page is 50 [src].
- **D8 — the shared create step sends a Jira-shaped status to every tracker** (`IssueCreatePipeline.cpp:58`). Plane gets a `status` name it does not have, so the follow-up does nothing; its state was already set in the create. Linear refuses the shape and logs a false warning; its state was already set in the create. GitHub works, because its status is plain text there.
- **D9 — User Info "set query" fails on Plane and Linear.** `Ui/SmatchetUI.cpp:1554` compares with `"plane"`, but the key is `"Plane"`; and the text it would write (`key:PROJ-1`) is not Plane's JSON query form either (`PlaneIssueMappingPure.cpp:222`). Linear's translator has no `key` clause.
- **D10 — "Open in browser" builds a Jira address for a GitHub or Linear view** when a Jira domain is configured (`Ui/SmatchetViewsDashboardUi.cpp:539-552`), under the label "JQL".
- **D11 — a worklog or watch is queued offline for trackers that have none**, then rejected on replay (`Sync/PendingActionQueueService.cpp:71`).
- **D12 — the Backend Audit window has no entry** for Plane creates and for updates by key on Plane. Plane and Linear cell edits appear only as the general edit entry (`FieldEditPipelineService.cpp:416`), without the request that was sent.
- **D13 — Plane custom fields are offered as editable** (`PlaneFieldCatalog.cpp:511-545`) **and then refused** (`PlaneIssueMutation.cpp:241`).
- **D14 — Plane's `updated_at__gte` filter is ignored by CE** [src] (`PlaneIssueSearch.cpp:240`). There are no false change notices, but each poll reads the whole project, and on a very large project the check hits its page limit and change notices stop.

### Recent work that is Jira-only

| Feature (merged PRs) | Shared interface | What is missing elsewhere |
|---|---|---|
| @-mentions (#2791) | Neutral: `SupportsMentions` plus the `[@Name](mention:<id>)` token | User search and a converter per client → S8 |
| Attachments (#2710 to #2797, open #2816) | Neutral: `SupportsAttachments`, `UploadIssueAttachment`, `ListIssueAttachments` | Linear and Plane uploads → S10, S11 |
| Links into a new view (#2719, #2756) | Jira-only by design: `Tracker/JiraLinkGesturePure.h`, `KnownJiraProjects.cpp:119` | Recognition and multi-key views → S12 |
| Left-view reasons (#2407), delta sync | Neutral virtuals, Jira implements | → S13 |
| Bulk status offers allowed moves only (#2488), status merging (#2410) | Neutral flag / Jira data | Nothing: the other services have no workflow graph |
| Several sites (#2659, #2667) | Jira configuration | Not planned; Issue #2445 covers Jira panes |

Other places that assume Jira: catalog fixups run for every tracker but Plane (`AppController_CatalogAndFieldEdit.cpp:1350`; harmless, they supply the Comments column); query suggestions have only `JiraJql` and `PlaneFilter` (`Ui/SmatchetViewsDashboardUi_widgets.cpp:329`), so GitHub and Linear views run a user search that always fails; the grid search box never recognises a Plane key (`include/Ui/GridSearchInputClassifier.h:86`); annotate and network-usage texts say "Jira" (`Ui/AnnotateAnalysisUi_Window.cpp:434`, `Ui/SmatchetPerfUi.cpp:353`). Recent projects are offered for Jira and Plane only (`Ui/SmatchetJqlProjectPill_detail.cpp:22`), and some shared messages name Jira (`FieldEditPipelineService.cpp`, `Sync/OfflineQueueService.cpp:1667`). ADF, Jira's rich-text format, is built only inside Jira payloads, plus the D8 step. No capability flag defaults to on.

## Approach

Fix each concrete client first (S1 to S4), then stop the shared code from promising what a tracker cannot do (S5, S6), then bring over the recent features one tracker at a time (S7 to S13). The shared interfaces already fit: most work is implementing existing virtuals, not adding new ones. Six small virtuals are added, each used at once by at least two trackers or needed to stop a wrong refusal, a doomed queue row or a silent removal of people.

The trade-off: some features stay different on purpose. GitHub gets no attachments and no worklog, and reactions are not presented as votes.

## Interface contracts

All are C++14, with a default that means "not offered". Approving this plan approved these, except `ReplacesAllAssignees`, added in S2, and the dropped `cfg` parameter of `BuildIssueKeyQuery` in S6 (see Deviations).

```cpp
// include/ITrackerIssueMutations.h
/// True when a create must name an issue type.
virtual bool RequiresIssueType() const { return false; }
/// True when an issue takes several assignees, so writing `assignee` replaces the whole list. (Added in S2.)
virtual bool ReplacesAllAssignees() const { return false; }

// include/ITrackerCollaboration.h
virtual bool SupportsWorklog() const { return false; }
/// True when AddIssueWatcher works. A watcher list may still be unavailable (GitHub).
virtual bool SupportsWatch() const { return false; }

// include/ITrackerIssueReader.h
/// The service's own search page for a view query; empty when there is none.
virtual std::string BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const { return {}; }
/// A view query, in this tracker's syntax, that returns exactly this issue; empty when it cannot be written.
virtual std::string BuildIssueKeyQuery(const std::string& issueKey) const { return {}; }
```

| Member | Implemented by | Path to its use |
|---|---|---|
| `RequiresIssueType` | Jira: true | `IssueCreatePipeline::Run` holds the target client and uses `required.RequiresIssueType && client.RequiresIssueType()`; this alone decides for offline replay, whose issue may belong to a tracker that is not focused. `AppController::GetRequiredFieldSet` reads it from the pane's backend for the row draft and quick create, so the form does not ask for it. |
| `ReplacesAllAssignees` | Plane: true; GitHub in S3 | `FieldEditPipelineService`: the re-read before an online assignee write, the refusal to queue an edit the replay could not compare, and the sorted display text. Added in S2, after this plan was approved; see Deviations. |
| `SupportsWorklog` | Jira: true | `CanSend` in `PendingActionQueueService.cpp`, reached from `SubmitOrQueue` and replay |
| `SupportsWatch` | Jira: true; GitHub and Linear in S9 | Same as above |
| `BuildQueryBrowseUrl` | Jira, GitHub | A new `AppController` accessor replaces the static `BuildJqlSearchUrl`; read by the views dashboard |
| `BuildIssueKeyQuery` | All four | `Ui/SmatchetUI.cpp:1554`, through a client of the **target pane's** tracker. Plane reads the project from the key (see Deviations). |

Existing virtuals gain real bodies: `FetchIssueComments`, `UploadIssueAttachment`, `ListIssueAttachments`, `SearchUsersByQuery`, `AddIssueWatcher`, `FetchIssueWatchers`, `BuildUpdatePayload`, `FetchChildrenOfKeys`, `FetchIssuesChangedSince`, `ProbeIssueExists`, `FetchIssueFieldChanges`.

**Deliberately not added:** a comment-read flag (Linear, the only gap, implements it); a votes flag (the column exists only where the catalog has it, and the command already refuses clearly); a user-search flag (S8 gives all four a search); a link-recognition interface (see S12); issue-type, component or multi-site abstractions.

No MCP schema, Lua binding, configuration, view-storage or SQLite format changes.

## Files to modify

Grouped by slice; tests are in § Verification.

1. **S1**: `Source/Core/include/ITrackerIssueMutations.h`, `Source/Core/include/Tracker/JiraClient.h` (flag); `Source/Core/src/Tracker/IssueCreatePipeline.cpp` (requirement check; status through `client.BuildFieldPayload`); `Source/Core/src/AppController_IssueCreateOffline.cpp` (ask the backend); `Source/Core/src/Tracker/GitHubClient.cpp` (`assignee`, milestone); `Source/Core/src/Tracker/LinearIssueMutation.cpp`, `Source/Core/src/Tracker/LinearMutationPure.cpp`, `Source/Core/src/Tracker/LinearClient.cpp` (team id from the key; the lookup helper is private to that file today); `tests/support/FakeTrackerClient.h` (settable flag, so existing tests keep Jira's rule).
2. **S2**: `Source/Core/src/Tracker/PlaneIssueMutation.cpp`, `Source/Core/src/Tracker/PlaneFieldCatalog.cpp`, `Source/Core/src/Tracker/PlaneIssueMappingPure.cpp` (all assignees), `Source/Core/src/Tracker/PlaneIssueSearch.cpp` (one issue by key), `Source/Core/include/Tracker/PlaneClient.h`, `Source/Core/src/FieldEditPipelineService.cpp` (assignee check).
3. **S3**: `Source/Core/src/Tracker/GitHubIssueSearch.cpp`, `Source/Core/src/Tracker/GitHubIssueSearchMapping.cpp`, `Source/Core/src/Tracker/GitHubMutationPure.cpp`, `Source/Core/src/Tracker/GitHubClient.cpp` (1,116 lines today: the assignee write goes to a new companion file, which S7 to S9 then use).
4. **S4**: `Source/Core/src/Tracker/LinearClient.cpp`, `Source/Core/include/Tracker/LinearClient.h`, `Source/Core/src/Tracker/LinearIssueMutation.cpp`, `Source/Core/src/Tracker/LinearIssueMappingPure.cpp`, and a new comment mapper beside `Source/Core/src/Tracker/GitHubCommentMappingPure.cpp`.
5. **S5**: `Source/Core/include/ITrackerCollaboration.h`, `Source/Core/include/Tracker/JiraClient.h`, `Source/Core/src/Sync/PendingActionQueueService.cpp`, `tests/support/FakeTrackerClient.h`.
6. **S6**: `Source/Core/include/ITrackerIssueReader.h`, the four client headers and sources, `Source/Core/src/Tracker/LinearQueryFromJql.cpp`, `Source/Core/include/AppController.h`, `Source/Core/src/AppController_CatalogAndFieldEdit.cpp`, `Source/Core/src/Ui/SmatchetUI.cpp`, `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`, `Source/Core/include/Ui/GridSearchInputClassifier.h`, `Source/Core/src/SmatchetLocalization.cpp`.
7. **S7**: `Source/Core/src/Tracker/GitHubClient.cpp`, `Source/Core/src/Tracker/GitHubMutationPure.cpp`, `Source/Core/src/Tracker/LinearIssueMutation.cpp`, `Source/Core/src/Tracker/LinearMutationPure.cpp`.
8. **S8a to S8c, S9**: `Source/Core/include/Tracker/GitHubClient.h`, `Source/Core/include/Tracker/LinearClient.h`, `Source/Core/include/Tracker/PlaneClient.h` and the matching `.cpp` files (or the S3 companion for GitHub); `Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp` and `Source/Core/src/SmatchetLocalization.cpp` for the Jira-worded texts.
9. **S10, S11**: `Source/Core/src/Tracker/LinearIssueMutation.cpp` and `Source/Core/src/Tracker/PlaneIssueMutation.cpp`, or one companion file per client if the 1,200-line ceiling is near.
10. **S12**: settled by its own work item.
11. **S13a to S13c**: `Source/Core/src/Tracker/LinearIssueSearch.cpp`, `Source/Core/src/Tracker/LinearIssueMappingPure.cpp`; `Source/Core/src/Tracker/GitHubIssueSearch.cpp`, `Source/Core/src/Tracker/GitHubIssueSearchMapping.cpp`; `Source/Core/src/Tracker/PlaneIssueSearch.cpp`, `Source/Core/src/Tracker/PlaneIssueMappingPure.cpp`.
12. **Docs**: `Source/Core/src/Tracker/AGENTS.md` and `Source/Core/src/Tracker/CONTEXT.md` (new flags; the glossary still says a Plane key is a UUID and does not list Linear), `docs/guides/mcp.md` and `docs/guides/cli.md` where a command's answer changes, `docs/guides/parent-hierarchy.md` in S13.

## Existing utilities reused

- `TrackerFieldFamily::UserMulti` (`include/Tracker/TrackerFieldSchema.h:18`): already drawn as a multi-select (`TicketGridModel.cpp:77`) and stored as comma-joined names, so S2 and S3 need no new type.
- `OfflineFieldConflictPolicy` and `ITrackerIssueReader::FetchIssuesForKeys`: the replay's "did the value move" check, which S2 also uses for online assignee edits.
- `RunLinearMutation`'s `outClassified` (`LinearIssueMutation.cpp`): the create path already keeps the error kind; S4 uses it for comments.
- `ResolveLinearTeamIdByKey` (`LinearIssueSearch.h`, `ResolveCatalogTeamId` before S1): turns a team key into the id create needs.
- `PlaneCommentMappingPure` and `GitHubCommentMappingPure`: the pattern for Linear's comment mapper.
- `PendingActionQueueService` and `AttachmentStagingStore`: queueing, claims and staged copies already work for any client that implements the upload.
- `smatchet::ui::composer` (`Ui/SmatchetComposerAssist.cpp`): the mention popup turns on through `SupportsMentions` alone.
- `BackendAuditTrail::AppendBegin` / `AppendResult`, as used by `GitHubClient.cpp`.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted. A slice that would take a file over 1,200 lines adds a companion file in the same PR.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: no per-frame work is added. S2, S3 and S7 make more cells multi-selects, so they are re-measured.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: every new request runs on existing sync, catalog, queue or upload workers.
- **Pillar 3 (never crash)**: replies are parsed only through `json_safe::ParseBounded`; pagination loops have page caps.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: existing widgets only; pickers are easier to use by keyboard than exact text.
- **Pillar 6 (offline-first)**: improved by D5, D6 and D11. New option lists come through the saved field catalog, so they show offline. A failed list read keeps the last list and never saves an empty one.

## Perf-review-system gates (mandatory when diff touches `Source/Core/`; else `N/A — <reason>`)

This PR is docs-only. The slices touch `Source/Core/`:

1. **PR-fast CI** — **fires**. S2, S3, S6 and S7: `cell-edit-burst` and `priority-grid-scroll`. S5 and S13: `concurrent-sync`. The rest: the `idle` fallback of `scripts/dev/perf-scenario-map.json`.
2. **Pillar 2 static scanner** — **fires** for each new request: worker only, with `/* PILLAR2_WORKER_ONLY */ // est-latency: <N>ms`.
3. **Dispatcher drain** — N/A: `MainThreadDispatcher::Drain()` is not touched.
4. **Visible-cue bucket-E harness** — N/A: no new blocking path; comments and uploads already have cues.
5. **Marker inventory** — N/A: no new markers.

**Pre-push local check**: `docs/guides/perf-workflow.md` Step 7 against the named scenarios. **Override**: none expected.

## Risks / non-goals

- **Plane's real behaviour is unproven.** CE source is not Plane Cloud, and no live server was used. Mitigation: S2 sends only documented v1 fields; one live check of S2 happens before S11.
- **A repeated comment on Linear.** Once a comment can be queued, a lost reply may mean it was posted. The queue's duplicate check needs `FetchIssueComments`, so both ship together in S4.
- **Worklogs and watches already queued for a tracker without them.** Today they are archived after a rejected send. With the new check alone, replay would skip them forever; S5 archives them with a reason instead, visible in the Offline Queue panel.
- **First sync after S2 (Plane) and S3 (GitHub)** changes the assignee text of issues with several people. The change monitor must not report that as someone's edit. Both slices test `TicketChangeDiffPure`, `GridFacetChipsPure`, `QueryFacetClausesPure` and `BulkFieldEditPure` with joined names. A display name with a comma cannot be stored in the joined form; GitHub logins cannot contain one, and S2 tests the Plane case.
- **S1 changes a shared step that Jira and GitHub use.** Tests fix the status payload of both first.
- **Edits already in the offline queue** hold finished payloads. After S2, a queued Plane edit with an old field name would be ignored and removed as done, so S2 translates the old names when it sends.
- **Presigned uploads** send files to an address the service returns. S10 and S11 need `security-review`: https only, no tracker credentials to the storage host, size limit before reading.
- **Dual target.** No GLFW or OpenGL; every slice builds `SmatchetCore_DX12`.
- **Non-goals:** reactions as votes; GitHub uploads through its undocumented endpoint; workflow transitions for services without them; several sites for the other trackers; the Plane v2 API.

## Implementation handoff

Slices are grouped into PRs (§ Implementation log), tests first. All slices also touch `tests/`; the owner is Tracker unless stated.

| Slice | User value | Depends on | Risk |
|---|---|---|---|
| **S1** Create works on GitHub and Linear (D1, D2, D8) | High: broken today | #2816 merged (shared test fake) | Medium: shared create step |
| **S2** Plane writes are correct, all assignees included (D3 to D5, D12, D13) | High: edits lost | S1 | Medium: no live test |
| **S3** Several assignees on GitHub (D3) | High: people removed | S1, S2 | Medium |
| **S4** Linear title, description, comments (D6, D7, D12) | High | S1 | Low |
| **S5** No queueing of unsupported actions (D11). *Owner: Sync*; two flag declarations in Tracker | Medium | #2816 merged | Low |
| **S6** Right query and right browser page (D9, D10). *Owner: Ui*; one PR because the virtuals have no other use | Medium | #2816 merged | Low |
| **S7** GitHub pickers; update by key on GitHub and Linear | Medium | S1, S3, S4 | Low |
| **S8a** GitHub and **S8b** Linear: user search and @-mentions; **S8c** Plane: user search | High: recent feature | S3 (a), S4 (b), S2 (c) | Medium |
| **S9** Watch on GitHub and Linear | Low | S3, S4, S5 | Low |
| **S10** Attachments on Linear | High: recent feature | S4, #2816, live test account | High |
| **S11** Attachments on Plane | High: recent feature | S2, #2816, live test account | High |
| **S12** Links into a new view for the other trackers. *Owner: Ui* | Medium: recent feature | S6 | High: untrusted text |
| **S13a** Linear, **S13b** GitHub, **S13c** Plane: parents, cheaper refresh, left-view reasons, and Linear activity. Each opens with its own short plan revision and may split again | Medium | S4 (a), S3 (b), S2 (c) | Medium |

S1 and S4 share `LinearClient.cpp` and `LinearIssueMutation.cpp`, so S4 follows S1. S2 follows S1 because S1 makes the status step use Plane's own payload builder, which S2 then changes. S3 follows S2 because it relies on the assignee check S2 adds. S4 can run beside S2 and S3. S5 can run beside all of them.

**Decisions already taken per slice**

- **Every slice**: a lookup that needs the network (team id, milestone number, parent UUID, issue UUID) runs inside the call that sends the write (`CreateIssue`, `UpdateIssueFields`, `AddIssueCommentPlain`, `AddIssueWatcher`, `UploadIssueAttachment`), never while the payload is built. The pipeline treats a payload error as permanent, so an offline create would be refused instead of queued. A failed lookup keeps its error kind and sets `RequestNotSent`, because nothing was sent.

- **S1**: the status step builds its value with `client.BuildFieldPayload` and `client.UpdateIssueFields`, so each tracker gets its own shape. Setting the same status twice is harmless. GitHub cannot create a closed issue, so there the step stays needed. For Linear, the payload carries the draft's team key when no team id is configured; `CreateIssue` resolves it, removes the key and then sends. `BuildIssueCreateInput` refuses only when neither is known.
- **S2**: read and show **all** assignees in the same PR that starts writing them; writing first would remove the people not shown. Rows cached before this PR still show one name, so the shared edit service gets a check. In `FieldEditPipelineService`, on the worker, an online edit of an `assignee` field of family `UserMulti` first re-reads the issue with `FetchIssuesForKeys` and compares its assignees with the edit's starting value, as sets. If they differ, nothing is written and the user is told who is assigned now. With no starting value (the issue is not loaded), the edit is refused only when it would remove someone. If the re-read fails with a retryable error, the edit is queued; offline replay already makes this comparison (`Sync/OfflineQueueService.cpp:1176`). Plane's re-read asks for the one issue by key, because CE ignores the list filter. Jira is unaffected: its assignee is `UserSingle`. An update by key from a file or Lua sets the full list it names. Send `assignees`, `labels`, `type_id` and a UUID `parent`; clearing priority sends `none`, for an empty list and an empty text alike; priority gets its five options; the cycle goes through `cycles/{id}/cycle-issues/`, and `BuildFieldPayload` must not mix it with other fields. An update contains only fields present in the draft. An unknown key is looked up with `GET work-items/<KEY>/`; the write then uses the project id from that answer, not the active project. Queued payloads with the old `assignee` name are translated when sent. Custom fields become read-only, and a create that carries one is refused with a message, until a live check of the values endpoint (question 4).
- **S3**: request all assignees GitHub allows on an issue (10, from memory; the slice re-checks) and use `UserMulti` with options from `GET /repos/{o}/{r}/assignees`. If the options are missing the cell stays a text box, which already accepts a comma list. The write still sends the full list. The check S2 adds protects people the row did not show, for the grid, bulk edit and commands; offline replay has its own.
- **S4**: catalog gains title and description; option lists use `first: 250` and follow the next page up to a cap. If finding the issue id fails, the comment counts as not sent. Due date, estimate and cycle join as editable fields if the PR stays small, else as S4b.
- **S5**: a queued worklog or watch is archived, with the action and tracker named, when the tracker's client is present and its flag is `false`. It waits, as today, when the client has no collaboration interface at that moment. Queued attachments keep today's rule: they stay. `Tick` and `ReplayOne` (`PendingActionQueueService.cpp:497`, `:602`) both skip such rows today, so both change. New worklogs and watches for such a tracker are refused at once.
- **S6**: an empty address disables the button. The label is "Query" for GitHub and Linear. Linear's translator learns `key`; Plane's query is JSON with the project and the key. The search box recognises `PROJ-12` on Plane.
- **S7**: options for labels, milestones and open / closed come from the repository; `BuildUpdatePayload` includes only fields present in the draft.
- **S8**: search reads the project's member list and filters it. GitHub turns the token into `@login`; Linear looks up the person's profile address on the sending worker, and the slice re-checks that rule in Linear's docs. Each client converts tokens before sending, then sets `SupportsMentions`. Plane keeps `false`. "Assign" in annotate sends one person, which on GitHub and Plane would replace everyone, so there it adds that person to the current assignees. GitHub and Linear query suggestions then find people too.
- **S9**: GitHub can only subscribe the signed-in user and has no list, so its list call stays unsupported.
- **S10, S11**: implement `UploadIssueAttachment` and `ListIssueAttachments`; drop, paste, queue and previews follow without UI work. Linear's address expires after one minute [src], so it is requested right before each upload. Previews must send credentials only where the service needs them.
- **S12**: the user-gated loop applies (`docs/work/items/`), because it opens new handling of untrusted text. Starting point: recognise a link only when its host and repository, workspace or team match the tracker already configured; never add a site or an account from a link; keep `jira_links` as it is and move only the authority grammar to a shared place. It needs queries that name several keys: Linear by `number`, Plane by a key list, GitHub by separate handling because its search has no key list.
- **S13**: map `parent` as `"KEY - Summary"` through `ParentHierarchyPure`; Linear gets `updatedAt` filtering and `issue.history`; GitHub gets sub-issues and timeline events; Plane filters `updated` in the client and stops paging once an ordered page is older than the window.
- **S13a** (revision, checked against Linear's published schema): three parts, each with its own Issue.
  1. *Parents*: `parent { identifier title }` with every issue; sub-issues by the filter `parent: { or: [{ team, number }] }`; a new issue gets `parentId`, which takes the key. Lookups by key go out 50 at a time, because Linear limits what one query may cost.
  2. *Refresh and reasons*: `FetchIssuesChangedSince` adds `updatedAt: { gte }` to the view's filter, `FetchIssueKeysForView` asks for keys only, `ProbeIssueExists` asks for one issue, and `FetchIssueFieldChanges` reads `issue.history`.
  3. *Activity*: Linear has no list of one person's changes, so it is read from the histories of the issues updated in the chosen days, up to a cap.
- **S13b** (revision, checked against GitHub's published schemas): two parts, each with its own Issue.
  1. *Parents*: `Issue.parent` with every issue of a view; `subIssues` for the issues that have some; a new issue is created and then put under its parent (`POST .../issues/{n}/sub_issues`).
  2. *Refresh and reasons*: the sorted views (#2941) and why an issue left a view.
- **S13c** (revision, checked against the source of Plane's open-source edition), one part: the change check asks for the issues changed last first and stops at its window; the key list asks for keys only; a list that changes while it is read is not complete; `parent` is the key alone, because Plane does not send the title; the reason an issue left comes from its activities, one request per issue and at most 20 issues.

**Open PRs in the same files**: #2816 (`include/AppController.h`, `SmatchetLocalization.cpp`, `tests/support/FakeTrackerClient.h`) before S1, S5, S6, S10 and S11; #2820 owns the new-issue and quick-create pickers, so S1 is re-tested on top of it; #2835 and every slice touch `tests/CMakeLists.txt`; #2861 adds second-tracker panes to the UI tests, which S6 uses.

## Verification

- **Test-first (keep this bullet)**: each slice starts with a tests-only commit on unchanged code. S1: `tests/Core/IssueCreatePipelineIntegration.test.cpp` (the status payloads of Jira and GitHub; the refusal without a type), `tests/Core/GitHubIssueMutationHttp.test.cpp`, `tests/Core/LinearIssueMutationHttp.test.cpp`. S2: `tests/Core/FieldEditPipelineService.test.cpp`, `tests/Core/PlaneIssueMutationHttp.test.cpp`, whose `properties` case is changed on purpose, and `tests/Core/PlaneIssueMappingPure.test.cpp`. S3: `tests/Core/GitHubIssueSearchMapping.test.cpp`, `tests/Core/GitHubMutationPure.test.cpp`. S4: `tests/Core/LinearIssueMutationHttp.test.cpp:246`. S5: `tests/Core/PendingActionQueueService.test.cpp`. S6: `tests/Core/LinearQueryFromJql.test.cpp`. S7: `tests/Core/GitHubMutationPure.test.cpp`, `tests/Core/LinearMutationPure.test.cpp`.
- **Bucket A (unit tests, no window; pure-logic doctest, `test-authoring` skill § Unit rig)**: every request body and reply mapper through the local HTTP fixtures (`tests/support/FakeGitHubFixture.h`, `tests/support/FakePlaneFixture.h`). Must-have cases: an issue with three assignees read, edited and written, also from a row cached with one name; the network down during each lookup, so the draft is queued; a queued old-name Plane payload; a Plane comment after a restart; a Linear comment with the network down is queued and replays once; a 200 reply with GraphQL errors is not success; pagination caps; a mention token becomes the right text. Each flag: `false` by default, `true` where offered.
- **Bucket E (tests that drive the real UI; ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: S1 creates a row on the second-tracker pane; S4 opens Linear comments through `tests/ui/linear_deterministic_backend.test.cpp`; S6 checks the button and label; S10 reuses `attachment_comments` from #2816. The existing backlog entry `2026-12-05-bucket-e-has-no-github-or-linear-grid-pane` is closed by #2861; if that PR does not land, S1 takes it over.
- **Bash-driver scenario / screenshot / sanitizer**: the sanitizer build for S1, S2, S10 and S11; `bash scripts/dev/test-ui-offline-first.sh` for S4 and S5.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `bash scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: see § Stress-test record.
- **Manual residue**: live checks of Plane (S2, S11), Linear (S8b, S10) and GitHub mentions (S8a) need accounts. The program for them is `tests/live/tracker_live_writes.cpp` (`docs/guides/tracker-live-writes.md`); it has not met a real account yet, which `docs/self-improvement/categories/tooling/2026-12-23-tracker-parity-live-write-checks.md` tracks.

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
7. **User — GitHub Issues.** File the confirmed defects as Issues, as the triage rule asks for product bugs? None is filed yet. *Default: yes, one Issue per slice S1 to S6, each closed by its PR.*
8. **Probe (S2)** — does Plane Cloud's v1 accept the same body as CE?

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)**: `**/CONTEXT*.md`, `docs/adr/`, the agent prompts and `docs/self-improvement/categories/` were searched for the deferred items. Only the glossary lines named in § Files to modify item 12 are stale; S1 updates them.

- **Votes, worklog and watch on Plane** — need the v2 API or a paid plan; no action.
- **GitHub uploads** — no public API; no action.
- **Query OR, dates and ordering for GitHub and Linear, and real Plane filters** — follow-up plan. Plane CE has no server filters [src], so its chips would filter locally.
- **GitHub issue types, close reasons, dependencies; Linear relations** — follow-up when asked for.
- **Several repositories, workspaces or teams at once** — separate from Issue #2445.
- **Versioned roster for the other trackers** — stays with `docs/plans/delta-sync.md`.
- **Focused-pane lookups** — done outside this plan: a cell names its values by its own pane's tracker and catalog since #3338 (merged with #3347).
- **S8 of the attachment plan** — stays with `docs/plans/input-ux-w3-attachments-drop-paste.md`; S10 and S11 here implement its two upload follow-ups.

## Implementation log

One Issue per slice: S1 #2882, S2 #2883, S3 #2884, S4 #2885, S5 #2886, S6 #2887, S7 #3299, S8a #3358, S8b #3389, S8c #3391, S9 #3442, S12 #3518, S13a part 1 #3398.

Slices are grouped so that each PR is pushed once; every slice still gets its own review before its commit.

- **PR A** — S1 to S4 (create, edit and comment fixes), one commit series per slice, tests first.
- **PR B** — S5 and S6 (queue honesty, query and browser).
- Later slices are grouped when they start.

Commits:

- **S1** (#2882): characterization tests, then the create fix for GitHub and Linear.
- **S2** (#2883): Plane shows and writes every assignee, sends the names its API has, and finds an issue by key.
- **S3** (#2884): GitHub shows every assignee and offers the repository's people to pick from.
- **S4** (#2885): Linear titles and descriptions can be edited, long option lists are read page by page, and comments can be read and wait offline.
- **S7** (#3299): tests on unchanged code, then GitHub offers the repository's states, labels and milestones, and GitHub and Linear can update an issue by its key.
- **S6** (#2887): tests on unchanged code, then "Open in browser" asks the tracker for its own search page, and the User Info action writes a query the pane's tracker understands.
- **S8a** (#3358): tests on unchanged code, then the GitHub people search, mentions sent as `@login`, and an Annotate assign that keeps the current assignees.
- **S8b** (#3389): tests on unchanged code, then the Linear people search and mentions sent as profile addresses.
- **S8c** (#3391): tests on unchanged code, then the Plane people search. Shares a PR with S8b, to use fewer CI runs.
- **S13a, part 1** (#3398): tests on unchanged code, then parents and sub-issues on Linear.
- **S13a, part 2** (#3411): tests on unchanged code, then the ticket monitor on Linear: changed issues only, keys only, and why an issue left.
- **S13a, part 3** (#3415): tests on unchanged code, then a person's activity and teams on Linear in User Info.
- **S13b, part 1** (#3425): tests on unchanged code, then parents and sub-issues on GitHub, also for a new issue.
- **S13b, part 2** (#3429): tests on unchanged code, then the ticket monitor on GitHub: keys only, sorted views, and why an issue left. Shares a PR with S13a, part 2, to use fewer CI runs.
- **S13c** (#3437): tests on unchanged code, then cheaper checks, parents and leaving reasons on Plane.
- **S9** (#3442): tests on unchanged code, then watching an issue on Linear and GitHub, and the menu item.
- **S12** (#3518), as its own work item, in three PRs: views on GitHub, Plane and Linear that name their issues (#3531); pasted and dropped links that open in such a view (#3541); archived Linear issues in reads by key (#3561).

## Deviations from plan

- **S1**: three files beyond the list. `Source/Core/src/Tracker/LinearIssueSearch.h` declares the shared team lookup, `Source/Core/include/Tracker/LinearMutationPure.h` carries the team-key field, `tests/Core/IssueCreatePipelineIntegration.test.cpp` tests the flag.
- **S1**: loading Linear's field list with a team key now reports why the team lookup failed (refused, unreadable, unknown key) instead of "no Linear team configured".
- **S1**: a GitHub milestone lookup refused with a throttling 403 now counts as rate limiting, not a login failure, for edits as well as creates.
- **S1**: the UI test that creates a row on the second-tracker pane came later: `GridPanes/SecondTracker_CreatesWithoutAnIssueType` in `tests/ui/grid_pane_windows.test.cpp`. The sanitizer run covers the tracker HTTP tests on Linux; the full sanitizer builds are left to CI.
- **S2**: the check before an assignee write also lets an edit through when people were only added since and the edit keeps them all. A second tick made while the first is still being sent looks like that; the planned rule would have refused it. Unticking in that window is still refused, with the current names.
- **S2**: the check asks the tracker (`ReplacesAllAssignees()`), not the field's family: a field list saved by the previous version still calls Plane's assignee a single person until a live refresh succeeds (after 12 hours by default, configurable up to 30 days). This is a sixth interface member, beyond the five approved with the plan; it went in under autonomous mode after an `architect` pass. Rejected without it: refusing every assignee edit until the refresh (blocks normal edits after an upgrade); comparing the tracker's name in shared code (the pattern S1 removed for D1, and the cause of D9); reading the payload's shape (Plane would have to queue a list, which the conflict dialog cannot show).
- **S2**: files beyond the list: `Source/Core/include/ITrackerIssueMutations.h`, `tests/support/FakeTrackerClient.h` and the Jira and Linear mutation tests (the default stays off) for that member, `Source/Core/src/Tracker/PlaneFieldCatalogPure.cpp` for read-only custom fields.
- **S3**: no new `GitHubAssigneeMutation.cpp`: the write goes through the existing update plan, and a new file needs a line in `tests/CMakeLists.txt`, which several open PRs change. The list of people is read in `GitHubIssueSearch.cpp`.
- **S3**: `assignee` is queued as joined text, so the conflict dialog can show it; rows queued as a list still replay. A typed login takes the listed spelling.
- **S3**: the people are those of the repository in Preferences, whose issues the rows are; a view whose query names another one does not change that. When the list cannot be read, the people of the saved field list stand in, and a failure that may pass shows the field list's warning. With GitHub out of reach and a field list saved, the refresh fails instead, so the app stays offline and restores that list. Two limits remain: with nothing saved, an offline refresh still counts as an answer from GitHub (as a failed Projects board read already does), and its field list without people is kept until the next refresh (12 hours by default, or the Refresh button).
- **S3**: the picker takes fewer than 200 people; above that the cell stays the text box it was. The grid's multi-select copies its options for every visible cell on every frame (measured outside the app, 40 rows: 0.4 ms for 199 people, 4.7 ms for 999). Copying them for components only (`RenderMultiSelectEditor`, `TicketFieldEditor.cpp`) would lift the cap; that file is outside this lock and four open PRs change it.
- **S3**, not checked against GitHub: if its REST answer lists an assigned bot that the search does not, every assignee edit of that issue is refused. Nobody is lost.
- **S3**: GitHub's documented limit of 10 is for adding assignees; whether an update drops the rest silently was not checked. The app does not enforce a limit, and the next sync shows who is assigned.
- **S4**: the comment mapper lives in `LinearMutationPure`, not in a new file, which would need a line in `tests/CMakeLists.txt`.
- **S4**: up to 1,000 states, members and projects are read, and 250 labels: the label cell is a multi-select, so the copying noted under S3 applies. A longer list is cut with a log line.
- **S4**: whether a field can be edited no longer costs a request per issue. Linear has no such permission and its field ids are fixed, so the answer never depended on the reply.
- **S4**: a comment list that cannot be read to its end counts as a failed check, so a comment that may have been posted waits instead of being sent twice.
- **S4**: an answer that does not say whether a comment was posted (an internal error, or no result at all) counts as possibly posted, so a queued comment is looked for before it is sent again. A first live send without a result is reported as failed and not queued.
- **S4**, open: the views' searches do not know the rate-limit code yet. Whether Linear rewrites a plain link in a comment, which would defeat the check for an already posted one, needs a test account.
- **S4** review found an older GitHub bug, filed as #3299: offline edits of its built-in fields are refused, because the field list gives them no family.
- **S4**, found by the review of the whole branch: the long-text editor kept no starting text when the tracker has no rich value, so an offline Linear description would have replaced a newer one unasked. It now keeps the text it opened with (`CaptureLongTextBase`), which also covers a blank Jira description, and the conflict opens in the long-text dialog with both sides as Markdown. Undo now covers a Linear description too, because it needs the same starting text.
- **S1 to S4**, security review: refusal texts about assignees name nobody, because the audit trail and bug reports keep them; Linear's error text is redacted and shortened; option lists stay bounded when a server ignores the page size; a Plane lookup by key checks the issue number.
- **S1 to S4**, merged with develop after #3309 ("Use Mine" sends the queued edit): the conflict dialog now reads Linear's own field names, and a Plane or GitHub edit with several assignees shows each person's name there instead of their ids.
- **S1 to S4**, account switches: a queued Plane, GitHub or Linear write now waits, with no attempt spent, while the settings name another site than it was queued for. A Linear queue named only by team key also matches another workspace's team of that name, so queued issues and comments store a short hash of the API key they were written with and wait when it changed; comments do so with a team id too, because an issue key can exist in two workspaces. The Plane and Linear clients now check the site themselves before every write, live ones included. Still open in #2922: a Linear API key changed in the moment between the queue's check and the request, and queued Linear field edits, which store no account and rely on the conflict check. A comment queued by an older version has no such hash and is still sent while a team id is set. A key replaced within one workspace also holds these rows; `docs/self-improvement/categories/debt/2026-12-25-held-linear-writes-have-no-send-anyway.md` tracks that.
- **S1 to S4**, conflict dialog: "Use Mine" on a long text now sends the queued text itself, not a copy converted back from Markdown, and "Use Theirs" refuses a name that two people share instead of picking the first.
- **S4**, not done: the test that opens Linear comments in the real UI. It needs comments in `LinearFixtureBackend` and a Windows run. Due date, estimate and cycle stay for S4b.
- **S4**, not checked against Linear: the new queries were tested only with scripted answers.
- **S3**: `GitHubFixtureBackend` keeps `ReplacesAllAssignees()` off: its writes do nothing, so its re-read would refuse a second edit.
- **S2**: an assignee edit with no starting value is not queued offline, because the replay would have nothing to compare. An issue assigned to a name that two people share is refused.
- **S2**: a payload keeps `assignee` as one comma-joined id text and is translated to `assignees` when sent, because the offline conflict dialog reads the value under the field's own id. Rows queued by older versions take the same path.
- **S2**: the deletion probe does not look up an unknown key. Its 404 would also come from a server without the lookup route, and "deleted" erases the cached row; "still exists" is what the probe already answered.
- **S2**: assignee names are stored sorted and with commas replaced by spaces, so neither a different order nor a comma in a name reads as a change.
- **S2**: a create that names no priority no longer sends "medium"; Plane applies its own default. An issue type without a Plane id is left out, with a log line. Two people or labels with the same name are refused with a request for the id.
- **S2**: the first sync cannot raise a change notice. Only the monitor's probe compares rows; its first tick only sets the starting point, and it is skipped while a sync runs. A probe that runs before the first sync succeeds can still report an issue that someone changed in that window with the old one-name text as its starting value.
- **S2**: `PlaneCustomPropertyPure` has no caller now that custom fields are read-only. It stays, with its tests, for the slice that writes them.
- **S2**: taking an issue out of its cycle is refused, as before; it needs Plane's removal route.
- **Known limit, for S7**: a milestone title of 1 to 9 digits ("2024") is read as a milestone number, on create as on edit.
- **S7**: a milestone is now looked up by title first, and read as a number only when no milestone has that title ("2024"), on create as on edit. A number therefore costs a lookup too.
- **S7**: the families that let an offline GitHub edit be queued (#3299) landed first, with #3350; S7 keeps them and makes the milestone a pick list when the repository has any.
- **S7**: an update by key refuses what the tracker cannot change (an unknown field, a parent) instead of dropping it. The issue type is left out, and so is the table column `project`, which the import reads as the place for a new issue; on Linear it could also mean the issue's project.
- **S7**: closed milestones are offered too, after the open ones, because an issue can be in one. More than about 400 milestones leave a text box; of more than 200 labels the field list holds the first 200, which the query suggestions offer; the label editors read the longer list (#3372). A label whose name has a comma is left out, since labels are edited as one comma-joined text.
- **S7**: the three lists are read one after the other, and when GitHub cannot be reached the rest are not asked for.
- **S7**: files beyond the list: `IssueCreatePipelineHelpers` holds the shared update builder. The label editors (`TrackerLabelsEditor.cpp`, `SmatchetBulkFieldEditPopup.cpp`) offer the labels the field lists, Linear's too; the code for it is `TrackerLabelsEditor::LabelSuggestions` from #3372, so those two files are not changed here.
- **S7**: GitHub and Linear rows keep labels in the order the label editor and the bulk edit write them. A queued edit is compared with the row as text, so the tracker's own order would have shown a conflict with the same labels on both sides.
- **S7**: a state other than open or closed, and a blank title, are refused when the edit is made, not when a queued one is sent. An edit of a commit row is refused too, by its key.
- **S7**: GitHub's state counts as the status for change notices, which it did not before (the field is named "State").
- **S7**, limits: a field list saved by an older version is used for up to 12 hours after an update, and until then GitHub's states, labels and milestones are not offered from it; refreshing the fields ends that. A pull request title typed without its "[PR] ", or a milestone typed as a number, that is edited again before the first edit is sent asks about a conflict. Once after the update, a row whose labels were saved in the old order can announce a label change that is none, and a Linear label edit queued before it can ask about one. A label whose name has a comma can still do so.
- **S7**: UI tests check that the cell's label list and the bulk edit window offer a label no row uses (`FilterDropdown/Cell_LabelsTicksLeaveAsOneEdit`, `BulkFieldEdit/Labels_OffersTheFieldsOwnLabels`).
- **S7**, not done: a check against live GitHub and Linear.
- **S6**: `BuildIssueKeyQuery` takes no configuration. Plane's project comes from the key itself, so an issue of another project than the view's is found too; the project lookup accepts the short identifier.
- **S6**: a tracker that cannot write the query (a commit row, a bare id) now gets a message, and the view keeps its query. An empty query would have listed every issue.
- **S6**: the search page of a GitHub view that names one issue is that issue's page, because GitHub's search has no key qualifier. A commits-only view has none, so the button is off.
- **S6**: the User Info query is asked from a client made for the pane's tracker, not from the pane's live backend, because a pane hidden for 30 seconds has none.
- **S6**: a GitHub view query for one key now also shows a pull request. In a Linear query the key wins over a `team` clause that names another team, with a warning.
- **S6**: GitHub's page addresses and key query moved to `Source/Core/src/Tracker/GitHubBrowseUrls.cpp`, because `GitHubClient.cpp` went over 1,200 lines.
- **S6**: a Linear query with an issue key offers no Team filter chip, since the key names its own team.
- **S6**: the UI tests check the button on the fixture's tracker and the User Info action on a GitHub pane; the label for each tracker is a unit test. Not done: pasted Plane links are still read as plain text in the search box.
- **S6**, not checked against live trackers: the GitHub search address and Linear's `number` filter in a view query (the read by key already sends the same filter).
- **Grouping**: PR A and PR B replace the planned one PR per slice, to use fewer CI runs.
- **S8a**: the search asks GitHub's GraphQL `assignableUsers(query)` instead of reading the member list and filtering it, so a large repository is searched whole and a person is also found by name. The list shows logins, because a picked name is written into the query and rows hold logins.
- **S8a**: a mention whose id cannot be a GitHub login (too long, or shaped like a Jira, Linear or Plane id) is sent as the name without `@`, so nobody else is notified. An id from another tracker that has the shape of a login cannot be told apart. Not changed: a Jira draft reopened in a GitHub pane becomes plain `@Name` text (`ComposerMentionPure.h`), which GitHub may read as a login.
- **S8a**: a description queued offline on an issue created here is not held as a conflict when only the form of a mention differs.
- **S8a**, measured by the reviewer (g++ -O2): resolving 50 visible descriptions of 8 KB each takes about 85 us a frame, about 1% of the frame budget. A text made to be slow (64 KB of backtick runs) took 12 ms each; the scan looks a run's length up instead of reading on for it now, and a description over 4 KB is drawn as stored.
- **S8a**: only Annotate's assign, profile and look-up texts lose the word Jira; its field-mapping preferences keep it.
- **S8a**: a comment with a mention that may already have been posted is now recognised when the queue checks for it (`CommentAlreadyPosted`, `Source/Core/src/PendingActionPolicyPure.cpp:151`). The token never matched the text the tracker gives back, on Jira either, so the comment would have been posted twice.
- **S8a**: GitHub's query suggestions now find people; Linear's follow with S8b, which gives it a search.
- **S8b**: Linear makes a mention of a person's plain profile address, so a mention token needs a look-up by id before it is sent. It is one request for every text with a mention; if it fails, the write was not sent and can wait in the offline queue. The queue keeps the token: an address holds a name, which can pass to somebody else in the meantime.
- **S8b**: a description with the mention of a person seen in this session is shown with the profile address, the text sent to Linear. With a person not seen yet it shows the token until the next sync, so a second, offline edit in between can be held as a conflict for the user to settle.
- **S8b**: a comment read from Linear shows a profile address, and a link to one, as `@name`; the offline queue recognises its own comment by that. The name is the last part of the address; where that differs from the display name in more than case and punctuation, a comment whose reply was lost could be posted twice.
- **S8b**: Annotate names nobody on Linear unless the email fits the Perforce user. Its fallback to the first result would have trusted a name that anybody can give themselves (security review); trackers with plain UUIDs are excluded from it, which covers Plane in S8c.
- **S8b**: a view query's `assignee` and `reporter` now match the display name too. Lists offered display names, but only the full name was compared.
- **S8c**: the search reads the project's member list on every call, because Plane's API cannot search people and the list kept with the fields can be hours old. ASCII letters match in either case, others only as typed.
- **S8c**: a member row that holds only the person's id next to the membership's own id now gives the person's. The field list took the membership's, which no write accepts. A display name made only of blanks counts as none.
- **S8c**: a list that could not be read whole (a failed page, a page that cannot be found, more than 10,000 members or 200 pages) is an error, never "nobody found", which Annotate would show as a past employee.
- **S8c**: Annotate on Plane now goes by the email, as on Linear. While the search always failed, the saved user list could match an exact display name; that is left for when Plane cannot be reached.
- **S8c**: the people are those of the project loaded last. For an issue of another project Annotate may find nobody, though the person is a member there.
- **S13a, part 1**: a lookup by key asked for all keys at once and read the first 250 rows; longer lists lost the rest without a word. It now sends 50 keys per request.
- **S13a, part 1**: a Linear answer without a list of issues, or without a readable `hasNextPage`, is an error, and a row without a usable key makes the sync incomplete. A sync read all three as a complete view, which removes the cached rows it does not name.
- **S13a, part 1**: Linear answers an unknown key with a missing row, so a rejected request there is `Unknown` and not a refusal of its keys (security review). As a refusal, one failed request would have removed the cached parents or sub-issues of a small view.
- **S13a, part 1**: a lookup by key keeps only the rows it asked for. The conflict check of a queued edit takes the first row of that answer.
- **S13a, part 1**: a team key may start with a digit. Linear does not rule it out, and a row whose key cannot be read is now left out of the grid.
- **S13a, part 1**: a cap on all rows of one hierarchy walk is not part of this slice (#3399). Each hop is bounded (2,500 sub-issues for each 50 parents, 16 hops), the whole walk is not; that is so on Jira too and belongs in the shared walk.
- **S13a, part 1**: an import compares parents by key, on every tracker. The stored parent carries its title, so an unchanged one looked changed: Jira was sent it again, and Linear would have refused the row.
- **S13a, part 1**: the parent is not offered as a column on Linear and cannot be changed there; the tree shows it.
- **S13a, part 2** (#3411): the checks of the ticket monitor ignore what the query translator leaves out (a sort order, a part Linear cannot search by). The grid's own fetch leaves out the same, so both see one list. Until now such a view was never checked (the Linear half of #2941).
- **S13a, part 2**: only an issue in Linear's trash counts as deleted. Linear gives the same error for an issue deleted for good and for one the user may not see, so that row stays in the cache.
- **S13a, part 2**: the reason an issue left a view comes from its latest 25 history entries. For an issue that moved to another team, Linear finds nothing under the old key, so its reason stays "not visible".
- **S13a, part 2**: the check for issues that left is skipped when the view holds more issues than the grid loads (security review). The grid then has only a part of the view, and sub-issues loaded beside it would look gone.
- **S13a, part 2**: a list of issues that entered the view is not part of this slice (#3374); the monitor adds rows only on a tracker with a versioned roster.
- **S13a, part 3** (#3415): "User Info..." in the menu of a cell, the only way into the window, asked for a flag that only Jira and Plane set. GitHub's activity feed was therefore out of reach. The item now goes by the family of the field too; the flag stays as it is, because it also decides how a value is written. GitHub's assignee is plain text while its people list is missing or longer than the picker takes, so that field is recognized by its id.
- **S13a, part 3**: the person's id comes from the field's options when the tracker gives no user list. When two people have the same name nobody is guessed, and Linear says that the id is not known.
- **S13a, part 3**: the commit feed of the window asks GitHub only for an email address, or for the account id on a GitHub pane (security review). It sent the name or id of any tracker as a login, which can be a stranger's. This also changes Jira and Plane.
- **S13a, part 3**: the feed reads at most 100 issues, those updated last (`linear_activity_max_pages`), and the latest 25 history entries of each. On an issue changed more often than that, the older changes inside the chosen days are missing. Linear's pages name two different hourly budgets, and the cap keeps one feed well below the smaller one. As on the other trackers, only the log says when the cap was reached.
- **S13a, part 3**, security review: the menu item also opened GitHub's older team lookup, which asks one question per team. Closing the window now ends it, and a lost or refused answer is an error; before, it shortened the list of teams or emptied it. Text counts as an email address only when it looks like one, so a Linear name with an "@" no longer goes to GitHub.
- **S13b, part 1**: a GitHub Enterprise server without sub-issues refuses a query that names them. A view is then read without parents, and such a server has no sub-issues; neither is an error.
- **S13b, part 1**: a parent or sub-issue the user may not see is left out. GitHub can report one as an error beside the data, and the view would have failed for it.
- **S13b, part 1**: GitHub is first asked how many sub-issues each issue has, 100 issues per request, and only those with some are read. Asking for the lists of all issues at once would cost a view 100 times the rows.
- **S13b, part 1**: creating under a parent belongs to this part, because GitHub's create dropped the parent of an imported row, of a script, and of a new row when `parent` is among the fields it copies from the last one (Preferences; not by default). The parent is read before the issue is created. When the issue exists but cannot be put under its parent, the create reports that with the new key, and the draft is not sent again by itself.
- **S13b, part 1**: the parents a view does not hold are read together, 100 per request, and a cancel ends that. What GitHub does not answer that way (a pull request, a renamed repository) is looked up by its own address, as a single key still is; the parent's title then takes one more query, and without it the key alone is shown.
- **S13b, part 1**: a null for an issue counts as "gone" only with GitHub's own not-found error. Any other gap is an error or marks the list as not all read, so that the sync keeps the cached rows (security review).
- **S13b, part 1**: GitHub requests now say that their body is JSON. They were labelled as a form, which GitHub accepts.
- **S13b, part 1**, not done: changing the parent of an existing issue, and a check against live GitHub. One thing to look at there: whether the count of sub-issues includes those the user may not see. A list shorter than the count is taken as complete for now.
- **S13b, part 2**: the monitor refuses a list only when it was not read to the end, and no longer because of a warning about the query. The grid leaves out the same parts, so both see one list (the GitHub half of #2941).
- **S13b, part 2**: a list whose number of matches changed between two pages, that has an issue twice, or whose answer is unclear is not a full sync (security review). A match that goes away moves the ones after it up, so an issue that is still in the view is never served: the monitor took it out of the grid, and the sync deleted its cached row. The rows are shown as before, with a note that one may be missing. Two changes that cancel each other out are not seen (#3412).
- **S13b, part 2**: after such a load the view's own list is not known, or stays the one before, until the next complete load. On a first load, sub-issues can then be reported as having left (#3412).
- **S13b, part 2**: a check that reads keys only can finish where the grid's own load is cut short by its size or time limit. Sub-issues in such a grid are then reported as having left until the next reload; their cached rows stay. The fix belongs in the shared monitor (#3412).
- **S13b, part 2**: no test covers the time limit of a whole read, because the smallest one that can be set is 5 seconds. The size, result and page limits are covered.
- **S13b, part 2**: the reason an issue left comes from the latest 25 entries of its timeline. A move on a project board is not read: GitHub's search does not filter by it, so it is not why an issue left.
- **S13b, part 2**: `is:open` and `label:bug` now count as naming the state and the labels, so that the list says "State: open -> closed" and not "possibly".
- **S13b, part 2**, not checked against a live server: how a GitHub Enterprise server refuses an event it does not know. The error codes are from memory of GitHub's GraphQL library; with any other code the list compares rows, as before.
- **S13c**: before a change check stops early it asks once more, for the issue changed longest ago. A server that ignores the order can answer with rows that look sorted (issues that were never edited), and the check would then miss an edit of an older issue. Without a clear answer it reads the whole list, as before.
- **S13c**: the parent is always the key alone, not `KEY - Summary`. The title is known only when the parent happens to be on a page already read, so it would come and go between two loads and be reported as a change.
- **S13c**: the row of an issue whose parent is in a project that the key's user cannot list has no parent field; an empty one would say that there is no parent. When the projects could not be read at all, the list does not count as complete.
- **S13c**: a read by key that ends before it met every issue asks for the missing ones by their own address, at most 20, and is an error when that does not settle it. "Not found" counts only when the server knows such addresses, which an issue of the list shows. A refusal (403 or 400) of such a request settles nothing. A 403 that asks to wait is no refusal of the project any more, but an error. With more than 20 the whole read fails, and that sync removes nothing. It used to answer with the issues it had met, and the sync then dropped the cached parents it did not name (code review).
- **S13c**: reads by key can be cancelled, and all requests of one read share one time limit (security review). The parent walk of a sync starts on Plane with this slice, and it could name many projects.
- **S13c**: no test covers that shared time limit, because the smallest one that can be set is 5 seconds.
- **S13c**, not done: comparing the rows served with the total. A server whose total differs for another reason would never count as complete, and deleted issues would then stay.
- **S13c**: a change that leaves an issue's own time alone (a renamed state, label or person) now waits for the next sync. The check saw it before, because it read every issue.
- **S13c**: a server that sends no total is believed unless a row comes twice. The open-source edition always sends it.
- **S13c**: a repeated row or a new total between two pages means that the list is not complete, as on GitHub. Two changes that cancel each other out are not seen (#3412).
- **S13c**: an issue that is gone is left out of the history instead of failing it, because the caller then asks whether it still exists. Every other failure is an error.
- **S13c**, not checked against a live Plane server, and Plane Cloud may differ from the open-source edition.
- **S9**: watching starts from a "Watch" item in the right-click menu of a key, on every tracker that supports it, Jira included. The plan did not list it: the Watchers column was the only place, and only Jira fills that column. The item acts on the clicked key alone and names it.
- **S9**: Linear does not get a Watchers column, although it could (`Issue.subscribers`). Every list of issues would carry up to 100 people per row. `users.watchers` reads them for one issue.
- **S9**: GitHub's list of watchers is refused with a message of its own, because GitHub only tells a user about their own subscription.
- **S9**: the GitHub subscription is not sent again after a lost reply within one call. The offline queue may send it again later. It sets a state, and setting it again changes nothing.
- **S9**, not checked against live accounts: which permission a GitHub token needs for `updateSubscription`. A refusal is shown to the user.
- **S9**: a watch or comment made in a GitHub pane waits in the offline queue while the settings name another GitHub server. `GitHubClient` sends to the server of the settings, so it could reach an issue with the same key there. Another repository on the same server does not matter, because the key names it. Linear and Plane refuse such a write themselves. Live field edits have the same fault and are #3444.
- **After S9** (#3444): a field edit made in a GitHub pane waits the same way, and `GitHubClient` itself refuses a write once the settings name another server, as the Linear and Plane clients do. That covers a new issue too.
- **After S9** (#3451), in the same PR: a direct bug report creates its issue with its own server and token. The client took both from the tracker settings. What was left, a report without an address of its own that went to the tracker's server, was #3452, fixed by #3550.
- **S9** also carries two corrections found while S13c was in review. A gap in Plane's older list of projects keeps the cached issues also when the list names some of the parents. The test of a cancelled read (`tests/Core/TrackerHttpFaults.test.cpp`, #2919) no longer frees what its server thread still waits on.
- **S8b**, not checked against a live workspace: that a plain profile address becomes a mention comes from Linear's documentation, read as search excerpts because the site could not be opened; the field and filter names come from its published schema. The live write program checks both.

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
