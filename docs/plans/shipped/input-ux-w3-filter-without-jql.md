# Plan — input UX Wave 3: filter without JQL
<!-- plan-date: 2026-11-21 -->

> **Slug**: `input-ux-w3-filter-without-jql` (matches this file's basename without `.md`).
>
> **Status**: `shipped` — seven PRs (S1 → S7) against `develop`; S6, the last, archives this plan.
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

[`docs/audits/INPUT_UX_AUDIT.md`](../../audits/INPUT_UX_AUDIT.md) § 5.3 lists "filter without JQL" as one Wave 3 structural item: suggestions and facet chips in the grid search box, and inline query errors (**#61**, **#63**, #68). § 7.6 has the evidence. Today the per-pane grid search box (`##GridFilter`, `DrawGridSearchBox` in `SmatchetGridHeaderUi.cpp`) sorts what is typed into a ticket key, a structured query or plain title text (`GridSearchInputClassifier.h`). It has no suggestions, no way to filter by status, assignee or label without writing a query, and no list of earlier queries. The only place with query autocomplete is the Views dashboard's Filter tab.

Two Wave 2 pieces already cover part of this, and this plan builds on them:

- **Piece 4.5, tolerant parsing** ([`docs/plans/input-ux-w2-tolerant-parsing.md`](../input-ux-w2-tolerant-parsing.md), merged in #2441 as `3d1ff166f`) added `JqlQueryValidate::ValidateQuery`, the `ParseMessage` type and the inline error widget (`Ui/SmatchetInlineError.h`). A malformed query typed in the grid box is now refused on Enter, but with a toast; the dashboard editor has the inline line. That plan's § Out of scope names "the inline error under the grid search box itself" as the follow-up. This plan is that follow-up.
- **Piece 4.7, one matcher** ([`docs/plans/input-ux-w2-one-matcher.md`](../input-ux-w2-one-matcher.md), merged in #2456) routed pickers, the grid title search and field-name suggestions through `TextMatchPure.h` (#62 and #67 are closed). Its debt entry `docs/self-improvement/categories/debt/2026-11-19-one-matcher-deferred.md` leaves a "showing close matches" cue under the grid search box unbuilt. That cue shares the line this plan adds, so this plan builds it (S7).

Three facts about the query layer shape the design (all verified in the source):

- **Jira, GitHub and Linear views are written in JQL.** Jira sends it as is. GitHub and Linear translate a safe subset at fetch time and drop the rest with a warning (`TranslateJqlToGitHubSearch` in `Tracker/GitHubQueryFromJql.h`, `TranslateJqlToLinearFilter` in `Tracker/LinearQueryFromJql.h`).
- **A Plane view query does not filter by field.** It carries only a project id and a key clause (`Tracker/PlaneProjectScope.h`), and the page fetch sends no status, assignee or label parameter (`PlaneIssueSearch.cpp`, `per_page` / `expand` / `cursor` / `sequence_id__in` / `updated_at__gte` only). The Tracker glossary says the same: the Plane filter mini-language "has no general evaluator".
- **A Linear pane is classified as Jira today.** `GridSearchBackend` has no `Linear` value, and `GridSearchBackendFromKey` sends "Linear" to `Jira`. So a Linear pane's query is validated against the app-wide Jira-style catalog, and `assignee = "Jane"` is rewritten to an account id even though Linear matches assignees by name.

After this lands, a user who knows no query language can filter a Jira, GitHub or Linear grid pane from its header. A **+ Filter** button adds a chip for status, assignee, label and a few more fields, picked from lists that work offline. Typing a field name in the search box of a Jira pane offers the field and its values. A malformed query shows what is wrong under the box while it is typed, and a query the tracker rejected, or partly ignored, says so in the same place. An empty focused box lists the last ten queries applied on that tracker, kept across restarts.

Closes (audit § 7.6): **#61**, **#63** (the rest: the line under the grid box, the funnel tooltip, the tracker's answer after sync), #68. Also closes the "close matches" item of the one-matcher debt entry. Not closed here: #64, #65, #70 (§ Out of scope).

## Approach

**Chips edit the view's query; the box keeps its three modes.** A chip row under the pane's toolbar shows the conditions of the pane's own view query (`ViewDefinition::Jql`), never those of another pane's view standing in while this pane is unfocused. Adding, changing or removing a chip rewrites that string with a new pure clause editor in the Tracker subsystem (`QueryFacetClausesPure`) and applies it through the existing `SmatchetUI::applyQueryToPaneView`. The change is therefore an unsaved edit with the Save / Discard strip, exactly like a query typed in the box. The box's own text is never touched by a chip, so a title search still narrows the rows the chips fetched. The trade-off: one string of record and no new view storage shape, at the price that a chip can only say what the pane's backend can evaluate. The GitHub label chip is single-value, and a Plane pane gets no chips (the button is drawn disabled and its tooltip says why).

**Suggestions reuse the dashboard's autocomplete shell, and never take a title search.** The box moves to `SmatchetInput::TextBuf` with the existing `TrackerQueryAcp_InputTextCallback`. A pure function (`SuggestModeFor`) picks one of three modes for the box that holds the caret. *Recents*: the box is empty, on any tracker, and the list holds the recent queries. *Query*: a Jira pane whose text is query-like (it already classifies as a query, the caret follows a field and an operator, or the whole text is one word of two or more letters that starts a field name), and the list comes from the Jira suggestion engine. *Off*: everything else, with no list. The shell's key handling runs in all three modes, so Enter always reaches the box. No row is highlighted until the user presses Down, and a mouse hover does not select a row, so a bare Enter keeps today's route (title filter, key jump or query apply). Autocomplete state cannot live on `GridPane`, which is copied by value while `JqlEditorState` owns two `std::future`s. One session-level `JqlEditorState gridSearchAcp` serves whichever pane's box has the caret. When the owning pane changes it is cleared field by field, the way the Views editor clears its own on a view load, and never replaced as a whole: destroying a running future would block the UI thread until its request returned. The user names it resolved are dropped on that change, so they always belong to the pane being queried. Recent queries are stored in the shared recents store (`RecentSelections.h`), one list per tracker instance.

**One line under the box says what is wrong.** The box validates its text only when the text, the pane's backend or its field-catalog revision changes, and one pure function (`PickGridSearchLine`) picks what to show, in this order: a blocking parse error, the tracker's refusal of the last applied query, a warning (an unknown field on Jira, or a clause GitHub or Linear will ignore), then the "close matches" hint. The GitHub and Linear warning is known before Enter, because the pure translators the fetch uses are run on the typed text. The line is drawn with the existing inline error widget as an overlay on its own background plate, so the toolbar does not move, and the funnel glyph's tooltip repeats it. While the suggestion list is open the line is drawn under the list, not under the box. The tracker's refusal comes from the pane's own last sync session: a small Sync change records how a session ended and for which view and query, and the box reads it once the session for its query has finished.

## Interface contracts

No change to `ITrackerBackend` or its six role interfaces, to view storage, the SQLite cache, MCP tool schemas or sol2 bindings. Dialect knowledge stays in one Tracker pure TU; the Ui maps a pane's backend key to a dialect.

```cpp
// Source/Core/include/Tracker/QueryFacetClausesPure.h (new; .cpp beside it) — no I/O, no ImGui, C++14
namespace query_facets {
enum class FacetDialect : unsigned char { Jql, GitHubSubset, LinearSubset };   // Plane has no dialect
enum class FacetOp : unsigned char { Eq, NotEq, In, NotIn };
struct FacetClause {
    std::string FieldId;                 // the canonical facet id (CanonicalFacetField), not the typed spelling
    FacetOp Op = FacetOp::Eq; std::vector<std::string> Values;
    bool CurrentUser = false;            // the value is currentUser()
    std::size_t At = 0, Len = 0;         // byte span in the parsed query
};
struct FacetParse {
    bool Chippable = false;              // top level is AND-only; see the round-trip rule below
                                         // (in Jql a parenthesized group is one opaque OtherSpans entry)
    std::vector<FacetClause> Clauses;    // facet-field clauses the tracker applies as written (the chip rule below)
    std::vector<std::pair<std::size_t, std::size_t>> OtherSpans;   // every other clause, byte-for-byte
    std::vector<std::string> LockedFieldIds;   // subset dialects: facet fields named by a clause that is not a chip
    std::size_t OrderByAt = std::string::npos;   // the top-level ORDER BY tail; set for a non-chippable query too
};
FacetParse ParseFacetClauses(const std::string& query, FacetDialect d, const std::vector<std::string>& facetFieldIds);
// Adds one clause and changes no existing one: " AND <clause>" goes after the filter and before the ORDER BY
// tail; an empty filter gets the clause alone. A query that is not chippable has its filter wrapped first, and
// only its filter: "(<filter>) AND <clause>", then the unchanged ORDER BY tail. Quoting is per dialect: Jql uses
// tracker_query_suggest::QueryQuotedValue (backslash escapes); the two subset dialects write plain "value",
// because their translators read no escapes.
std::string AddFacetClause(const std::string& query, FacetDialect d, const FacetClause& clause);
// Rewrites the one clause at [at, at + len), a FacetClause span from ParseFacetClauses on this same string, and
// leaves every other byte as it is. A span outside the string returns the query unchanged.
std::string ReplaceFacetClause(const std::string& query, FacetDialect d, std::size_t at, std::size_t len,
                               const FacetClause& clause);
std::string RemoveFacetClause(const std::string& query, std::size_t at, std::size_t len);   // drops the clause and one adjacent AND
bool DialectSupports(FacetDialect d, const std::string& fieldId, FacetOp op, std::size_t valueCount);
// The facet id a typed field name stands for in this dialect, or empty when it is not a facet field. Matches
// without case and through the translator's own aliases: Linear state -> status, label -> labels,
// creator -> reporter; GitHub label -> labels, author -> reporter. Jql has no alias here, only case.
std::string CanonicalFacetField(FacetDialect d, const std::string& typedField);
// True when the dialect writes one clause per value on this field, so several clauses on it are normal:
// GitHubSubset "labels" only.
bool FieldRepeats(FacetDialect d, const std::string& fieldId);
// False for a value the dialect cannot write safely: one holding a double quote in a subset dialect, or a comma
// inside a Linear IN list. A picker draws such an option disabled, with the reason.
bool ValueSupported(FacetDialect d, const std::string& value, bool inList);
// The facet field ids a dialect can filter by, in menu order.
const std::vector<std::string>& FacetFieldIds(FacetDialect d);
// What the dialect's translator will ignore in `query`, as its own warning text; empty for Jql or when nothing is
// ignored. Runs TranslateJqlToGitHubSearch / TranslateJqlToLinearFilter on the query without its ORDER BY tail,
// which both always report and which is not a filter.
std::string IgnoredClauseNote(const std::string& query, FacetDialect d);
}
```

**Round-trip rule.** A query is `Chippable` when its top level is joined by `AND` only, it has no top-level `OR` or `NOT`, the parentheses inside a clause are only `IN` lists and the `()` of `currentUser()`, and every clause is `<field> (= | != | IN | NOT IN) <value | currentUser() | (list)>`. In the Jql dialect one more operand is allowed at the top level: a whole parenthesized group, `(…)`, which is kept byte-for-byte as an "other" clause and never looked into. In the two subset dialects a group makes the query not chippable, because their translators drop parentheses; so does a second clause on a field that does not repeat in Linear (§ Add or change). A trailing `ORDER BY …` is kept verbatim. A value is a quoted string or a bare word, as both translators read it. In the GitHub dialect the translator reads `field:value` as `field = value`, and so does the parse: `status:closed`, `label:bug` and `assignee:@me` are clauses on their facet fields. The native `is:open` and `is:closed` tokens are clauses on `status` too, because the translator turns `status = "Open"` into that same `is:open`. Any other `word:value` token (`type:pr`, `is:pr`, `is:merged`) is one more clause, kept as it is. Then:

- a clause on a facet field is a chip that can be changed or removed when the tracker applies it as written. In the Jql dialect every such clause is. In the two subset dialects two tests must both pass. First, a picker could have written the clause: `DialectSupports` accepts its field, operator and value count, and `ValueSupported` accepts each parsed value. That refuses a hand-typed value the translator would read differently without saying so, such as `labels in ("frontend,backend")` on Linear, whose list reader splits the quoted value at the comma. Second, the translator applies the clause whole: `IgnoredClauseNote` on that clause's own text is empty. So an operator the translator drops (`assignee != "bob"` on GitHub), a value it drops (`status = "Blocked"` on GitHub, which maps only the open-like and closed-like names; a priority name Linear does not know), a list it does not take and a clause it applies only in part (`priority in ("High", "Unknown")` on Linear, which keeps High and warns about Unknown) are never editable chips, and the parse holds no second copy of the translators' tables. `DialectSupports` and `ValueSupported` decide what a picker may write, and S1 tests that every clause they allow passes the second test. The parse is memoized per pane (§ State), so the translators run when the query changes, not each frame. A Jira assignee chip shows the person's name, resolved from the saved roster the way `jql_user_display::RenderQueryWithUserNames` does, and falls back to the id;
- every other clause stays byte-for-byte and shows as one read-only chip, "N more conditions", with the text in its tooltip. That includes a clause on a facet field that the tracker does not apply as written, such as `assignee != "bob"`, `status = "Blocked"` or `labels in ("a", "b")` on GitHub: it is never an editable chip. In the subset dialects it still counts as a clause on its field, and it locks that field (`LockedFieldIds`, § Add or change), because the translator may apply part of it. When `IgnoredClauseNote` is not empty for the view's query, the tooltip ends with its text, so the user sees which conditions the tracker does not apply;
- a query that is not chippable shows one read-only chip, "Custom query". On Jira, + Filter still works by wrapping the query, and the result is chippable: `a OR b` becomes `(a OR b) AND status = "Open"`, where the group is one "other" clause and the added condition is an ordinary chip that can be changed or removed. A second + Filter appends and does not wrap again. Removing the added chip leaves `(a OR b)`: the parentheses stay, and the query means what it did. On GitHub and Linear + Filter is disabled with the reason, because their translators drop parentheses.

**Add or change.** A pick made on a chip changes that chip and no other: `ReplaceFacetClause` at the chip's own span, so in `status = "Open" AND status = "Closed"` the second chip rewrites the second clause. + Filter adds a clause with `AddFacetClause`, with one exception: when the picked field already has a chip, with any operator, and the field does not repeat in this dialect (`FieldRepeats` is false), + Filter opens the first such chip's picker, so a second pick on the field edits the clause that is there and + Filter never writes a second clause on such a field. A GitHub label is one clause per value, so `FieldRepeats` is true for it and + Filter always adds: `labels = "a"`, then a pick of `b`, gives `labels = "a" AND labels = "b"` and two chips.

In the two subset dialects a facet field named by a clause that is not a chip is locked: + Filter draws that field disabled, with the reason ("This query already has a condition on this field that the chips cannot edit"). A partly applied clause such as Linear's `priority in ("High", "Unknown")` still writes the `priority` key, and a second clause from + Filter would replace it; the lock covers that case and every other clause the parse cannot stand behind, with one rule. The Jql dialect has no locked fields: there every facet clause is a chip and repeated conditions are joined by AND.

A hand-typed query can still hold two clauses on one field. On Jira and GitHub both take effect, so both are chips. On Linear they do not: `TranslateJqlToLinearFilter` writes one filter key per field and operator, so in `status = "Open" AND status = "Closed"` the second replaces the first and no warning is raised. A chip must stand for a condition that takes effect, so in the Linear dialect a query with two clauses on one field, chips or not, is not chippable: it shows "Custom query", and + Filter is disabled with the reason. The silent replacement itself is the translator's and is listed under § Out of scope.

**One field, several spellings.** Every "same field" test above (the Linear rule, `FieldRepeats`, + Filter opening the chip that is there) compares canonical ids, never the typed text. `ParseFacetClauses` sets `FieldId` through `CanonicalFacetField`, which follows the translators: they match without case, and Linear reads `state` as `status`, `label` as `labels` and `creator` as `reporter`, while GitHub reads `label` as `labels` and `author` as `reporter`. So `status = "Open" AND state = "Closed"` is two clauses on one field on Linear, in either order, and is not chippable; and a clause typed with an alias is a facet chip, not an "other" clause, so no clause that takes effect on a facet field can hide among the other clauses. GitHub's `field:value` shorthand and its `is:open` / `is:closed` tokens count the same way: + Filter → Status on a query that holds `status:closed` or `is:closed` opens that chip and does not add a contradicting `status = "Open"`. The bytes of a clause stay as typed until its chip is changed; `ReplaceFacetClause` then writes the canonical `field = "value"` form.

**Per backend:**

| | Jira | Plane | GitHub | Linear |
|---|---|---|---|---|
| View query | JQL | project id + key clause only | JQL subset, translated | JQL subset, translated |
| Typed suggestions | `BuildJqlSuggestions` (existing) | none | none in this plan | none in this plan |
| Status chip | `status = "X"` / `status in (…)`, by name | none | `status = "Open"` or `"Closed"`, one value | `status in (…)` |
| Assignee chip | `assignee = "<accountId>"` / `currentUser()` | none | `assignee = "<login>"` / `currentUser()`, one value, no `!=` | `assignee = "<name>"` / `currentUser()`, one value |
| Label chip | `labels in (…)` | none | `labels = "x"`, one per chip; several chips are AND | `labels in (…)` |
| Other facets | priority, issuetype, components, fixVersion, resolution, reporter | none | reporter | priority, project, team |
| Validation | `QueryDialect::Jql` + the pane's catalog | `QueryDialect::FieldValue` | `QueryDialect::FieldValue` | `QueryDialect::Jql`, structure only (no catalog: the validator's built-in field names are Jira's and do not include `team`) |
| Offline | lists from the cached catalog and saved roster; live user search paused | recents only | cached lists | cached lists |

**Parse messages** (`Tracker/TrackerFieldValueParseExplain.h`): two ids appended after `QueryUnknownField`: `QueryRejectedByTracker` (Arg: the tracker's text; sentence "The tracker did not run this query: …", which stays true for a sign-in failure) and `QueryClausesDropped` (Arg: `IgnoredClauseNote`'s text; sentence "This tracker will ignore part of the query: …"). Text in `DescribeParseMessage`. Neither blocks; `IsBlockingQueryError` is unchanged.

**Sync** (`Sync/SyncSessionStats.h`): `SyncSessionStats` gains four fields beside `Error`: `bool ErrorTransient = false;`, `bool Cancelled = false;`, and `std::string ViewId;` / `std::string Query;` (the view the session fetched and its query). `Cancelled` is set only where `RecordSessionStats` substitutes its own "cancelled or superseded before a result" text, that is, in the branch where the worker left no error of its own; a worker exception keeps its error and is not cancelled. `ViewId` and `Query` live in session members (`sessionViewId_` exists; `sessionQuery_` is new, set in `StartStreamingSync`) and are copied in `RecordSessionStats`, because `WorkerStats` is reset at session start and overwritten by the worker's result. `TicketSyncService::RecordSessionStats(const std::string& fetchError, bool fetchErrorTransient, bool fullSyncCompleted)` widens from the two-argument form; its one call site, in `FinalizeStreamingSessionIfDone`, already holds the flag as a local. The session's soft warning is not copied: it also carries page-cap and partial-fetch notes that say nothing about the query. The `sync.stats` command's JSON is unchanged.

**AppController**: two per-pane accessors beside `GetPaneAvailableFields`, both UI-thread reads of the pane's own context: `smatchet::sync::SyncSessionStats GetPaneLastSyncSessionStats(const std::string& paneId) const` (an invalid stats object when the pane has no context) and `const std::vector<TrackerUser>& GetPaneAvailableUsers(const std::string& paneId) const` (an empty list then). `GetLastSyncSessionStats` and `GetAvailableUsers` answer for the focused pane only, and each pane's sync service counts its own request ids. A search commit or a chip apply can be replayed on the first frame of a focus switch, while the previous pane is still the focused one, so the box and the chips never use the focused-pane forms.

```cpp
// Source/Core/include/Ui/GridSearchBoxPure.h (new, header-only) — no ImGui, C++14
namespace smatchet { namespace gridsearch {
enum class GridSearchSuggestMode : unsigned char { Off, Recents, Query };
// Recents for empty text on any backend; Query only for a Jira pane whose text is query-like (see § Approach);
// Off otherwise. `fields` may be null (never Query then).
GridSearchSuggestMode SuggestModeFor(const char* text, int cursor, GridSearchBackend b, const std::vector<TrackerField>* fields);
enum class GridSearchLineKind : unsigned char { None, BlockingError, TrackerRejection, Warning, Hint };
struct GridSearchLine { GridSearchLineKind Kind = GridSearchLineKind::None; TrackerParseExplain::ParseMessage Msg; };
GridSearchLine PickGridSearchLine(const TrackerParseExplain::ParseMessage& typed,
                                  const TrackerParseExplain::ParseMessage& rejection, bool closeMatches);
struct QueryRejectWatch { bool Armed = false; std::uint64_t BaselineRequestId = 0;
                          std::string ViewId; std::string Query; double NextPollAt = 0; };
// Resolves only on a finished session newer than the baseline whose ViewId and Query equal the watch's (any other
// session leaves it armed). A non-transient Error gives QueryRejectedByTracker; a transient Error, a cancelled
// session or a clean one gives None. Sets `outResolved` and disarms.
TrackerParseExplain::ParseMessage ResolveQueryRejectWatch(QueryRejectWatch& w, const smatchet::sync::SyncSessionStats& s,
                                                          bool& outResolved);
}}
```

**Classifier** (`Ui/GridSearchInputClassifier.h`): `GridSearchBackend` gains `Linear`; `GridSearchBackendFromKey("Linear")` returns it; `LooksLikeTicketKey` treats a Linear key like a Jira key (the same `TEAM-123` shape, so today's behaviour is kept). The account-id rewrite in `applyGridSearchEnter` stays Jira-only, which stops rewriting a Linear assignee name into an id.

**Autocomplete shell** (`Ui/SmatchetAutocompleteUi.h`, `QuerySuggestTypes.h`, `Ui/SmatchetInput.h`):

- `TrackerQueryAcpCallbackUserData` gains `bool runEngine = true;` and `const QuerySuggestBuild* presetBuild = nullptr;`. With a preset the callback copies it into the build; otherwise it calls `RunSuggestBuild` only when `runEngine` is set; otherwise the build stays empty. The queued-replacement apply and the commit handling (`ResolveAcpCommit`, `jqlWantsApplyFromEnter`) run in all three cases, so Enter on an empty list still reaches the host. There is no build memo: the build runs per frame only for the one box that holds the caret, which is what the Views editor pays today, and the host's build stays a per-frame local.
- `TrackerQueryAcp_DrawPopup` takes a `TrackerQueryAcpPopupOptions { TrackerQuerySuggestKind kind; bool hoverSelects = true; }` and records the popup's screen rectangle on the `JqlEditorState` (`jqlAcpPopupMin` / `jqlAcpPopupMax`, zeroed while it is closed). `TrackerQueryAcp_TickDebouncedUserSearch` takes the kind and a `bool trackerOffline`. Today both read the global `d.cfg.TrackerType`, which is wrong for a pane on another backend, and the user search has no offline pause. With `hoverSelects` off, a hover highlights a row without selecting it; a click still picks.
- `TrackerQueryAcp_ResetForNewOwner(JqlEditorState&)` (new): the field-by-field clear the Views editor does today on a view load, moved into the shell so both hosts share it. It also bumps `jqlAcpUserSearchRequestId`, clears `jqlAcpSearchResolvedUsers` and the id-resolve state, and closes the list. It leaves both futures alone: the poll consumes a finished one, and a running one is never destroyed or reassigned.
- `QuerySuggestion` gains `bool CommitOnPick = false;` and `JqlEditorState` gains `bool jqlAcpCommitAfterReplace = false;`: picking a recent-query row replaces the whole buffer and then applies it.
- `SmatchetInput::TextOptions` gains `ImGuiInputTextCallback callback = nullptr; void* callbackUserData = nullptr;`, passed through by `TextBuf`.
- The key rules do not change, and `ResolveAcpCommit` is not edited: Enter and Tab accept a highlighted row only.

**State.** `GridPane` (copyable, not persisted) gains: the last validated text with its classified kind and `ParseMessage` (`gridSearchCheckedText`, `gridSearchTyped`), keyed also on what the validation read: the pane's backend key and its field-catalog revision (`gridSearchCheckedBackend`, `gridSearchCheckedCatalogRev`, the latter from `GetPaneFieldCatalogRevision(pane.id)`), so a backend change or a catalog load re-validates unchanged text; `gridSearchRejection` and `QueryRejectWatch gridSearchRejectWatch`; the facet memo (`facetSource`, `facetViewId`, `facetDialect`, `facetParse`), re-parsed when the view's id, its query or the pane's dialect changes. The dialect is part of the key because `syncFocusedPaneWithActiveView` can change `pane.backendKey` under an unchanged query, and the same text parses differently per dialect; `bool gridFilterCloseMatches`; `int gridFacetMenuFramesLeft`. `UiDrawSession` gains `JqlEditorState gridSearchAcp` with its owner (`gridSearchAcpPaneId`, `gridSearchAcpCacheKey`), `QuerySuggestBuild gridSearchRecentsBuild` (the recents rows, refilled when a box gains focus), and `PaneDeferredActionKind::GridFacetApply`, whose payload is `paneDeferredSearchText` (the new query) and two new strings, `paneDeferredFacetSource` (the query the chip was computed from) and `paneDeferredFacetViewId` (the id of the view it was read from). `DrainUiDrawSessionFuturesBeforeAppTeardown` (`SmatchetUI_Layout.cpp`) also waits on `gridSearchAcp`'s two futures.

**Recent queries.** Same store, config key and JSON shape as `smatchet::recents`: the `recent_selections` array in the config file (`Source/Core/src/RecentSelections.cpp:16`, `ToJson` `:66`, `FromJson` `:77`, the queued save `:170-181`). No SQLite table and no migration. Scope: `MakeScopeKey(app.PaneCacheBackendKey(pane.id), "query.grid")`. A query scope keeps 10 entries of up to 512 bytes (the box's buffer size); every other scope keeps 5 of 256 as today. The limits come from one internal `LimitsForScope(scope)` that `Record` and `FromJson` both apply. A query is recorded only when a typed query was applied (`ApplyQueryResult::Ok` in `applyGridSearchEnter`), in the form the user typed. A chip change and the User Info "add to query" action do not record. An older build reading the file trims the lists to 5 entries.

**Command.** One new registry entry, `grid.search.add_filter` ("Open the focused pane's + Filter menu"), shaped like `grid.search.focus`: it sets `gridFacetMenuFramesLeft` on the focused pane. No default key. It is reachable from the CLI, the palette, MCP and Lua through the registry, with no schema of its own.

**Plumbing, hop by hop:**

| Flow | Hops |
|---|---|
| Keystroke → list → accept | `DrawGridSearchBox` → `SmatchetInput::TextBuf(label, pane.gridSearchBuf, kGridSearchBufSize, opts)` with `opts.callback = TrackerQueryAcp_InputTextCallback` → `HandleAcpAlwaysEvent` applies a queued replacement, then fills the build (the preset in Recents mode, `RunSuggestBuild(kind, …, *fields, users, …)` in Query mode, nothing in Off mode), then runs the commit handling in every mode → `TrackerQueryAcp_DrawPopup(d, d.gridSearchAcp, rectMin, rectSize, build, merged, {kind, /*hoverSelects=*/false})` → a pick is queued by `TrackerQueryAcp_QueueApplyReplacement` and applied by the next frame's callback. The box honours `jqlAcpWantsJqlInputFocus` only when `d.gridSearchAcpPaneId == pane.id`, so a pick returns the caret to the box it came from. `fields` is `app.GetPaneAvailableFields(pane.id)`, held in a local `shared_ptr` for the frame; `users` is `app.GetPaneAvailableUsers(pane.id)`. |
| Enter | The callback sets `gridSearchAcp.jqlWantsApplyFromEnter` only when no row is highlighted, in every mode. The box latches `PaneDeferredActionKind::GridSearchCommit` from that flag, not from `TextResult::enterCommitted`, because Enter on a highlighted row must not apply. The replay in `drawGridPaneWindows` calls `applyGridSearchEnter`, which on Jira maps names to account ids with `TrackerQueryAcp_QueryWithAccountIds(*paneFields, paneUsers, d.gridSearchAcp, input)` when `d.gridSearchAcpPaneId == target.id`, else with the catalog-only `RenderQueryWithAccountIds` over the pane's fields and users. |
| Esc | While this box's list is showing: the shell dismisses it (`jqlAcpListDismissed`), and the box skips its clear for that press and re-arms `gridSearchFocusFramesLeft`, so it keeps the caret and the text. With no list showing, Esc clears the box as today. |
| Chip pick → apply | Source view: `activeViewForGrid` only when `headerViewIsPanesOwn`, else `app.GetPaneResolvedView(pane.id)`; with neither, + Filter is disabled. Chip or + Filter popup (drawn inside the pane) → `query_facets::AddFacetClause(source.Jql, dialect, clause)` for + Filter, or `query_facets::ReplaceFacetClause(source.Jql, dialect, chip.At, chip.Len, clause)` for a pick on a chip (§ Add or change) → latch `GridFacetApply` with `paneDeferredSearchText = newQuery`, `paneDeferredFacetSource = source.Jql` and `paneDeferredFacetViewId = source.Id` → replay beside the search commit, after the focus switch: dropped unless `target.viewId` equals the recorded id; then `applyQueryToPaneView(app, d, *target, query, &d.paneDeferredFacetSource)`, which makes the pane's view the active one, compares that live view's `Jql` with the expected source and returns `ApplyQueryResult::SourceChanged` without writing when they differ. The guard so reads the object the apply is about to write, never the `GetPaneResolvedView` snapshot, which is written only when the pane's sync is kicked and keeps the saved query through an unsaved apply. For a focused pane the chip source is that same live view, so a second chip edit after an unsaved one passes. For an unfocused pane the source is the snapshot, the query its rows were fetched with; if the live view differs at replay the edit is dropped. A dropped edit raises one Warning toast ("The view changed. Pick the filter again."), as the search commit does for its own refusals, and an edit computed on one view is never applied to another view that happens to hold the same query. A multi-select picker applies once, when its popup closes. |
| Validate → line | Each frame compares the buffer, the pane's backend key and its catalog revision with the checked ones (`gridSearchCheckedText`, `gridSearchCheckedBackend`, `gridSearchCheckedCatalogRev`). Only when one of the three changed: `ClassifyGridSearchInput` and `JqlQueryValidate::ValidateQuery(text, dialect, fields)` (the pane's catalog on Jira, none elsewhere); on a GitHub or Linear pane, when that finds nothing and the text is a query, `query_facets::IgnoredClauseNote(text, dialect)` gives `QueryClausesDropped` → `pane.gridSearchTyped` → `PickGridSearchLine(…)` → `DrawInlineParseErrorBelowItem(msg)`, or `DrawInlineParseErrorBelowRect` under the popup's recorded rectangle while this box's list is open (a hint through `DrawInlineParseHintBelowRect`). The funnel tooltip appends `DescribeParseMessage(line.Msg)`. The Enter refusal keeps its early return in `applyGridSearchEnter`; its toast is removed because the line is already showing. |
| Tracker's answer → line | A successful apply (typed or chip) arms `pane.gridSearchRejectWatch` after `applyQueryToPaneView` returns `Ok`, with `BaselineRequestId = app.GetPaneLastSyncSessionStats(target.id).RequestId`, the view id and the query as applied. While it is armed, at most every 250 ms, focused or not: `ResolveQueryRejectWatch(w, app.GetPaneLastSyncSessionStats(pane.id), resolved)` → `pane.gridSearchRejection`. The pane's own stats are read because each pane counts its own request ids. Matching on the view and the query, not only on the request id, keeps an older session that finishes late from being read as this query's answer. The next edit of the box, the next apply and a view switch clear it. |
| Applied → recents → list | `applyGridSearchEnter` on `Ok` → `smatchet::recents::RecordAndPersist(scope, input)` (the config-save worker writes; the frame never waits). In Recents mode the box reads `SharedGet(scope)` once per focus gain into `d.gridSearchRecentsBuild` (rows `{Label = q, Insert = q, CommitOnPick = true}`, replacing the whole buffer) and passes it as `presetBuild`. |

## Files to modify

Grouped by slice (§ Implementation handoff). New files are marked; a synonym grep for `QueryChip|QueryFacet|FacetChip|RecentQuer|GridSearchSuggest|GridSearchAcp|QueryClauseEdit` over `Source/` and `tests/` returns nothing.

**S1 — Tracker: the clause editor and two parse messages**

1. `Source/Core/include/Tracker/QueryFacetClausesPure.h`, `Source/Core/src/Tracker/QueryFacetClausesPure.cpp` (new): § Interface contracts. Includes `TrackerQuerySuggestCommon.h` and the two translator headers only; no cpr, SQLite, ImGui or `Ui/` header.
2. `Source/Core/include/Tracker/TrackerFieldValueParseExplain.h`, `Source/Core/src/Tracker/TrackerFieldValueParseExplainText.cpp`: the two `ParseMessageId` values and their sentences.
3. `Source/Core/src/SmatchetLocalization.cpp`: the two `parse.*` rows with French rows.
4. `Source/Core/src/Tracker/CONTEXT.md`: glossary terms **Facet clause** and **Chippable query**; one line each stating that a Plane view query filters by key only and that GitHub and Linear view queries are a translated JQL subset.
5. `tests/Core/QueryFacetClausesPure.test.cpp` (new), `tests/CMakeLists.txt`: bucket A, added to `add_executable(SmatchetTests …)` and the Linux subset.

**S2 — Sync and AppController: how a session ended, read per pane**

6. `Source/Core/include/Sync/SyncSessionStats.h`, `Source/Core/include/Sync/TicketSyncService.h`, `Source/Core/src/Sync/TicketSyncService.cpp`: § Interface contracts. Also `Source/Core/include/AppController.h`, `Source/Core/src/AppController.cpp`: `GetPaneLastSyncSessionStats` and `GetPaneAvailableUsers`.
7. `tests/Core/TicketSyncService.test.cpp`: stats carry `ErrorTransient`, `Cancelled`, `ViewId` and `Query`; a worker exception is an error and not cancelled; the error-only path is unchanged.

**S3 — Ui: the line under the box**

8. `Source/Core/include/Ui/GridSearchInputClassifier.h`: `GridSearchBackend::Linear`.
9. `Source/Core/include/Ui/GridSearchBoxPure.h` (new): `PickGridSearchLine`, `QueryRejectWatch`, `ResolveQueryRejectWatch` (the suggestion gate arrives in S5).
10. `Source/Core/include/GridPane.h`: the validation memo, the rejection and its watch.
11. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp`: validate on change, draw the line, extend the funnel tooltip, poll the watch.
12. `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`: the dialect, the catalog (`GetPaneAvailableFields`) and the roster (`GetPaneAvailableUsers`) of the pane, no account-id rewrite on Linear, arm the watch on `Ok`, drop the refusal toast.
13. `Source/Core/src/SmatchetLocalization.cpp`: remove `gridsearch.query_refused` if nothing else reads it.
14. `tests/Core/GridSearchBoxPure.test.cpp` (new), `tests/Core/GridSearchInputClassifier.test.cpp`, `tests/CMakeLists.txt`, `tests/ui/tolerant_parse_inline_error.test.cpp`, `tests/ui/grid_search_apply.test.cpp`.

**S4 — Ui: the autocomplete shell takes a second host**

15. `Source/Core/include/Ui/SmatchetInput.h`, `Source/Core/src/Ui/SmatchetInput.cpp`: the callback pass-through.
16. `Source/Core/include/QuerySuggestTypes.h`: `QuerySuggestion::CommitOnPick`.
17. `Source/Core/include/Ui/SmatchetAutocompleteUi.h`, `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp`, `Source/Core/include/Ui/SmatchetUiSession.h` (`jqlAcpCommitAfterReplace`, the popup rectangle): § Interface contracts.
18. `Source/Core/src/Ui/SmatchetViewsDashboardUi_widgets.cpp`, `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`: the dashboard call site passes the popup options and the offline flag, and its view-load reset calls `TrackerQueryAcp_ResetForNewOwner`. Behaviour there changes in one way only: the user search pauses while the tracker is offline.
19. `tests/Core/AutocompleteListNav.test.cpp`: the pick decision for a `CommitOnPick` row. The ImGui-side changes (preset build, engine off, hover) are exercised by S5's bucket-E cases; the existing Views editor UI tests stay green here.

**S5 — Ui: suggestions and recent queries in the box**

20. `Source/Core/include/Ui/GridSearchBoxPure.h`: `SuggestModeFor`.
21. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp`: the box becomes `SmatchetInput::TextBuf` hosting the shell; the three modes; the owner change and its reset; the Esc rule; the recents rows; the placeholder gains an example (`status = Done`).
22. `Source/Core/include/Ui/SmatchetUiSession.h`, `Source/Core/src/Ui/SmatchetUI_Layout.cpp`: `gridSearchAcp` with its owner, `gridSearchRecentsBuild`, and the teardown drain.
23. `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`: the Enter mapping above; record the recent query.
24. `Source/Core/include/RecentSelections.h`, `Source/Core/src/RecentSelections.cpp`: `LimitsForScope` and the query scope.
25. `Source/Core/src/Ui/SmatchetViewsDashboardUi_widgets.cpp`: the dashboard editor lists the same recent queries when it is empty and focused. A pick fills the editor and does not apply (Enter there saves the view; #64).
26. `Source/Core/src/SmatchetLocalization.cpp`, `docs/guides/keyboard-shortcuts.md`: the hint, the "Recent queries" header, the keys.
27. `tests/Core/GridSearchBoxPure.test.cpp`, `tests/Core/RecentSelections.test.cpp`, `tests/ui/grid_search_apply.test.cpp`.

**S6 — Ui + Commands: facet chips**

28. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp`: `DrawGridFacetChips` (new) and the + Filter menu, through `smatchet::dropdown::DrawBody`.
29. `Source/Core/include/GridPane.h`, `Source/Core/include/Ui/SmatchetUiSession.h`, `Source/Core/src/Ui/SmatchetGridPaneWindows.cpp`: the facet memo, `GridFacetApply` with `paneDeferredFacetSource` and `paneDeferredFacetViewId`, and its replay. `Source/Core/include/Ui/SmatchetUI.h`, `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`: `applyQueryToPaneView` takes an optional `const std::string* expectedQuery = nullptr` and `ApplyQueryResult` gains `SourceChanged`, returned after the view id check and before the snapshot and the write; the two existing switches over the result (`applyGridSearchEnter`, and `userInfoAddToQuery` in `Source/Core/src/Ui/SmatchetUI.cpp`) gain the case, which they cannot reach because they pass no expected query. Also `Source/Core/src/Ui/AGENTS.md` § Grid: the list of in-grid view gestures names the search box's query apply and the chips, and says both are unsaved edits through `applyQueryToPaneView`, decided by the Save / Discard strip.
30. `Source/Core/src/Commands/Builtin/BuiltinCommands_Ui.cpp`: `grid.search.add_filter`.
31. `Source/Core/src/SmatchetLocalization.cpp`, `docs/guides/keyboard-shortcuts.md`, `docs/guides/cli.md` (the command list, if the registry-parity gate asks for it).
32. `tests/ui/grid_facet_chips.test.cpp` (new), `tests/ui/CMakeLists.txt` (`_SMATCHET_UI_TEST_SOURCES`).

**S7 — Ui: the "close matches" hint**

33. `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp`: `ApplyGridFilterProjection` sets `pane.gridFilterCloseMatches` when the letters-in-order fallback produced the rows.
34. `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp`, `Source/Core/src/SmatchetLocalization.cpp`: the hint through `PickGridSearchLine`.
35. `docs/self-improvement/categories/debt/2026-11-19-one-matcher-deferred.md`: strike the close-matches item.
36. `tests/ui/grid_search_apply.test.cpp`.

CMake: Core `.cpp` files are globbed into `CORE_SOURCES`; the two new doctest files are listed in `tests/CMakeLists.txt`, the new UI test in `tests/ui/CMakeLists.txt`. No new library target.

### File-level changes

Existing symbols the slices change or call (one per row, for `plan-doc-table-probe.sh`):

| File | Symbol | CMake variable |
|---|---|---|
| `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` | `DrawGridSearchBox` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` | `DrawHeaderViewToolbar` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetGridSearchUi.cpp` | `applyGridSearchEnter` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetGridSearchUi.cpp` | `applyQueryToPaneView` | `CORE_SOURCES` |
| `Source/Core/include/Ui/SmatchetUI.h` | `ApplyQueryResult` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetUI.cpp` | `userInfoAddToQuery` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetGridPaneWindows.cpp` | `GridSearchCommit` | `CORE_SOURCES` |
| `Source/Core/include/Ui/GridSearchInputClassifier.h` | `GridSearchBackendFromKey` | `CORE_SOURCES` |
| `Source/Core/include/Ui/GridSearchInputClassifier.h` | `LooksLikeTicketKey` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` | `HandleAcpAlwaysEvent` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` | `RunSuggestBuild` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` | `TrackerQueryAcp_DrawPopup` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` | `TrackerQueryAcp_TickDebouncedUserSearch` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetAutocompleteUi_detail.cpp` | `ResolveAcpCommit` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetViewsDashboardUi_widgets.cpp` | `TrackerQueryAcpCallbackUserData` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetInput.cpp` | `ClearSearchOnEscape` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetInput.cpp` | `TextBuf` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetUI_Layout.cpp` | `DrainUiDrawSessionFuturesBeforeAppTeardown` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` | `headerViewIsPanesOwn` | `CORE_SOURCES` |
| `Source/Core/include/AppController.h` | `GetPaneResolvedView` | `CORE_SOURCES` |
| `Source/Core/include/AppController.h` | `GetPaneAvailableFields` | `CORE_SOURCES` |
| `Source/Core/src/Tracker/GitHubQueryFromJql.cpp` | `TranslateJqlToGitHubSearch` | `CORE_SOURCES` |
| `Source/Core/src/Tracker/LinearQueryFromJql.cpp` | `TranslateJqlToLinearFilter` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp` | `jqlAcpUserSearchInFlightId` | `CORE_SOURCES` |
| `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp` | `ApplyGridFilterProjection` | `CORE_SOURCES` |
| `Source/Core/src/Sync/TicketSyncService.cpp` | `RecordSessionStats` | `CORE_SOURCES` |
| `Source/Core/src/Sync/TicketSyncService.cpp` | `FinalizeStreamingSessionIfDone` | `CORE_SOURCES` |
| `Source/Core/src/Sync/TicketSyncService.cpp` | `StartStreamingSync` | `CORE_SOURCES` |
| `Source/Core/src/Sync/TicketSyncService.cpp` | `FetchErrorTransient` | `CORE_SOURCES` |
| `Source/Core/src/Tracker/TrackerFieldValueParseExplainText.cpp` | `DescribeParseMessage` | `CORE_SOURCES` |
| `Source/Core/src/Tracker/JqlQueryValidatePure.cpp` | `IsBlockingQueryError` | `CORE_SOURCES` |
| `Source/Core/src/RecentSelections.cpp` | `RecordAndPersist` | `CORE_SOURCES` |
| `Source/Core/src/Commands/Builtin/BuiltinCommands_Ui.cpp` | `grid.search.focus` | `CORE_SOURCES` |

## Existing utilities reused

- `JqlQueryValidate::ValidateQuery` / `IsBlockingQueryError`, `Source/Core/include/Tracker/JqlQueryValidatePure.h:23-28`: the structural check; this plan only changes where its result is shown.
- `DrawInlineParseErrorBelowItem` / `DrawInlineParseErrorBelowRect` / `DrawInlineParseHintBelowRect` / `InlineErrorTextForTests`, `Source/Core/include/Ui/SmatchetInlineError.h`: the one widget that draws a parse message under a field, on its own background plate.
- `TranslateJqlToGitHubSearch`, `Source/Core/include/Tracker/GitHubQueryFromJql.h:85`, and `TranslateJqlToLinearFilter`, `Source/Core/include/Tracker/LinearQueryFromJql.h:55`: their warning is the source of the "will ignore" note.
- `jql_user_display::RenderQueryWithUserNames`, `Source/Core/include/Tracker/JqlUserDisplayPure.h:49`: the name shown on a Jira assignee chip.
- `TrackerQueryAcp_InputTextCallback`, `TrackerQueryAcp_DrawPopup`, `TrackerQueryAcp_QueueApplyReplacement`, `TrackerQueryAcp_QueryWithAccountIds`, `Source/Core/include/Ui/SmatchetAutocompleteUi.h:35-70`: the suggestion list, its keys and the name-to-id mapping.
- `BuildJqlSuggestions`, `Source/Core/include/Tracker/JqlSuggestEngine.h:11`, and `tracker_query_suggest::QueryQuotedValue` / `FindTrackerField`, `Source/Core/include/Tracker/TrackerQuerySuggestCommon.h:27,50`.
- `SmatchetInput::TextBuf` / `ClearSearchOnEscape`, `Source/Core/include/Ui/SmatchetInput.h:81,117`.
- `smatchet::dropdown::DrawBody` / `SingleSelect` / `TickBoxes`, `Source/Core/include/FilterDropdown.h:71-81`: every chip's value picker, with the shared matcher and per-field recent picks (scope `MakeScopeKey(paneCacheKey, fieldId)`, the one the cell pickers use).
- `smatchet::recents::RecordAndPersist` / `SharedGet` / `MakeScopeKey`, `Source/Core/include/RecentSelections.h`: memory reads per frame, saves on the config-save worker.
- `AppController::GetPaneAvailableFields` / `GetPaneResolvedView` / `PaneCacheBackendKey`, `Source/Core/include/AppController.h:1588,1565,1088`.
- `DataFreshnessCue`, `Source/Core/include/DataFreshnessCue.h`: the cue beside a chip picker's cached list.
- `SmatchetUI::applyQueryToPaneView`, `Source/Core/src/Ui/SmatchetGridSearchUi.cpp:160`: the one unsaved-edit apply path.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split. `SmatchetGridHeaderUi.cpp` is 776 lines and gains about 250 across S3 to S7, which stays under the 1,200-line advisory ceiling; `DrawGridFacetChips` and the box each stay under the 200-line draw cap as separate functions.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: the box and the chip row draw for every pane every frame. An unfocused empty box runs no classifier, no validation and no callback; the suggestion build runs only for the one box that holds the caret. Validation, the facet parse and the recents read are memoized on a text, query or focus change. A pane whose view has no conditions draws one disabled-looking + Filter button and no chip row.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: no new I/O on the UI thread. Handing `gridSearchAcp` to another pane never destroys or reassigns a running future, which would wait for its request. The recents save is the existing config-save worker; the Jira user search is the existing debounced worker future, and now also pauses while offline.
- **Pillar 3 (never crash)**: `gridSearchAcp`'s futures are drained at teardown with the other session futures. A chip edit carries the view id and the query it was computed from and is dropped, with a toast, unless the pane's live view still has both (a Discard, a sync or another apply may have changed it under the open popup); spans are bounds-checked as well. A view apply stays behind the deferral latch, never mid-table.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: + Filter is a command and a focusable button; chips are focusable items (Enter opens, Delete removes); the line and the chips use existing theme colours, no new palette token.
- **Pillar 6 (offline-first)**: chip lists come from the pane's cached catalog, the saved user roster and the loaded rows, with a freshness cue when the tracker is offline; "No options" is shown only for a list the tracker answered. No request is sent while offline. A transient sync failure is never shown as "the tracker rejected the query".

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

This PR is docs-only. The gates below bind the implementation slices.

1. **PR-fast CI** — fires for S3, S5, S6, S7: `scripts/dev/perf-scenario-map.json` maps `Source/Core/src/Ui/SmatchetGrid*.cpp` to `priority-grid-scroll` and `cell-edit-burst`; `side-by-side-2-grid` (also in `perf-pr-fast-set.json`) is the one that draws two headers and two chip rows. S1, S2 and S4 fall back to `idle`.
2. **Pillar 2 static scanner** — N/A: no new sync I/O reachable from `ImGui::*`.
3. **Dispatcher drain** — N/A: `MainThreadDispatcher::Drain()` is not touched.
4. **Visible-cue bucket-E harness** — N/A: no new stall path. The user search keeps its "Searching…" row.
5. **Marker inventory** — fires for S5: two permanent markers, `SMATCHET_UI_PERF_SCOPE("grid.search.box")` (once per pane per frame) and `"grid.search.suggest"` (around the suggestion build, active box only); regenerate `docs/perf/MARKER_INVENTORY.md` in that PR.

**Pre-push local check**: `docs/guides/perf-workflow.md` § Gate-check vs baseline (Step 7) against `side-by-side-2-grid` and `priority-grid-scroll` for S3, S5, S6 and S7.

**Override**: none planned.

## Risks / non-goals

- **A suggestion takes over a title search.** Mitigated by the gate, by no pre-highlighted row and by hover not arming Enter; pinned by the bucket-E case "typing `sta` offers `status`, Enter still filters titles".
- **A chip writes a clause the backend ignores.** `DialectSupports` is the only way a picker is offered, and its table is tested against the two translators' own doctest expectations. A drift shows as the `QueryClausesDropped` line after the next sync.
- **A chip rewrite damages a hand-written query.** Only chippable queries are edited in place; everything else is kept byte-for-byte, or has its filter wrapped whole with the `ORDER BY` tail left outside. A chip edit rewrites the clause at that chip's span only. The bucket-A table asserts parse → add → remove returns the original bytes. An edit computed from a view or a query that has since changed is dropped, checked against the live view inside the apply.
- **A value the translator cannot read.** The GitHub and Linear translators handle no escapes, and Linear splits an `IN` list on every comma. `ValueSupported` keeps such a value out of a chip; the user can still type it by hand.
- **A chip or a box acts for the wrong pane.** Fields, users, sync stats and the view are all read per pane (`GetPane…`), never through the focused-pane accessors, and the chip source is the pane's own view. Pinned by a two-tracker bucket-E case.
- **Three things want the strip under the box.** The list opens under the box; the line moves under the list while it is open; the chip row is its own layout row, and the line may cover its start while a message shows.
- **The tracker's answer is attributed to the wrong query.** The watch reads the pane's own sync stats, records the request id, the view id and the query at apply time, and resolves only on a session that matches all of them; a newer apply or an edit clears it. A session that never finishes, or is cancelled, leaves the line empty, not wrong.
- **A non-transient failure that is not about the query** (sign-in, a worker fault) also lands on the line. Its wording does not claim a syntax fault, and the tracker's own text follows it.
- **Backend leakage**: none. No role-interface virtual is added; the Ui names a dialect, not a client.
- **Save format**: the recents JSON shape is unchanged; an older build trims query lists to 5 entries. View storage, config keys and the SQLite cache are untouched.
- **Recent queries hold what the user typed**, which can include names. They sit in the same config file as the saved views that hold the same text.
- **Dual-target**: everything is C++14 and compiles in `SmatchetCore_DX12`; no GLFW or OpenGL include; no `SMATCHET_WITH_*` gating changes.
- **Localization churn**: about 20 new keys. `SmatchetLocalization.cpp` is also edited by the sibling Wave 3 plans, so expect textual rebases.
- **Shared popup id**: the suggestion window name is shared with the dashboard editor. Only one input holds the caret at a time; a UI test keys on the owning input, not the popup name.
- **File overlap with open work**: #2452 edits `AppController.h`, `GridPane.h`, `SmatchetUiSession.h` and `SmatchetActiveProjectGridTable.cpp`; #2450 edits `AppController.h`; #2439 edits `AppController.cpp`; the sibling Wave 3 plan "the grid as a spreadsheet" (slug `input-ux-w3-grid-spreadsheet`, still in review as #2461, so not linked here) edits `SmatchetActiveProjectGridTable.cpp`. § Implementation handoff orders the slices behind them.
- **No `std::regex`**: the clause parser is a hand-written scanner, like the two translators.
- **Non-goals**: a general JQL parser; chips for custom fields (`cf[…]`), dates or numbers; OR or grouping in chips; a Plane filter; typed suggestions on GitHub and Linear; typo tolerance for clause values.

## Implementation handoff

No slice waits on #2441: it merged on 2026-11-20 and its API is on `develop`. S1 and S4 can start at once and in parallel. So can S2, whose two `AppController` accessors are additive lines in files that #2450, #2452 and #2439 also edit: it rebases on whichever lands first. S3, S5, S6 and S7 all write `SmatchetGridHeaderUi.cpp` and run in that order. Each slice is one PR, claims the plan-lock for its write set when it starts, and appends to § Implementation log.

**S1 — clause editor and parse messages**
- **Owner subsystem**: `Source/Core/src/Tracker/` (strict lint zone).
- **Write set**: § Files to modify items 1-5.
- **Pre-resolved decisions**: a pure helper, not a role-interface method (the Tracker leaf's "place the change" rule); there is no Plane dialect; a chip edit replaces the clause at that chip's span (`ReplaceFacetClause`) and an add never replaces (`AddFacetClause`); + Filter opens the existing chip on a field that does not repeat (`FieldRepeats`); `ORDER BY` is kept verbatim and outside any wrap; a non-chippable query has its filter wrapped, never re-parsed; `currentUser()` is the one function call a chippable clause may hold; quoting is per dialect, and a value a subset dialect cannot write is refused by `ValueSupported`, not escaped; `IgnoredClauseNote` calls the translators and adds no second copy of their rules.
- **Inline inventory**: `Source/Core/src/Tracker/GitHubQueryFromJql.cpp` and `Source/Core/src/Tracker/LinearQueryFromJql.cpp` hold the supported-clause lists that `DialectSupports` mirrors (their `SplitTopLevelAnd` is file-private: mirror it, do not export it); `Source/Core/include/Tracker/TrackerFieldValueParseExplain.h:56` (`QueryUnknownField`, the append point).
- **Order**: first; S3 and S6 need it.

**S2 — session stats, per pane**
- **Owner subsystem**: `Source/Core/src/Sync/` (strict lint zone), plus two accessors on `AppController` (include root, no leaf).
- **Write set**: items 6-7.
- **Pre-resolved decisions**: `ErrorTransient` mirrors the local `FinalizeStreamingSessionIfDone` already reads under `QueueMutex`; `Cancelled` is set only in the branch that substitutes the fixed text; `ViewId` and `Query` are session members set on the UI thread in `StartStreamingSync`, never fields of `WorkerStats`; the soft warning is not copied; no new lock, no new thread hop; the `sync.stats` JSON is unchanged. The streaming session is the only path that ends a view fetch (`ApplyIssueFetchPack` has no caller under `Source/Core/src`), so one recording site is enough. The accessors read the pane's own context on the UI thread, like `GetPaneAvailableFields`.
- **Inline inventory**: `Source/Core/src/Sync/TicketSyncService.cpp:676-683` (the locals), `:732` (the call), `:759` (the definition), `:772-777` (the substituted text, inside the empty-`Mode` branch a worker exception also reaches), `:1186-1192` (`StartStreamingSync`, where the session's view is resolved), `:1218` and `:1374` (where `WorkerStats` is reset and overwritten); `Source/Core/include/Sync/SyncSessionStats.h:47` (`Error`); `Source/Core/include/AppController.h:841` (`GetAvailableUsers`, focused pane), `:848` (`GetLastSyncSessionStats`, focused pane), `:1588` (`GetPaneAvailableFields`, the shape to copy).
- **Order**: any time before S3.

**S3 — the line under the box**
- **Owner subsystem**: `Source/Core/src/Ui/` (grid).
- **Write set**: items 8-14.
- **Pre-resolved decisions**: the line replaces the Enter toast; validation runs when the text, the pane's backend key or its catalog revision changes, never per frame; the watch reads the pane's own stats (`GetPaneLastSyncSessionStats`), is polled at most every 250 ms whether or not the pane is focused, and resolves only on a session for the same view and query; a transient failure and a cancelled session show nothing here (the connectivity toast already covers the first); no account-id rewrite on Linear; a Linear pane is validated for structure only; fields and users come from the pane, never from the focused-pane accessors; the line is an overlay and may cover the start of whatever is drawn under the box.
- **Inline inventory**: `Source/Core/src/Ui/SmatchetGridSearchUi.cpp:105-116` (validate and refuse), `:128-131` (the rewrite); `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp:290-296` (glyph and tooltip), `:306` (the Esc clear, already on `SmatchetInput::ClearSearchOnEscape`).
- **Order**: after S1 and S2, and after #2452 merges (both edit `GridPane.h`).

**S4 — the shell takes a second host**
- **Owner subsystem**: `Source/Core/src/Ui/`.
- **Write set**: items 15-19.
- **Pre-resolved decisions**: no behaviour change in the dashboard editor except the offline pause; the kind is a parameter, never read from `d.cfg`; no build memo; `ResolveAcpCommit` and the key rules are not edited; the reset helper clears fields and never touches a future; `QuerySuggestion` stays a C++14 aggregate.
- **Inline inventory**: `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp:106` (`RunSuggestBuild`), `:214` (`HandleAcpAlwaysEvent`; replacement first, build at `:237`, commit handling after), `:303` and `:541` (the two `d.cfg.TrackerType` reads), `:346` (hover sets the selection), `:599-606` (why a running future is never reassigned); `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp:76-92` (the field-by-field reset to move); `Source/Core/src/Ui/SmatchetViewsDashboardUi_widgets.cpp:311` (the one call site); `Source/Core/src/Ui/SmatchetInput.cpp:157` (`TextBuf`).
- **Order**: independent; before S5.

**S5 — suggestions and recent queries**
- **Owner subsystem**: `Source/Core/src/Ui/` (grid). `RecentSelections.{h,cpp}` sits at the include root with no leaf; it rides with this slice as the store's only new caller.
- **Write set**: items 20-27.
- **Pre-resolved decisions**: one session-level `gridSearchAcp`; when the owning pane or its cache key changes it is cleared with `TrackerQueryAcp_ResetForNewOwner`, never replaced; three modes from `SuggestModeFor`, with the shell's commit handling running in all of them; the engine runs on Jira only; no pre-highlighted row and no hover selection; Enter and Tab accept a highlighted row only, as in the Views editor; Esc closes a showing list and keeps the caret, and clears the box only when no list is showing; the focus-return flag is honoured only by the owning pane's box; a recent row applies on pick in the grid box and only fills the dashboard editor; the `##GridFilter` id stays (UI tests key on it); the box stays on `TextBuf` (the dictation router needs the fixed buffer).
- **Inline inventory**: `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp:288-327` (the box); `Source/Core/src/Ui/SmatchetGridPaneWindows.cpp:253` (the replay); `Source/Core/include/Ui/SmatchetUiSession.h:249` (`JqlEditorState`), `:292,307` (its futures), `:994` (`PaneDeferredActionKind`); `Source/Core/include/RecentSelections.h:22-26` (the caps).
- **Order**: after S3 and S4 (and so after #2452, which also edits `SmatchetUiSession.h`).

**S6 — facet chips**
- **Owner subsystem**: `Source/Core/src/Ui/` (grid), with one registry entry in `Source/Core/src/Commands/`. Kept in one slice: the command only sets a pane latch this slice introduces, and it cannot be tested without the menu.
- **Write set**: items 28-32.
- **Pre-resolved decisions**: chips edit the view's query through `applyQueryToPaneView`, never `ViewState` directly; the Ui leaf's § Grid rule lists the in-grid view gestures, and this slice adds the query apply and the chips to it as unsaved edits; the chip source is the pane's own view (`headerViewIsPanesOwn`, else `GetPaneResolvedView`), never a fallback-resolved one; the apply is latched with the view id and the query it was computed from; the replay guard is inside `applyQueryToPaneView` (the optional expected-source argument and `ApplyQueryResult::SourceChanged`), so it compares the live view the apply writes, not the `GetPaneResolvedView` snapshot, and a dropped edit raises one toast; + Filter never writes a second clause on a field that does not repeat; a multi-select picker applies on close; pickers read the pane's catalog, the pane's roster (`GetPaneAvailableUsers`) and, for an empty label list, the labels of the loaded rows, built when the popup opens; a value `ValueSupported` refuses is drawn disabled with the reason; the chip row is its own layout row; a Plane pane draws + Filter disabled with its reason; the command handler runs on the UI thread like `grid.search.focus` (`ui-request-flag-off-thread`).
- **Inline inventory**: `Source/Core/src/Ui/SmatchetGridSearchUi.cpp:160-192` (`applyQueryToPaneView`); `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp:347-357` (`activeViewForGrid` as a fallback, and `headerViewIsPanesOwn`); `Source/Core/src/Ui/AGENTS.md:66` (the gesture list) and `:78` (the fallback-resolved-object rule); `Source/Core/src/Commands/Builtin/BuiltinCommands_Ui.cpp:147` (`grid.search.focus`, the shape to copy); `Source/Core/include/FilterDropdown.h:71-81`.
- **Order**: after S1 and S5.

**S7 — the close-matches hint**
- **Owner subsystem**: `Source/Core/src/Ui/` (grid).
- **Write set**: items 33-36.
- **Pre-resolved decisions**: one `bool` set where the fallback already runs, no per-row work; the hint has the lowest priority in `PickGridSearchLine`.
- **Inline inventory**: `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp:252` (`ApplyGridFilterProjection`); the debt entry's "Concrete next action".
- **Order**: after S3; after #2452 and after the sibling plan's slice that edits `SmatchetActiveProjectGridTable.cpp`, or before it by agreement, never in parallel.

## Verification

Per `AGENTS.md` § Verification automation: zero manual steps.

- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**:
  - S1 `QueryFacetClausesPure.test.cpp`: per dialect, parse → add → remove returns the original bytes; a replace at the second of two same-field spans leaves the first clause alone; an add on GitHub `labels` keeps the label clause that is there; `assignee = currentUser()` and the unspaced `assignee=currentUser()` are chippable; a top-level OR or NOT is not chippable in any dialect; a parenthesized group is one opaque clause in Jql and makes the query not chippable on GitHub and Linear; Linear `labels in ("frontend,backend")` and `priority in ("High", "Unknown")` are not chips and lock their fields; `ORDER BY` is kept; a GitHub `type:pr` token is kept; quoting per dialect, with a double quote refused on GitHub and Linear and a comma refused in a Linear list; `DialectSupports` rejects a GitHub multi-label and a GitHub `assignee !=`; GitHub `assignee != "bob"`, `status = "Blocked"` and a two-label `IN` list parse into the other clauses, not into chips; `status:closed`, `is:closed`, `label:bug` and `assignee:@me` are chips with canonical ids, while `type:pr` and `is:pr` stay opaque; every clause `DialectSupports` and `ValueSupported` allow has an empty `IgnoredClauseNote`; a wrapped non-chippable query, with its `ORDER BY` tail outside the parentheses, parses as chippable in Jql with the group as one other clause and the added clause as a chip, and a second add does not wrap again; a group is not chippable on GitHub or Linear; two clauses on one field are chips on Jira and not chippable on Linear, including `status` with `state` in both orders; `label = "x"` is a labels chip on GitHub and Linear, `State` and `STATUS` resolve without case, and a replace on an alias chip writes the canonical name; `FieldRepeats` is true for GitHub `labels` only; `IgnoredClauseNote` reports an OR on GitHub and an unknown field on Linear, and stays empty for a lone `ORDER BY` and for Jira.
  - S2 `TicketSyncService.test.cpp`: `ErrorTransient`, `Cancelled`, `ViewId` and `Query` reach the stats; a worker exception is not cancelled.
  - S3 `GridSearchBoxPure.test.cpp` and `GridSearchInputClassifier.test.cpp`: line priority; unchanged text is validated again when the backend key or the catalog revision changes; the watch (stale request id, another view's or another query's session, transient error, cancelled session, rejection, clean session); the Linear key and query cases.
  - S4 `AutocompleteListNav.test.cpp`: the pick decision for a `CommitOnPick` row.
  - S5 `GridSearchBoxPure.test.cpp` and `RecentSelections.test.cpp`: `SuggestModeFor` (empty text on each backend, a title word, a field prefix, a query, a non-Jira pane); query-scope limits and the `FromJson` re-cap; other scopes still 5 of 256.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**:
  - S3 `TolerantParse`: an unbalanced parenthesis shows the line and Enter leaves the view's query unchanged; `GridSearch`: the deterministic backend rejects a query and its text appears under the box, also when the pane was not the focused one at Enter; an OR typed on a GitHub pane shows the "will ignore" line before Enter.
  - S5 `GridSearch`: typing `sta` offers `status` and Enter still filters titles; Enter applies a query on a GitHub pane (engine off); an empty focused box lists recents on a Jira and on a GitHub pane, and Down + Enter applies one; Esc closes the list and keeps the text, a second Esc clears the box; a pick returns the caret to the box of the pane it was made in; no user search is sent offline; recents survive a store reload (`BeginSharedTestScope` / `EndSharedTestScope`).
  - S6 `GridFacetChips`: adding a status chip rewrites the view's query and raises the strip; removing it restores the query; with two panes on different trackers, the unfocused pane's chips show its own conditions and its chip edit lands in its own view; a chip edit latched before a Discard is dropped with its toast, and so is one latched before a switch to another view with the same query; a second chip edit made while the first is still unsaved is applied; a pane whose backend changes under the same query redraws its chips for the new dialect; a + Filter condition added to an OR query on Jira is a chip that can be removed; + Filter → Status on a GitHub query holding `is:closed` opens that chip; + Filter draws a locked field disabled with its reason; a pick on the second of two status chips changes the second clause; a second GitHub label from + Filter leaves the first label chip in place; a Plane pane's + Filter is disabled; the GitHub label picker is single-select; `grid.search.add_filter` opens the menu.
  - S7 `GridSearch`: the close-matches hint appears when only the fallback matched.
- **Bash-driver scenario / screenshot / sanitizer**: the existing sanitizer lanes cover the new pure TUs; no new golden image (the chip row has no bucket-C scenario; bucket E asserts it by item).
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target) for every slice.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite green for this PR and for every slice that edits a doc. A red doc-validation job blocks merge even though non-required.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run against the Tracker glossary and the two leaf rule files before this plan is final; the outcome is recorded in this PR's description and in § Open questions.
- **Manual residue**: none planned. A slice that ends with a manual step names its automation follow-up and files a `docs/self-improvement/categories/tooling/` entry.

## Open questions

- **Q1 (user):** a Plane pane gets no chips, because a Plane view query cannot filter by field. Is a disabled + Filter with that reason enough for now, or should a follow-up plan add a local filter over the loaded rows for Plane?
- **Q2 (user):** GitHub and Linear panes get chips but no typed suggestions. Suggestions there need the Jira engine limited to the fields each translator supports. Wanted as a follow-up?
- **Q3 (user):** should changing a chip also add the resulting query to the recent list? The plan says no, so the list holds only what was typed.
- **Q4 (probe, S5):** is a dedicated `grid-search-typing` perf scenario worth adding, or do the two permanent markers under `side-by-side-2-grid` suffice?

**Resolved by the `grill-with-docs` pass (2026-11-20), against the code:**

- *Glossary.* No `CONTEXT.md` uses "facet" or "chip", so the two new terms are free; the Tracker glossary's "Plane filter mini-language" entry agrees with the Plane column above. The glossary lines are written in S1, with the code they name.
- *Whose stats?* `GetLastSyncSessionStats` returns the focused pane's last finished session, and each pane counts its own request ids. The watch therefore reads the pane's own stats through a new per-pane accessor.
- *Could an older session be read as the answer?* Yes, with a request-id check alone. The stats now carry the view id and the query, and the watch matches on both.
- *Is every non-transient error a rejection?* No. A cancelled session records a fixed error text, so it gets its own `Cancelled` flag and shows nothing. A sign-in failure or a worker exception is also non-transient; the line's wording is "The tracker did not run this query: …" followed by the tracker's own text, which stays true for those.
- *Linear validation.* The validator's built-in field names do not include `team`, so a Linear pane is checked for structure only. A clause Linear ignores is reported after the sync.
- *GitHub `type:pr`.* A `word:value` token is kept as an opaque clause, so a pull-request view can still take chips.
- *Does any fetch end outside the streaming session?* No: `ApplyIssueFetchPack` has no caller under `Source/Core/src`.
- *Storage.* Recents are a JSON array in the config file, not a table; no migration.
- *ADR?* None. No storage shape or interface changes, and every choice here can be reversed in one slice.

**Resolved by the pre-push review (2026-11-20, a fresh-context `code-review` pass; 17 findings, all taken):**

- *Handing the shared autocomplete state to another pane* must not destroy a running future: field-by-field reset, shared with the Views editor.
- *Enter with the engine off, and recents on every tracker*: three modes, with the commit handling always running; no build memo.
- *Whose stats, users and view?* The pane's own, through `GetPane…` accessors; two are new. The watch no longer depends on focus.
- *A stale chip edit*: carries its source query and is dropped when the view's query has changed.
- *Quoting*: per dialect; unsupported values are refused, not escaped.
- *The "will ignore" warning*: from the pure translators on the typed text, not from the sync session's warning, which also carries page-cap notes and always mentions `ORDER BY`.
- *Keys and layout*: Tab keeps today's rule; Esc closes the list first; the focus-return flag belongs to the owning pane; the line moves under the open list.
- *Write sets*: the teardown drain is in `SmatchetUI_Layout.cpp`; the Ui leaf's gesture list is updated in S6; `Cancelled`, `ViewId` and `Query` are placed where they survive.

**Resolved by the CodeRabbit review (2026-11-20; five findings, all taken):**

- *Add or change?* Two functions. `AddFacetClause` never replaces; `ReplaceFacetClause` rewrites the clause at the chip's span, not the first clause on the field. `FieldRepeats` says where + Filter adds a second clause on a field (GitHub labels) and where it opens the chip that is there.
- *`ORDER BY` and the wrap*: only the filter is wrapped; the tail stays outside, unchanged.
- *`currentUser()`*: its parentheses do not make a query non-chippable. The default view query is `assignee=currentUser()`.
- *A deferred chip edit and two views with one query*: the edit records the view's id beside its query, and the replay checks both.

**Resolved by the second CodeRabbit round (2026-11-20; three findings, all taken):**

- *A condition added to a custom query must stay editable*: in the Jql dialect a parenthesized group is one opaque clause, so the wrapped query is chippable and the added condition is a chip.
- *Two Linear clauses on one field*: the second replaces the first in the translator, so such a query is not chippable on Linear, and + Filter never writes one. Fields are compared by canonical id (`CanonicalFacetField`), so the translator's aliases (`state`, `label`, `creator`, `author`) and letter case cannot hide a repeat.
- *The replay guard and the snapshot*: `GetPaneResolvedView` is written only at a sync kick and keeps the saved query through an unsaved apply. The guard moved into `applyQueryToPaneView`, where it compares the live view; a dropped edit says so.

**Resolved by the third CodeRabbit round (2026-11-20; two findings, both taken):**

- *A facet-field clause the dialect does not support* (GitHub `assignee !=`): not a chip. It stays with the other clauses, read-only, and the tooltip carries the tracker's "will ignore" text.
- *The facet memo and a backend change*: the memo is keyed on the view id, the query and the dialect.

**Resolved by the fourth CodeRabbit round (2026-11-21; three findings, all taken, as one rule):** a facet-field clause is an editable chip only when the tracker applies it as written.

- *A value the translator drops* (GitHub `status = "Blocked"`): the parse asks the translator, through `IgnoredClauseNote` on the clause alone, instead of a mirrored table. That also covers the unsupported operators of the third round.
- *GitHub shorthand*: `field:value` and the native `is:open` / `is:closed` are read as clauses on their facet fields, so + Filter edits them and cannot add a contradicting clause.
- *The validation memo*: keyed on the text, the backend key and the catalog revision.

**Resolved by the fifth CodeRabbit round (2026-11-21; three findings, all taken):**

- *A value the translator reads differently without a warning* (a comma inside a quoted Linear list value): a chip must also be a clause a picker could have written, so `ValueSupported` runs on the parsed values.
- *A partly applied clause* (Linear `priority in ("High", "Unknown")`): not a chip, and it locks its field, so + Filter cannot write a clause that would replace it.
- *The grouping test* now matches the contract: a group is opaque in Jql and not chippable in the subset dialects. The two remaining "only when the text changes" statements name the full memo key.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- **#64, one meaning for Enter in the Views editor**: a behaviour change to the dashboard; follow-up plan.
- **#65, switching views by keyboard**, and **#70, Clear also discarding the applied query**: separate small items; no action here.
- **A Plane filter**, server-side or local (Q1), and **typed suggestions on GitHub and Linear** (Q2): follow-up plans once the questions are answered.
- **Saved views listed inside the search box**: the view picker beside the box already lists them.
- **Chips for custom, date and number fields; OR and grouping in chips; typo tolerance for clause values**: non-goals of this plan.
- **`userInfoAddToQuery` compares the pane's backend key with lowercase `"plane"`** (`Source/Core/src/Ui/SmatchetUI.cpp:1361`) while the normalized key is `"Plane"`, so a Plane pane gets the JQL key form. Found while planning; a product bug for a GitHub Issue, not designed here.
- **`TranslateJqlToLinearFilter` lets a second clause on one field replace the first without a warning** (`Source/Core/src/Tracker/LinearQueryFromJql.cpp:171-177`, the `state` keys; the same shape for labels and priority). A typed `status = "Open" AND status = "Closed"` so filters by the second only, and the "will ignore" warning does not mention it. Found in review; a product bug for a GitHub Issue. This plan only keeps chips away from such a query.

## Implementation log
*(populated post-ship per `AGENTS.md` § Plan revision after implementation — bullet per shipped commit: `<sha> · <one-line summary>`)*

- S1 · the clause editor (`query_facets`, `Tracker/QueryFacetClausesPure`) and the parse messages `QueryRejectedByTracker` / `QueryClausesDropped` with their French rows.
- df2d52709 (S4, #2545) · the query autocomplete shell takes a second host: row source (preset, engine, none), `CommitOnPick`, popup options and rectangle, the two reset helpers, the `TextBuf` callback pass-through, and the offline pause of the Views editor's user search.
- 32fd602ca (S2, #2599) · each sync session records whether its error was transient, whether it was cancelled, and the view and query it fetched; `AppController::GetPaneLastSyncSessionStats` and `GetPaneAvailableUsers` read them per pane.
- 5b19cc6de (S3, #2618) · the line under the search box: the query's problem before Enter (blocking, unknown field, the part a GitHub or Linear pane will ignore) and the tracker's refusal of the last applied query, read from the pane's own sync stats; the Enter refusal toast is gone; `GridSearchBackend::Linear`.
- 60f33d00e (S5, #2629) · suggestions and recent queries in the grid search box: the box hosts the autocomplete shell through `TextBuf`, one session-level `gridSearchAcp` owned by the box with the caret, `SuggestModeFor` (recents, Jira query, off), the Esc rule, a "Recent queries" header, the recents store's query scope (10 of up to 511 bytes), and the Views editor listing the same recents while empty.
- S6 · the facet chip row: one chip per condition of the pane's own view query, a value picker per chip, a remove cross (and Delete), "+ Filter" with its field menu, the read-only "more conditions" / "Custom query" chip, the `GridFacetApply` latch replayed by `applyGridFacetEdit` through `applyQueryToPaneView`'s new expected-source guard (`ApplyQueryResult::SourceChanged`), and `grid.search.add_filter`.
- S7 · the close-matches hint: `ApplyGridFilterProjection` sets `GridPane::gridFilterCloseMatches` when only the letters-in-order fallback kept rows, and the box shows "No title has every word as typed: showing close matches" through `PickGridSearchLine` (lowest priority) under the box and in the funnel glyph's tooltip; the one-matcher debt entry's close-matches item is struck.

## Deviations from plan
*(populated post-ship — what changed, removed, or deferred relative to the original plan, with one-line rationale per item)*

S1:

- The Jira component facet id is `component`, the JQL clause name, not `components` as in the § Per backend table.
- The Linear facet list includes `reporter`. The table omits it, but § Interface contracts maps `creator` to `reporter`, which only works if it is a facet.
- `AddFacetClause` also returns the query unchanged for a clause or value the dialect cannot write, for an unbalanced quote or parenthesis (a wrap would not be well formed), and for a non-chippable query in a subset dialect.
- `DialectSupports` allows `=` only on GitHub, and on Linear `IN` for `status`, `labels` and `priority` with `=` elsewhere. So `!=` is never a chip in a subset dialect, also where the translator applies it.
- `ValueSupported` also refuses an empty value in the subset dialects.
- `DialectSupports` and `ValueSupported` do not know a field's own names (GitHub `status` takes Open and Closed, Linear `priority` its five), so they alone do not decide what is applied whole. `AddFacetClause` and `ReplaceFacetClause` also ask the translator about the clause they are about to write and leave the query unchanged when it would drop it. A picker (S6) offers only values these write.
- Not every Jql facet clause is a chip: one with a bare `EMPTY` or `NULL`, or with a backslash escape other than `\"`, `\'` and `\\`, is kept as an "other" clause, because writing it again would change its meaning. It locks no field.
- Jql has one field alias, `type` for `issuetype`; § Interface contracts says it has none.
- The parse is stricter than the round-trip rule states where a translator would read other text than was typed: a byte the GitHub translator skips (so a bare `owner/repo` anchor) makes the query not chippable, and Linear needs its exact ` AND ` and ` ORDER BY ` spacing. A `~` clause also makes a query not chippable.
- Jql allows a quoted field name, and `currentUser()` inside a list (`CurrentUser` is set beside the other `Values`).
- `DescribeParseMessage` drops the final stop of the tracker's text, so the sentence does not end in two.
- References re-checked against the tree before S1: the S1 inline inventory matches.

S4:

- Two reset functions instead of one. The Views editor's view load calls `TrackerQueryAcp_ResetForNewText` (the old field-by-field clear), so names learned from a user search survive a view switch as before; item 18 named `TrackerQueryAcp_ResetForNewOwner`, which is the full reset, for S5's owner change.
- A new `JqlEditorState::jqlIdResolveDiscard`: the owner reset drops an in-flight account-id lookup without clearing its latch, so no running future is touched.
- `TrackerQueryAcp_DrawPopup` and `TrackerQueryAcp_TickDebouncedUserSearch` take no `UiDrawSession` (§ Plumbing still shows `d` in the popup call); the tick clears the popup rectangle each frame and the draw records it. A host calls the tick, then the popup, and counts `jqlAcpUserSearchPaused` in its open condition.
- The offline cue reuses the `collab_list.offline` string ("The tracker is offline."), so the slice adds no localization row. A search that failed during the outage is re-armed and sent once the tracker is back.
- `ResolveAcpPick`, `ResolveUserSearchFireAt` and `ResolveUserSearchStep` are pure helpers in `SmatchetAutocompleteUi_detail`, so the pick and the offline hold are unit-tested.

S2:

- References re-checked against the tree: every S2 line had moved (`FinalizeStreamingSessionIfDone` at `TicketSyncService.cpp:675`, the call at `:746`, `RecordSessionStats` at `:784` with the substituted text at `:797-801`, `StartStreamingSync` at `:1209`, the reset at `:1255`, the overwrite at `:1413`; `AppController.h` `GetAvailableUsers` at `:955`, `GetLastSyncSessionStats` at `:962`, `GetPaneAvailableFields` at `:1829`). The code at each was as described.
- The empty-result branch is the pure `smatchet::sync::NoteSessionEndedWithoutResult` in `SyncSessionStats.h`, tested directly. Through the service it is not reached today: a cancel always also supersedes the session, and the next tick discards a superseded session without recording stats.
- `Query` is the config's `JqlQuery`, the text the Jira, GitHub and Linear clients send; callers copy the view's query into it before a sync, so it equals the view's query as applied.
- The accessors are defined in `AppController.cpp` beside `GetLastSyncSessionStats`; `GetPaneAvailableUsers` returns a static empty list for a pane with no context.
- `tests/support/FakeTrackerClient.h` gains `SetFetchIssuesThrows` for the worker-exception case; it joined the slice's plan-lock.

S3:

- References re-checked against the tree: the validate-and-refuse block is at `SmatchetGridSearchUi.cpp:102-116` and the rewrite at `:128-131`; in `SmatchetGridHeaderUi.cpp` the box starts at `:288`, the glyph and tooltip are at `:292-296` and the Esc clear at `:310`. The code at each was as described.
- Item 13 changes nothing: the Views dashboard's apply still reads `gridsearch.query_refused` (`SmatchetViewsDashboardUi.cpp:553`), so the key stays.
- The dialect choice and the "will ignore" note are the pure `GridSearchQueryProblem` in `GridSearchBoxPure.h`, and the re-validation key is `GridSearchValidationStale`; both are bucket-A tested. `ValidateGridSearchQuery` (`SmatchetGridSearchUi.cpp`, declared in `SmatchetGridUiSupport.h`, which joined the slice's plan-lock, as did the backlog entry below) only adds the pane's catalog, and the box and the Enter path both call it.
- The memo keeps no classified kind: the box already classifies its text every frame for the glyph, and only text that reads as a query is validated.
- The view a refusal belongs to is the watch's own `ViewId`, which outlives the answer; no separate field. A box emptied by Esc or Clear also drops the refusal, since that clear is not an `InputText` edit.
- The watch is polled while the pane's header draws, focused or not; a pane in a hidden dock tab reads its answer when it is shown again.
- The bucket-E "OR on a GitHub pane" case is bucket A (`GridSearchQueryProblem` on GitHub, Linear, Plane and Jira): the UI harness has only the Jira fixture backend, and a pane's backend follows the app's tracker type. Backlog: `2026-12-05-bucket-e-has-no-github-or-linear-grid-pane`, applied 2026-12-22: the GitHub cases of the search box and the status chip now run in bucket E.
- The `TolerantParse` case is registered from `tests/ui/grid_search_apply.test.cpp`, beside the live-grid helpers it needs; `tests/ui/tolerant_parse_inline_error.test.cpp` is unchanged.
- A cancelled session does not resolve the watch, where the § Interface contracts comment has it resolve to nothing: an Enter on the same query while its session is in flight cancels that session and parks a new one, and the parked one carries the tracker's answer.
- When a search commit replays on the first frame of a focus switch, `applyQueryToPaneView` still kicks the sync on the focused context (older than this slice), so that session is not the target pane's and its watch stays armed, costing one stats copy every 250 ms, until the next edit, apply or view switch.
- `GetPaneAvailableFields` falls back to the focused catalog until the pane's own has loaded, and the validation memo is keyed on the pane's catalog revision, so the box may keep an unknown-field warning from that fallback until its own catalog loads. The warning never blocks.
- "Not the focused pane at Enter": an Enter on the first frame of a focus switch cannot be timed from the test engine. The case applies the query in the primary pane, moves focus to a second pane, and checks that the refusal is read and drawn for the primary pane while it is not focused, and never for the second.


S5:

- References re-checked against the tree: the box is `DrawGridSearchBox` at `SmatchetGridHeaderUi.cpp:356-413` (after S3), the replay at `SmatchetGridPaneWindows.cpp:261`, `JqlEditorState` at `SmatchetUiSession.h:305` with its futures at `:355` and `:370`, `PaneDeferredActionKind` at `:1073`, and the caps at `RecentSelections.h:22-26`.
- Esc while the list shows takes the key from the box for that frame (`ImGui::SetKeyOwner(…, ImGuiInputFlags_LockThisFrame)`) instead of skipping the clear and re-arming `gridSearchFocusFramesLeft`: ImGui reverts an active field's text on Esc and drops the caret, so the re-arm would have lost the edit and selected the whole text. The lock also hides the press from the shell's own Esc check, so the box marks the list dismissed itself.
- The popup gains an optional `header` (`TrackerQueryAcpPopupOptions::header`), which draws "Recent queries" above the recents rows. `SmatchetAutocompleteUi.{h,cpp}` joined the slice's plan-lock for it.
- The box attaches the shell's callback only once it owns `gridSearchAcp`: ownership is taken when the box is active at the start of a frame or is activated, so the first frame of a new caret has no list. Until then a bare Enter comes from `TextResult::enterCommitted`.
- `SuggestModeFor` reads field names from the pane's catalog (name or id, any case), the same source the Jira engine offers fields from; a word operator after a field (`in`, `is`, `is not`, `not in`, `was`, `was not`, `was in`) counts as "a field and an operator".
- When this frame's keystroke moves the text into another mode, the rows built for the old mode are not drawn (one frame later the new mode's rows are).
- The Views editor lists recents only while its query is empty and the list is not empty, so an empty editor with no recent query still shows the engine's field list. Its recents are those of the focused pane's tracker (`FocusedCacheBackendKey`) and are read when the editor gains the caret (`UiDrawSession::viewJqlRecentsBuild`).
- The shortcuts guide documents the list keys in § the grid search shortcut, beside the Esc rule it replaces.
- Bucket E covers the Jira cases only. "Enter applies a query on a GitHub pane" and "an empty box lists recents on a GitHub pane" need a GitHub pane, which the UI harness cannot make (the backlog entry `2026-12-05-bucket-e-has-no-github-or-linear-grid-pane`, from S3, applied 2026-12-22: both cases now run in bucket E); bucket A covers `SuggestModeFor` on every backend. The pick-returns-the-caret case uses one pane: the owner check (`gridSearchAcpPaneId`) is what decides which box takes it. "No user search is sent offline" is S4's pure `ResolveUserSearchStep`, which this slice calls unchanged. Recents across a store reload are bucket A (`FromJson` re-applies the query caps).
- Only the box that owns `gridSearchAcp` and held the caret at the start of the frame reads the catalog and picks a mode; every other pane's box does neither. `SuggestModeFor` compares field names without allocating.
- The user search behind the Jira rows goes through `AppController::SearchUsersByQueryTyped`, which asks the focused pane's tracker. The box with the caret is in the focused pane (the search waits 0.22 s after a keystroke), so it is the owner's tracker in practice; a pane-scoped search is not built. Backlog: `docs/self-improvement/categories/debt/2026-12-05-query-autocomplete-user-search-uses-focused-tracker.md`.
- A query is recorded as recent when `applyQueryToPaneView` returns `Ok`, before the tracker answers, so a query the tracker then refuses stays in the list (its refusal shows under the box when it is applied again). The recents store has no remove.
- CodeRabbit review: the operator check also reads a value being typed after the operator (`status in (Do`) and a field name of up to three words, quoted or not (`"Fix Version" in (`). A recent query keeps at most 511 bytes, what the 512-byte boxes hold with their terminator. The Views editor drops its recents list whenever its field lacks the caret, so an activation frame never shows another tracker's. The box's placeholder stays a literal: `SmatchetInput` translates a hint from its English source text.
- The fixture backend's field catalog is empty, so the field-prefix cases seed one `status` field through `FakeTrackerClient::SetFieldCatalogResult` and put the empty catalog back.

S7:

- Reference re-check: `ApplyGridFilterProjection` is at `SmatchetActiveProjectGridTable.cpp:253` (plan: `:252`). #2452 has merged, and no plan-lock holds the table file (the only live lock covers `.github/actions/cr-finding-gate/`), so the sibling-plan order is met.
- S7 ships before S6, by agreement with the coordinating session: S7 does not touch the facet chips, and the two slices share only `SmatchetGridHeaderUi.cpp`, edited in turn. The plan stays in `active/` until the last slice (S6) archives it.
- The flag lives on `GridPane.h` (`gridFilterCloseMatches`), as the one-matcher debt entry named; items 33-36 did not list the header. It is set only when the fallback kept a row, so a fallback that finds nothing shows no hint.
- The funnel glyph's tooltip repeats the hint, as it repeats the other messages.
- Review: the welcome, loading and error states, which skip the projection and clear its rows, clear the flag with them. The box reads the flag only while its text is non-empty and filters rows, because the projection runs after the header and is debounced while a sync streams; the hint never outlives a cleared box or a query typed over it (a ticket key still filters rows, so its hint follows the next rebuild).

S6:

- References re-checked against the tree: `applyQueryToPaneView` is at `SmatchetGridSearchUi.cpp:187-219` (plan: `:160-192`), `headerViewIsPanesOwn` at `SmatchetGridHeaderUi.cpp:641` (plan: `:347-357`), the Ui leaf's gesture list at `AGENTS.md:68` and the fallback-resolved-object rule at `:80` (plan: `:66`, `:78`), `grid.search.focus` at `BuiltinCommands_Ui.cpp:147`, and `DrawBody` / `TickBoxes` at `FilterDropdown.h:80-91` (plan: `:71-81`). The code at each was as described.
- The chip row is its own TU, `SmatchetGridFacetChipsUi.cpp`, not part of `SmatchetGridHeaderUi.cpp`: the header TU was already 1,063 lines after S7 (#2636; § Extraction sizing expected 776 plus about 250 over all slices), and the row's 530 lines would have taken it past the 1,200-line advisory ceiling. The header calls `DrawGridFacetChips`, declared in `SmatchetGridUiSupport.h`, with an adapter for the small `GridFacetPaneSource` interface declared beside it (the pane's resolved view, roster, catalog, cache backend key and the offline state), so the new TU does not include `AppController.h` (the fan-in ratchet). The row's decisions are the pure, header-only `Ui/GridFacetChipsPure.h` (dialect per backend, why + Filter is disabled, what a field pick in + Filter opens, the clause a pick writes, which values a picker lists), tested in `tests/Core/GridFacetChipsPure.test.cpp`. These files, `tests/CMakeLists.txt` and `tests/ui/ui_tests_registry.cpp` joined the slice's plan-lock.
- The facet memo is keyed on the pane's backend key, which decides the dialect, instead of a stored dialect, and also on the roster's size, so a Jira assignee chip shows the person's name once the roster loads. It also keeps each chip's label and the read-only chip's tooltip, so a steady frame formats nothing.
- The replay is a new `SmatchetUI::applyGridFacetEdit` (`SmatchetGridSearchUi.cpp`): the view-id check, then `applyQueryToPaneView` with the expected source; on `Ok` it arms the tracker-answer watch, as a typed query does (`ArmGridSearchRejectWatch`, shared with `applyGridSearchEnter`). Like the search commit, the replay accepts this frame's window focus (`paneWindowFocusedThisFrame`), but it waits up to eight frames for the focus switch to be adopted first: a one-click edit (a chip's cross) on an unfocused pane of another backend would otherwise look for that pane's view in the still-focused backend's view store and be refused. The expected-source check runs after `applyQueryToPaneView` activates the pane's view, so a refused edit may leave that view active; it is the view the pane already shows.
- Picker values: people from the pane's roster, after a "Me" row that writes `currentUser()`; every other field from its fixed names (GitHub status Open and Closed, Linear priority's five), then the pane's catalog, then the values of the loaded rows (the plan named the rows for labels only; the Jira fixture's catalog has no status list). A value the tracker would not apply as written is left out (`PickerValueWritable`, which asks `AddFacetClause`); one `ValueSupported` refuses is drawn disabled with the reason; a value the chip already holds is always listed, ticked.
- A tick-box picker applies when it closes by any route, Esc included, because the shared dropdown body closes its popup on Esc. Unticking every value of a chip removes it.
- "+ Filter" is a small, enabled button on an empty query; it is disabled only on a Plane pane, without the pane's own view, and for a GitHub or Linear query the chips cannot read. A `grid.search.add_filter` request that cannot open the menu expires after three frames.
- The read-only chip reads "1 more condition" or "N more conditions" (chippable query) and "Custom query" (not chippable); a chippable GitHub or Linear query whose only problem is a part the tracker ignores shows "Partly ignored".
- Menu rows, chips and buttons carry ids that do not depend on the language (`###status`, `###facet_add`, `###facet_chip`, `###facet_remove`), so a translated label keeps its ImGui id and the bucket-E refs.
- Review items left as they are: the chip memo is not keyed on the UI language (a language switch relabels the chips at the next query, backend or roster change); a `grid.search.add_filter` request while the pane is hidden expires unseen after three frames; the command reports `requested` without knowing whether the menu can open (the same contract as `grid.search.focus`).
- `docs/guides/cli.md` is unchanged: it lists no `grid.*` command. `docs/guides/keyboard-shortcuts.md` gains § Filter chips.
- Bucket E covers the Jira pane only. The GitHub, Linear and Plane cases (`is:closed` opening the status chip, a locked field, the single-select label picker, a disabled + Filter on Plane, the dialect following the pane's backend) are bucket A in `GridFacetChipsPure.test.cpp`, for the reason in the S3 backlog entry `2026-12-05-bucket-e-has-no-github-or-linear-grid-pane`, applied 2026-12-22: the GitHub cases of the search box and the status chip now run in bucket E; the same entry covers "two panes on different trackers". The Discard and other-view cases latch the edit directly with a stale query or another view id: a Discard cannot be timed between a chip's latch and its replay in the same frame.

## Verification (actual)
*(populated post-ship — what was actually tested + result, passed / failed / not-run)*

S1:

- Bucket A: `QueryFacetClausesPure.test.cpp` and `TrackerFieldValueParseExplain.test.cpp`, 51 cases, passed (`ninja-test-msvc`).
- Full `ctest` on `ninja-test-msvc`: 7 of 7 passed. Dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`, `ninja-iter-msvc`): passed.
- Bucket E and the perf gate: not run; S1 draws nothing and adds no call from the UI.

S4:

- Bucket A: `AutocompleteListNav.test.cpp`, 18 cases (the pick and the user-search step), passed. Full `ctest` on `ninja-test-msvc`: 7 of 7. Dual-target build: passed.
- Bucket E on `ninja-ui-test-msvc`: `GridSearch` 6/6, `ViewsEditorHeader` 4/4, `ViewsFieldSelection` 2/2 (one `GridSearch` driver run failed to read its JSON while the child log showed 6/6; the rerun passed).
- Not covered by a UI test yet: the preset rows, engine-off mode, hover-off picking and the offline footer have no caller in S4; S5's bucket-E cases cover them.
- CI on #2545: one Coverage run failed on a `MainThreadDispatcherDrain` timing flake outside the slice (fixed in #2551); the rerun passed.

S2:

- Bucket A: `TicketSyncService.test.cpp`, 165 cases with the three new ones (view and query, transient and refused errors, a worker exception that is not cancelled, the pure empty-result helper), passed. Full `ctest` on `ninja-test-msvc`: 7 of 7. Dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`): passed.
- Bucket E and the perf gate: not run; S2 adds no draw code and no per-frame work (two map lookups, called by S3 at most every 250 ms).

S3:

- Bucket A: `GridSearchBoxPure.test.cpp` (line priority, each backend's query problem with the GitHub and Linear "will ignore" note, the re-validation key, the watch: refusal, clean, transient, a cancelled session that keeps it waiting, stale request id, another view, another query, no session, not armed) and `GridSearchInputClassifier.test.cpp` (the Linear key and query cases), 29 cases, passed. Full `ctest` on `ninja-test-msvc`: 7 of 7. Dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`): passed.
- Bucket E on `ninja-ui-test-msvc`: `GridSearch` 9/9 (the new tracker-refusal case and the two-pane unfocused case), `TolerantParse` 7/7 (the new unbalanced-query case), `ViewsEditorHeader` 4/4, `ViewsFieldSelection` 2/2, `GridPanes` 4/4.
- Doc validation (`scripts/dev/test-docs.sh`): 20/20.
- Perf gate: not run locally. `perf-run.sh priority-grid-scroll` hung on this machine twice (its `scenario.run --spawn` child never finished; an older build's child hung the same way), and `side-by-side-2-grid` has no `.dev` baseline. The PR's blocking Perf PR-fast check runs both scenarios.

S5:

- Bucket A: `GridSearchBoxPure.test.cpp` (`SuggestModeFor`: an empty box on every backend, a query, a field prefix by name or id, a field and a word operator before the caret, title words, no catalog, every non-Jira backend) and `RecentSelections.test.cpp` (a query scope keeps 10 of up to 512 bytes, a picker scope still 5 of 256, `FromJson` re-applies the query caps), with the classifier and list-nav files: 66 cases, passed. Full `ctest` on `ninja-test-msvc`: 7 of 7. Dual-target build: passed.
- Bucket E on `ninja-ui-test-msvc`: `GridSearch` 12/12 (three new: a field prefix offers the field and a bare Enter still filters titles, Down + Enter takes the row and keeps the caret; Esc closes the list and keeps the text, a second Esc clears the box; an applied query is listed by the empty box and Down + Enter applies it again), `TolerantParse` 7/7, `ViewsEditorHeader` 4/4, `ViewsFieldSelection` 2/2, `GridPanes` 4/4.
- Doc validation (`scripts/dev/test-docs.sh`): 20/20.
- Perf gate: not run locally (the `perf-run.sh` spawn hang noted under S3); Perf PR-fast covers it in CI. The box's steady frame adds one `SuggestModeFor` call and, only for the box with the caret, the shell's per-frame build, which is what the Views editor pays.

S7:

- Bucket A: the grid-search, title-filter and matcher files (`GridSearchBoxPure`, `GridSearchInputClassifier`, `TicketGridFilterPure` with the matcher cases), 71 cases, passed; `PickGridSearchLine`'s close-matches priority was already covered in S3. Dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`): passed.
- Bucket E on `ninja-ui-test-msvc`: `GridSearch` 13/13, with the new case: a word both titles hold shows no hint; letters in order (`scnd dtrm`) show SMAT-2, set the flag and draw the hint; a word that matches neither way shows no rows and no hint; clearing the box removes the hint. `TolerantParse` 7/7, `GridPanes` 4/4.
- Perf gate: not run locally (the `perf-run.sh` spawn hang noted under S3); Perf PR-fast covers it in CI. The projection sets one `bool` where the fallback already runs; the box reads it once a frame.

S6:

- Bucket A: `GridFacetChipsPure.test.cpp`, 11 cases (the dialect per backend, why + Filter is disabled, what a field pick opens on each tracker, GitHub `is:closed` opening the status chip, a locked field, the clause a pick writes, a pick on a chip, the picker's values and the Linear user value, the chip label), with the facet and grid-search files: 50 cases, passed. Full `ctest` on `ninja-test-msvc`: 7 of 7. Dual-target build (`ninja-iter-msvc`): passed.
- Bucket E on `ninja-ui-test-msvc`: `GridFacetChips` 5/5 (+ Filter → Status → Open rewrites the query and raises the strip, the cross restores it; a stale or other-view edit is dropped and a second unsaved edit is applied; + Filter on an OR query wraps it and the added chip removes; a pick on the second of two status chips changes that clause only; `grid.search.add_filter` opens the menu), `GridSearch` 13/13, `TolerantParse` 7/7, `GridPanes` 4/4, `ViewsEditorHeader` 4/4.
- Perf gate: not run locally. `perf-run.sh priority-grid-scroll` and `side-by-side-2-grid` both failed with `scenario.run --spawn` answered "MCP server returned HTTP 401" while two other Smatchet instances were running on this machine (and `side-by-side-2-grid` has no `.dev` baseline); Perf PR-fast runs both in CI. The row's steady frame compares the view id, query, backend key and roster size with the memo and draws the cached labels; it parses and formats only when one of them changes.
- Doc validation and the lint gates (`test-lint-rules.sh --diff origin/develop`): passed, with three advisory warnings (the `tu-line-ceiling` on a touched grandfathered TU, `RegisterUiInteractionCommands` at 115 lines on the soft tier, `SmatchetUI.h` comment ratio unchanged at 54%).
