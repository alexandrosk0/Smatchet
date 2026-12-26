# Tracker

The subsystem that talks to issue trackers (Jira, Plane, GitHub) behind one backend-agnostic interface. Rules: [`AGENTS.md`](AGENTS.md). Orientation / request flow: [`README.md`](README.md). System-wide glossary: [`../../../../docs/CONTEXT.md`](../../../../docs/CONTEXT.md).

## Language

### Backend abstraction

**ITrackerBackend**:
The backend-agnostic facade for one active tracker, exposing six role interfaces; one live instance is held per active tracker and swapped on a tracker switch.
_Avoid_: ITrackerClient (deleted — see Flagged ambiguities), "the client", "the API"

**ITrackerIssueReader**:
The role that fetches issues — synchronously or streamed in batches — as `CachedTicket` rows.

**ITrackerConnectivity**:
The role that probes reachability (authenticated / auth-or-config-error / transport-down / service-unavailable), reports the tracker-type string, and lists/extracts projects.

**ITrackerFieldCatalog**:
The role that fetches a project's field catalog, per-issue edit metadata, and components.

**ITrackerIssueMutations**:
The role that builds create/update payloads and performs issue create, field update, attachment, and sprint-assignment writes.

**ITrackerCollaboration**:
The role that handles comments, watchers, votes, worklogs, and user search. Nullable — a backend that returns `nullptr` here supports none of these; callers hide the features (UI gates on the null-check), never crash. Every in-tree client returns itself (`PlaneClient::Collaboration()` included); a feature one of them lacks is refused per call or gated by a capability flag.

**ITrackerActivity**:
The role that produces a user's tracker activity feed and group membership (`TrackerActivityEntry` rows, group rosters). Nullable, separate from **ITrackerCollaboration** so a backend can support activity without claiming comments/watchers/votes ([ADR-0021](../../../../docs/adr/0021-itracker-activity-sixth-role.md); lands with the User Info Window plan).

**Role interface**:
One of the six capability-sliced interfaces (`ITrackerIssueReader`, `ITrackerConnectivity`, `ITrackerFieldCatalog`, `ITrackerIssueMutations`, `ITrackerCollaboration`, `ITrackerActivity`) that `ITrackerBackend` aggregates; the last four are nullable — a backend returns `nullptr` for a capability it doesn't support.

**Backend** (concrete):
A per-tracker implementation of the roles it supports — `JiraClient`, `PlaneClient`, or `GitHubClient`.
_Avoid_: "driver", "adapter"

**Jira backend instance**:
One Jira origin with optional per-instance email/token. Index 0 is the first site; extras inherit empty credentials from it. Not a separate tracker kind.

