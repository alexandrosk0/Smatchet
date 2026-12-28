# 04 · Open GitHub, Linear and Plane links in a new view — Design

Implements `1-specification.md`. Builds on the Jira link gesture ([closed/02](../../closed/02-jira-link-drop-paste-view.md)).

**Goal:** a pasted or dropped link to an issue in the tracker's own place opens in one saved view that holds exactly the named issues, with no change to any Jira result.

## Shape

1. **A view query can be a list of keys.** Linear, GitHub and Plane clients serve such a view with their existing read by key, never with a search or list that is filtered afterwards. The sync service skips the parent and sub-issue walk for such a view.
2. **A new pure unit, `tracker_links`, reads and matches links.** `jira_links` keeps its interface and results. Its host grammar and the reading of one URL token move to a shared unit.
3. **The gesture plans once over all trackers, then takes one path.** Either today's Jira stages run unchanged, or a short new path (Commit, AwaitPane) does.

| Component | Change |
|---|---|
| `Tracker/` pure units | New: `HttpsAuthorityPure`, `TrackerWebAddressPure`, `TrackerLinkGesturePure`, `NamedIssueView.h`. `JiraLinkGesturePure.cpp` loses the moved helpers |
| `Tracker/` GitHub, Linear and Plane clients, two translators | Behaviour, no new virtual |
| `ITrackerIssueReader.h` | One field on `TrackerIssueFetchSummary` |
| `Sync/TicketSyncService.cpp` | One condition |
| `Ui/` gesture, link view, pane windows | Generalised by backend key, one new companion file |
| `SmatchetLocalization.cpp`, keyboard guide, glossary | Texts |

## C1. How a view names several issues

### Options

| Option | Verdict |
|---|---|
| **A. `key in (…)` served by the read by key** | **Chosen.** Exact, any state, pull requests included; the reads exist and are tested |
| B. Search or list, then filter | GitHub search stops at 1,000 results and Plane walks one project (`PlaneIssueSearch.cpp:605`). An issue past the cap would look missing |
| C. One clause per key joined with OR | Both translators refuse OR (`GitHubQueryFromJql.cpp`, `LinearQueryFromJql.cpp:380`) |
| D. A new field in the saved view | Breaks the views-file format, and every consumer of `Jql` would need a second path |

### Query text

| Tracker | Text |
|---|---|
| GitHub | `key in ("acme/app#12","acme/app#7")` |
| Linear | `key in ("ENG-7","ENG-12") AND workspace = "acme"` |
| Plane | `{"key":["WEB-7","WEB-12"],"place":"app.plane.so/acme","project_id":"WEB"}` |

- Keys are de-duplicated and sorted by project, then number. The same set gives the same text, which is what `Views::AddOrFindInBucket` compares (`Views.cpp:89`). `project_id` is the first key's project.
- A single link also uses the list form. Today's GitHub `key = "…"` still runs the search and filters it (`GitHubIssueSearch.cpp`, `applyKeyFilter`), so it can miss an issue in a large repository.
- `key = …`, and Plane's string `key`, keep today's behaviour.
- **Today** a list is dropped with a warning on GitHub and Linear and ignored on Plane, so the view shows the whole repository, team or project. An older Smatchet that opens the new view does the same. Accepted.

### The path, hop by hop

| Hop | Today | Change |
|---|---|---|
| Translator | `JqlToGitHubResult::KeyFilter` (one key); `JqlToLinearResult::Filter`; `ExtractKeyFromPlaneQuery` returns a string | New `KeyList` on both results; Linear also `Workspace`. New `ExtractKeyListFromPlaneQuery` and `ExtractPlaceFromPlaneQuery` |
| Other clauses beside a list | none | Dropped with a warning, as unknown terms are today |
| `FetchIssues`, `FetchIssuesStreamed` | search or list | Branch on `KeyList` to a private `ReadNamedIssues` |
| Search and list functions | build a filter from the query | Return an error if a key list reaches them, so a missed branch can never read a whole repository or team |
| `FetchIssuesChangedSince` | `updated >= …` | Reads the named issues and returns all of them. The contract allows a heavier answer (`ITrackerIssueReader.h`, the default's comment) |
| `FetchIssueKeysForView` | keys-only walk | Returns the query's own keys, **with no request** |
| `FetchMissingParentsIntoQueue`, `FetchChildrenIntoQueue` | always run after a full fetch (`TicketSyncService.cpp`, `RunFullFetch`) | Skipped when `summary.NamesItsIssues` |
| `BuildQueryBrowseUrl` | GitHub: search page | One key: its page. Several: empty, so the button is off (`SmatchetViewsDashboardUi.cpp:379`). Linear and Plane have none today |
| Editor validation | `IgnoredClauseNote` runs the translator | Falls silent once the translator reads the list. `ValidateQuery` is structural and already accepts all three texts |
| Project pill, `ExtractProjectFromQuery` | reads `project_id`, a leading `owner/repo`, or the team | Plane keeps working. GitHub and Linear answer empty, and callers fall back to the settings |
| Commands and MCP | pass the query through | None |

Why `FetchIssueKeysForView` needs no request: membership of this view is its text. An issue can be deleted, but it cannot leave the view. The monitor compares that list with the pane's rows (`ChangeMonitorRosterProbe.h`, `ComputeMembershipRemovals`), so a named issue is never reported as having left. A deleted issue goes at the next full read, not at the next poll.

GitHub's row ids carry GitHub's own spelling of the repository, and the comparison is exact. The client therefore remembers the spelling seen in its last named read and answers `FetchIssueKeysForView` in it. Before the first read it returns an error, which only skips the cycle.

### Complete, missing, unanswered

`ReadNamedIssues` returns rows plus the keys that got **no answer**.

| Result | `FullSyncCompleted` | Effect |
|---|---|---|
| Every key answered, some "no such issue" | true | The pane converges on the rows returned |
| Some keys unanswered | false, plus a warning | Nothing is pruned and cached rows stay |
| The read failed | false, `FetchError` with its kind | As any failed sync |

- "No such issue" is GitHub 404 or 410, Linear returning no row, and Plane's `FetchIssuesForKeysCancellable` returning Ok without the key.
- Unanswered is a GitHub 301, 307 or 308, or a Plane project that answers 403. Today the latter is only logged (`PlaneIssueSearch.cpp`, `FetchIssuesForKeysCancellable`).
- When a sync completes, cached rows of that site which no pane holds become stale. That is today's rule for every view, Jira link views included. The empty-answer guard (`SeedStaleDeletionForSession`) also applies.

### Limit

**20 issues per view.** Two reasons:

- Plane looks up at most 20 keys one by one (`FetchRowsNotMet`, `kMaxRequests = 20`). Above that, a server that ignores the list filter answers "too large to look through".
- Every GitHub pull request in the list costs one request per read, because the joint read returns issues only (`GitHubIssueHierarchy.cpp`, `FetchIssuesTogether`). The monitor polls every 120 s by default.

One constant, `tracker::kMaxNamedKeys`, serves the gesture and the clients. A longer hand-typed list is read up to 20 keys, with a warning. The 511-byte cap of the Jira query is not copied: the Views editor now holds a growing string (`viewJqlEditor.buf`).

## C2. Pull requests, closed and moved issues (GitHub)

- **Pull requests** work through the existing single read, with their merged or closed status. The columns that only the search fills (`pr.*`) stay empty in this view.
- **Closed issues** need nothing: a read by key has no state filter.
- **Moved issues or a renamed repository.** Redirects are never followed (`TrackerHttpUtils.cpp`, `MakeTrackerRedirectPolicy`). Today one 301 fails the whole read. For a named view, that key becomes unanswered, the others open, and the message says it could not be read. `FetchIssuesForKeys*` keeps today's behaviour for its other callers.
- **An issue of another repository is never read.** Every key of the list must be in the configured repository, else the client refuses the view and sends nothing.

## C3. Linear team known by id only

Not opened. The message names the **Team Key** setting. Preferences already require the key (`SmatchetPreferencesUi.cpp:460`), so this is a hand-edited or old configuration. A lookup would be a request caused by untrusted text, and guessing the team from cached rows could be wrong.

## C4. A view reopened after the settings changed place

The place is part of the query (C1). Before any request, the client compares it with the settings. On a difference it returns `InvalidRequest` with `RequestNotSent`, the text says that the view belongs to another workspace, and nothing is pruned.

- GitHub needs no clause: its keys name the repository (C2).
- `LinearWorkspaceUrl` is typed by hand and could disagree with the API key. Rows carry Linear's own `url`, so a returned row whose `url` names another workspace turns the read into an error and no row is shown.
- A list typed by hand without a place is not checked.
- DEF-03 (the same gap for Jira) stays as it is.

**Residual:** Linear's cache key names the team, not the workspace. After a change to a workspace with the same team key, old cached rows can show until the refused read's message appears.

## C5. Structure

### Shared grammar: `Tracker/HttpsAuthorityPure.{h,cpp}`

Moved from `JiraLinkGesturePure.cpp`: the host, label and port rules, `AuthorityEnd`, `ParseHttpsAuthority`, and the reading of one URL token. `jira_links::ParseHttpsAuthority` stays as a forwarding function.

```cpp
namespace smatchet { namespace web_address {
struct UrlSpan {
    std::size_t Begin = 0, End = 0, Next = 0; // End: without trailing punctuation
    bool Https = false;
    bool ReachesCut = false;
};
bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority);
bool ReadUrlSpan(const char* text, std::size_t len, bool truncated, std::size_t at, UrlSpan& out);
} }
```

### Web addresses: `Tracker/TrackerWebAddressPure.{h,cpp}`

`GitHubWebHost` (from `GitHubBrowseUrls.cpp`) and `NormalizePlaneWebBase` (from `PlaneFieldCatalog.cpp:49`) move here, plus `LinearWorkspaceSlug`. `BuildBrowseUrl` and the link reader then share one rule.

### Reading and matching: `Tracker/TrackerLinkGesturePure.{h,cpp}`

```cpp
namespace smatchet { namespace tracker_links {
enum class Tracker : unsigned char { GitHub, Linear, Plane };
enum class PlaceGap : unsigned char { None, Repository, LinearWorkspace, LinearTeamKey };

struct Place {                 // one configured tracker
    Tracker Kind = Tracker::GitHub;
    std::string Authority;     // of its web pages
    std::string PathPrefix;    // self-hosted Plane under a path, else empty
    std::string First, Second; // owner+repo, workspace+team, workspace
    PlaceGap Gap = PlaceGap::None;
    bool HostIsAlsoJira = false;
};
struct TrackerLink { Tracker Kind = Tracker::GitHub; std::string Key; bool InPlace = false; std::size_t Offset = 0; };
struct ParsedTrackerLinks { std::vector<TrackerLink> Links; std::vector<web_address::UrlSpan> Claimed; };
struct TrackerPlan {
    Tracker Kind = Tracker::GitHub;
    std::string PlaceId;       // compared again before opening
    std::vector<std::string> Keys;
    std::string Query;
    std::size_t KeysOverCap = 0, OutsidePlace = 0, OtherTrackers = 0;
    PlaceGap Gap = PlaceGap::None;
};
enum class Choice : unsigned char { None, Jira, GitHub, Linear, Plane };

std::vector<Place> BuildPlaces(const TrackerConfig& cfg);
ParsedTrackerLinks ReadTrackerLinks(const char* text, std::size_t len, bool truncated, const std::vector<Place>& places);
std::string WithoutTrackerLinks(const char* text, std::size_t len, const ParsedTrackerLinks& parsed);
Choice ChooseTracker(const ParsedTrackerLinks& parsed, const std::string& focusedBackend, bool jiraOpens, bool jiraIsFirst);
TrackerPlan PlanTrackerLinks(const ParsedTrackerLinks& parsed, const std::vector<Place>& places, Tracker kind);
} }
```

`BuildPlaces` lives in its own file, `Tracker/TrackerLinkPlaces.cpp`, so that the pure unit and its fuzz target do not need the configuration.

### Named read helper: `Tracker/NamedIssueView.h`

```cpp
constexpr std::size_t kMaxNamedKeys = 20;
struct NamedIssueRead { std::vector<CachedTicket> Rows; std::vector<std::string> Unanswered; };
/// Emits the rows and fills the summary: counts, warning, NamesItsIssues, and FullSyncCompleted only when every key was answered.
void PublishNamedIssues(Result<NamedIssueRead, TrackerError> read, const ITrackerIssueReader::BatchCallback& onBatch,
                        TrackerIssueFetchSummary& summary);
```

### One gesture, several trackers

1. No tracker but Jira is configured: `ReadTrackerLinks` is not called and `ParseLinkText` gets the original text. The Jira result is the same by construction.
2. Otherwise the tracker links are read first. Each claimed link is overwritten, same length, with a harmless address (`https://x/xxx…`) before `ParseLinkText`. Word boundaries, the URL cap and "bare keys only" then behave as if it were any other web link. The claimed count is taken off "not Jira links" in the message.
3. **Why claim first:** `https://app.plane.so/acme/browse/WEB-1` is read as a Jira link today, because `/browse/KEY` matches anywhere in the path (`KeyOnJiraRoute`). On a host that is also a configured Jira site, Plane claims a link only when the workspace matches too.
4. Jira "opens" when `PlanGesture` over its links alone answers `OpenOnActive` or `SwitchToKnown`. Jira "is first" when the same plan over the text before the first in-place tracker link also does. `JiraLink` needs no offset for this.
5. The focused pane's tracker wins if it opens something, else the first. If nothing opens but a link was outside its place, one warning says so. A Jira consent dialog still appears when it is the only thing left.
6. Bare keys never compete with a link that opens.

### Session and stages

`linkgesture::Session` gains one value that both paths fill, and the later stages read it instead of `kJiraBackend`:

```cpp
struct OpenedView { std::string BackendKey, ViewId, Query, Label, PlaceId; std::vector<std::string> Keys; };
```

| Hop | Today | Change |
|---|---|---|
| `SmatchetUI::addOrReuseLinkView(UiDrawSession&, const jira_links::GesturePlan&, bool&)` | fixed "Jira" bucket | Second parameter becomes `const linkgesture::OpenedView&`. One caller |
| `IssuePaneRequest` | `targetBackendKey = kJiraBackend` | `BackendKey`. `PaneAddRequest` already carries it for a "+" on another tracker (`SmatchetGridPaneWindows_detail.cpp:178`) |
| `StepAwaitPane`, `SeedLinkGesturePane` | compare with "Jira" | Compare with `BackendKey`. `AppController::SeedNewPaneOwnedTicketIds(paneId, cfg, paneKey, ids)` already takes the key |
| `FirstFetchWatch`, `ServiceLinkWatch` | Jira texts, dialog on a refused account | `BackendKey` added. Other trackers get a toast, not the Jira dialog |

New stage code goes to `src/Ui/SmatchetLinkGestureTrackers.cpp` (the existing file has 880 lines). It needs no `AppController.h`.

## C6. Comparing places, and when the settings are read

Comparison is exact on the authority, port included, and ignores case on the names. `LinkIsOnAnotherSite` is **not** used: it strips a leading `api.`, `app.` or `www.` label, which is right for a stored link and too loose for untrusted text.

| Tracker | Authority | Names |
|---|---|---|
| GitHub | web host of `GitHubBaseUrl` | owner, repository |
| Linear | exactly `linear.app` | workspace slug of `LinearWorkspaceUrl`, `LinearTeamKey` |
| Plane | web base of `PlaneUrl`, with its path prefix | workspace |

- A link on `github.com` or `app.plane.so`, while that tracker is configured for another server, counts as outside its place. Any other unknown host is an ordinary web link.
- An address with a login part, `http`, or a form the strict grammar refuses gives no place, so nothing opens on it.

The settings are read four times:

1. At the start, `PlaceId` is captured.
2. At Commit, `BuildPlaces(d.cfg)` runs again. A different `PlaceId` ends the gesture with a message.
3. At AwaitPane it is compared once more before the success message.
4. At send, `LinearClient::SiteAuth` and `PlaneClient::CheckSite` run, then the place in the query (C4) or the repository check (C2).

## Threat model

The text is written by whoever sent the message. What must hold: it can only pick issues in a place that the user already set up.

| Stage | Threat | Answer |
|---|---|---|
| Text in | Size, many links | 64 KiB, 200 links, 8,192 bytes per link, one linear scan |
| Host | Look-alike, login part, escapes, port | Shared strict grammar, then exact comparison |
| Path | Escapes, extra segments, odd keys | Whole-path match per tracker. Allowed bytes only, no `%`, number of 1 to 10 digits with no leading zero |
| Key | Injection into a query, name or GraphQL | Rebuilt from checked parts. Owner, repository, workspace and team text comes from the settings, not from the link |
| Out of place | A request that tells the sender something | Nothing is sent. The message gives a count and a reason, never the address |
| Opening | Settings change in between | The four checks above |
| Sending | Token to another host | The host comes from the settings only; redirects are not followed |
| Answer | Hostile server returns other rows | Each client keeps only rows whose key was asked for |
| Log | Token or link text | Counts and tracker names only |

`security-review` runs on the client slices and on the reader and gesture slices.

## C7. Offline

- The pane is seeded with the named keys, so cached rows show at once with the existing freshness cue.
- A transient failure shows no count, as for Jira today (`ServiceLinkWatch`).
- For the three trackers the count comes from the answer, not from the pane: `SyncSessionStats::BodiesFetched` against the keys asked for. With no parent walk, the two match. Rows seeded from the cache cannot hide a missing issue.
- `Completed == false` changes the wording from "returned 3 of 5" to "3 of 5 could be read". An unanswered key is never called missing.

## C8. Contracts

No command, config key, MCP tool, Lua function or saved-file format changes. No new virtual. Requests keep their shapes, but a `key in (…)` query now causes a read by key where it caused a list read.

**One exception:** Linear's issue query has no `includeArchived`, so an archived issue does not come back, and Linear archives closed issues by itself. The specification asks for issues "whatever their state". Adding the argument to the read by key is a new request shape. It is its own slice and waits for #3408.

## Risks

- **Cross-tracker opening is not new code**, but this gesture is a new caller. The "+" picker on another tracker uses the same request.
- **Plane keys of several projects.** The field catalog comes from the first project (`PlaneFieldCatalog.cpp:634`), so status choices for the others may be wrong or missing. Same limit as any Plane view that shows a foreign issue.
- **Repository spelled differently in Preferences than on GitHub:** cached rows are not found before the first answer, because row ids compare exactly. The online result is right.
- **A key that stays unanswered** keeps the view incomplete, with a warning at each sync, until the link is removed.
- **Localization:** new keys only. Existing Jira texts keep their keys and wording.
- **Both targets** compile everything here. No GLFW or OpenGL include is added.