**Active Jira domain**:
The instance Views - Jira, the live `JiraClient`, and the ticket cache namespace currently talk to. Its cache namespace is the site-and-account key `Jira@<host>#<account hash>` (`Config/CacheBackendKeyPure.h`, #2268).

**Fixture backend**:
A read-only backend (`GitHubFixtureBackend`, `PlaneFixtureBackend`) that loads canned JSON from disk instead of a live API; writes are logged no-ops.

**TrackerIssueKey**:
The canonical, opaque issue identifier carried across the backend virtuals, with a per-backend shape (Jira `PROJ-123`, Plane `PROJ-123` or a UUID when the project prefix is unknown, GitHub `owner/repo#N`, Linear `ENG-123`); only the owning backend parses it.

**Issue reference**:
What a user types or pastes to name an issue: a key (`proj-12`, or a GitHub `owner/repo#12`), or a link with one in it. A key is read from a link only where a tracker puts one: a GitHub `github.com/<owner>/<repo>/issues/12`, `/pull/12` or `/pulls/12` URL (read as `owner/repo#12`; on github.com only these are read); a `selectedIssue=` query parameter (as on a Jira board); the path segment right after `/browse/`, `/issues/` or `/issue/` (Jira `/browse/PROJ-12` and `/issues/PROJ-12`, Linear `/issue/ENG-123/<slug>`, YouTrack); or the key that ends a Jira Service Management queue or portal link (`/servicedesk/projects/SD/queues/custom/1/SD-12`, `/servicedesk/customer/portal/2/SD-12`). A key-shaped segment anywhere else in a URL (a wiki page `Release-2`, a file `ADR-12`) is not read as a key: the link is rejected with `IssueRefNoKeyInUrl`, because a key read from it could become a ticket's parent in a write. `TrackerParseExplain::ParseIssueReference` turns the reference into the **TrackerIssueKey** the owning backend already uses and does nothing else: it never asks whether the issue exists. Distinct from a **TrackerIssueKey**, which is already canonical and opaque.

**Parse message**:
The closed set of reasons a typed value cannot be used (`TrackerParseExplain::ParseMessageId`), each with the part that is wrong (`Arg`, a byte span) and one localized sentence in `DescribeParseMessage` that says how to fix it. The parse-and-explain layer (durations, dates, issue references, site URLs, executable paths, query structure) returns a value plus its canonical text, or a **Parse message**; the inline error widget (`Ui/SmatchetInlineError.h`) is the only thing that draws one under a field.

### User & activity

**TrackerActivityEntry**:
One row of a user's tracker activity feed — timestamp, issue key, issue URL, summary, action label, details. Transient (in-memory), rebuilt per User-Info-Window open and dropped by `ClearUserActivity`; never persisted (it is **not** a `CachedTicket`). Sourced per-backend through **ITrackerActivity**, always scoped to one project/repo — never instance-wide (Jira: JQL `assignee was/reporter was` window + `project =` clause + changelog scan; Plane: issue history; GitHub: repo issue events); a `nullptr`-Activity backend yields an empty feed.

**Mention token**:
The text `[@Display Name](mention:<id>)` inside Markdown, where `<id>` is the tracker's opaque account id (1-128 bytes of `[A-Za-z0-9:._~-]`). Backend-neutral: it lives in local drafts, the offline queue and the composer buffers as plain text, and only the converters read it — `MarkdownToAdf` writes an ADF `mention` node, `MarkdownToHtml` writes plain `@Display Name`, GitHub's client writes `@login` (`MentionTokensToLogins`), Linear's writes the person's profile address (`MentionsForSending`, which looks it up), and `AdfToMarkdown` writes the token back only when asked (the long-text editor), so a mention survives an edit. A link, not a new syntax: md4c already parses it, as it does `attachment:<id>`. Helpers: `Ui/MarkdownMentionPure.h`. _Avoid_: "mention node" for the text form — that is the ADF node Jira stores.

**Group roster**:
The in-memory map of group name → member names, loaded on demand from the active backend's **ITrackerActivity** role (`GroupMemberCache`); group membership lives on Activity, not **ITrackerCollaboration**. Transient — no SQLite, no schema. _Avoid_: "group catalog" (collides with **Field catalog**, which is the project field schema).

### Field model

**TrackerField**:
The schema of one editable field — id, name, backend type, normalized family, and allowed options.

**TrackerFieldFamily**:
The normalized kind of a field (Text, Number, Date, Labels, UserSingle/Multi, SelectSingle/Multi, CascadingSelect, Sprint, Status, IssueType, …) that abstracts over per-backend native type strings.
_Avoid_: "field type" (ambiguous — see Flagged ambiguities)

**TrackerFieldOption**:
One allowed value of a select/option field — id, value, and children for cascading selects.

**Field catalog**:
A project's full set of fields + components + issue-type metadata (`TrackerFieldCatalogResult`), fetched per project and persisted in `FieldCatalogCache`.

**Field payload**:
The backend-shaped JSON that a field's raw string values build into via `TrackerFieldPayload` — the write side of the field flow.

### Issue creation

**IssueDraft**:
The in-progress create-or-update payload — project, issue type, field values, staged attachments — before it reaches a backend.

**Staged attachment**:
A file the app holds its own copy of, shown as a chip on a draft or in the comment composer, not yet sent; one not uploaded once its issue exists is an **attachment leftover**, which becomes an attachment upload rather than a pending write.
_Avoid_: pending attachment.

**IssueCreatePipeline**:
The orchestration that validates an `IssueDraft`, builds its payload, POSTs/PUTs it, attaches files, and seeds the local cache with the new row.

**Set-replace**:
The `UpdateField` contract for multi-value fields (labels/assignees/components) — `values` is the intended **full set** after the edit, not a delta.

### Query

**JqlProjectScope**:
The helper set that reads or rewrites the `project = …` clause of a JQL string.

**Suggest engine**:
The per-query-language autocomplete (`JqlSuggestEngine` for Jira JQL, `PlaneQuerySuggestEngine` for Plane filters) producing a `QuerySuggestBuild`.

**GitHubQueryFromJql**:
The translator that maps a JQL query into GitHub search qualifiers, since GitHub has no JQL. A GitHub or Linear (`LinearQueryFromJql`) view query is written as JQL, and only a translated subset of it reaches the tracker; the rest is dropped with a warning.

**Key clause**:
The per-language query clause naming explicit issue keys. Jira JQL (`key in (…)`) filters server-side; Linear (`key = "ENG-42"`) does too, one key only; Plane (`{"project_id":"PROJ","key":"PROJ-123"}`) and GitHub (`key = "owner/repo#N"`) filter client-side as a post-fetch step — the **only** clauses Plane evaluates locally (see Flagged ambiguities). `ITrackerIssueReader::BuildIssueKeyQuery` writes the clause for each tracker. A Plane view query filters by key only.

**Facet clause**:
One condition of a view query on a field a filter chip can show (status, assignee, labels and a few more, per dialect), which the tracker applies as written: `query_facets::FacetClause`, with the canonical field id, the operator, the values and the span in the query. A condition the tracker drops, changes or applies in part is not a facet clause; it is kept byte for byte, and in a GitHub or Linear query it locks its field.

**Chippable query**:
A query whose top level is a list of clauses joined by `AND` (a trailing `ORDER BY` aside), so each clause can be read, added, replaced or removed on its own. A parenthesized group is one opaque clause in Jql and makes a GitHub or Linear query not chippable, as does a second clause on one field in Linear.

### Change monitoring

**Salient field**:
A tracker field whose change raises a ticket-change notification. The salient set is a fixed roster of canonical **roles** — Status, Assignee, Priority, Summary, DueDate, Sprint, Labels, Components — each resolved per-backend to its concrete field id(s). A change to a non-salient field (description, an arbitrary custom field, comment/watcher churn) does **not** notify.
_Avoid_: "watched field" / "tracked field" (collides with **Tracked set**); "canonicalId" (no such concept — salience is a role roster, not a field-id namespace).

**Tracked set**:
The set of issue keys a pane's change-monitor currently treats as in-view — the pane's in-memory `ActiveTickets` keys at poll time. Per-pane and transient: never persisted, because the local cache is keyed per-backend (not per-view) and so cannot supply it. A pane whose `ActiveTickets` was evicted has no tracked set and is not monitored.

**Since anchor**:
The per-pane timestamp marking the last successful change-poll; the monitor asks the backend for issues updated at/after (anchor minus one interval) so a skipped or slept poll never silently drops a change. In-memory and session-only; the first poll establishes the baseline silently (no backfill notifications).

## Relationships

- An **ITrackerBackend** aggregates exactly six **role interfaces**; `FieldCatalog`, `Mutations`, `Collaboration`, and `Activity` may be `nullptr` (capability unsupported).
- A concrete **Backend** (`JiraClient` / `PlaneClient` / `GitHubClient`) implements the roles it supports for one tracker; a **Fixture backend** stands in for a live one in tests.
- An **IssueDraft** flows through the **IssueCreatePipeline** → **ITrackerIssueMutations** → the backend's HTTP layer.
- **ITrackerIssueReader** returns **CachedTicket** rows (owned by Persistence, not Tracker).
- Every write enqueues through **OfflineQueueService** (owned by Sync) and emits a **BackendAuditTrail** pair (owned by Persistence).
- A **TrackerField**'s **TrackerFieldFamily** decides which **Field payload** builder runs; **set-replace** governs the multi-value ones.
- A pane's change-monitor diffs its **tracked set** each poll (bounded by the **since anchor**); only a change to a **salient field** raises a notification.

## Example dialogue

> **Dev:** "I'm adding label editing for GitHub — do I call `UpdateField` with just the new label?"
> **Domain expert:** "No. `UpdateField` is **set-replace** — pass the full intended label set. Jira and Plane are natively set-replace; `GitHubClient` reconciles internally (it pre-fetches the current labels and diffs), so from your side it's still one set-replace call on `ITrackerIssueMutations`."
> **Dev:** "And that `ITrackerIssueMutations` — that's part of the old `ITrackerClient`?"
> **Domain expert:** "There is no `ITrackerClient` anymore. It was split into `ITrackerBackend` plus the **role interfaces**; `ITrackerIssueMutations` is the write one."

## Flagged ambiguities

- **`ITrackerClient`** was the original monolithic backend interface. **Resolved:** deleted and split into **ITrackerBackend** + the **role interfaces** (five at the split; **ITrackerActivity** added later as the sixth). Never reintroduce the name — any surviving reference is stale.
- **`CachedTicket`** looks Tracker-owned because `ITrackerIssueReader` returns it, but it is **owned by Persistence** (the SQLite cache row). **Resolved:** Tracker produces/reads it; Persistence owns its schema and lifetime.
- **"field type"** was used for both the backend-native type string and the normalized kind. **Resolved:** the cross-backend abstraction is **TrackerFieldFamily**; "type" alone means the raw backend string only.
- **Plane filter mini-language** looks like a query language but has **no general evaluator** — clauses drive autocomplete and project-scope extraction only; the fetch returns the whole project. **Resolved:** only the **key clause** is evaluated (client-side post-filter); don't describe other Plane clauses as "filtering" anything.
