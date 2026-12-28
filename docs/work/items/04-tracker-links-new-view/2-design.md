# 04 · Open GitHub, Linear and Plane links in a new view — Design

Implements `1-specification.md`. Builds on the Jira link gesture ([closed/02](../../closed/02-jira-link-drop-paste-view.md)).

**Goal:** a pasted or dropped link to an issue in the tracker's own place opens in one saved view that holds exactly the named issues, with no change to any Jira result.

## Shape

1. **A view query can be a list of keys at a named place.** Linear, GitHub and Plane clients serve such a view with their existing read by key, never with a search or list that is filtered afterwards. The sync service skips the parent and sub-issue walk for such a view and never deletes a cached row on its account.
2. **A new pure unit, `tracker_links`, reads and matches links.** `jira_links` keeps its interface and results. Its host grammar and the reading of one URL token move to a shared unit.
3. **The gesture plans once over all trackers, then takes one path.** Either today's Jira stages run unchanged, or a short new path (Commit, AwaitPane) does.

| Component | Change |
|---|---|
| `Tracker/` pure units | New: `HttpsAuthorityPure`, `TrackerWebAddressPure`, `TrackerLinkGesturePure`, `NamedIssueView.h`. `JiraLinkGesturePure.cpp` loses the moved helpers |
| `Tracker/` GitHub, Linear and Plane clients, two translators | Behaviour, no new virtual |
| `ITrackerIssueReader.h` | Two fields on `TrackerIssueFetchSummary` |
| `Sync/TicketSyncService.cpp` | Walks skipped, own roster step, no stale marks |
| `QueryFacetClausesPure`, facet chips | Locked for a named view |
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

### Query text: a **named view**

| Tracker | Text |
|---|---|
| GitHub | `key in ("acme/app#7","acme/app#12") AND place = "github.com/acme/app"` |
| Linear | `key in ("ENG-7","ENG-12") AND place = "linear.app/acme/eng"` |
| Plane | `{"key":["WEB-7","WEB-12"],"place":"app.plane.so/acme","project_id":"WEB"}` |

- **The place is the full place**: web authority with port, path prefix, then owner and repository, workspace and team, or workspace, all lower case. One function, `PlaceId`, builds it for the gesture and for the check in the clients. All three trackers use the same word.
- **The place marks the query.** A `key in (…)` list without a `place` keeps today's behaviour to the letter: dropped with a warning on GitHub and Linear, ignored on Plane. `place` means nothing today, so no saved view changes its result after an update.
- **A query that has a `place` must have exactly the form above**, as Smatchet writes it: one non-empty list, one place, nothing else (Plane: also `project_id`), 1 to 20 keys, each in the form of a row id (upper case for Linear and Plane, no leading zero, no UUID), and every key inside the place (repository or team). Anything else is refused before a request: OR, a second list, `not in`, a further clause, another operator, a repeated or non-string place, an unclosed quote. Nothing is dropped with a warning, so a damaged place can never turn into an unchecked read or a whole-repository read.
- Keys are de-duplicated and sorted by project, then number. The same set gives the same text, which is what `Views::AddOrFindInBucket` compares (`Views.cpp:89`). `project_id` is the first key's project. The GitHub keys use the spelling of Preferences.
- A single link also uses the list form. Today's GitHub `key = "…"` still runs the search and filters it (`GitHubIssueSearch.cpp`, `applyKeyFilter`), so it can miss an issue in a large repository.
- An older Smatchet that opens a named view shows the whole repository, team or project, with its usual warning. Accepted.
- Keys, place and project are read from one text, the query the sync was started with. Plane takes them from two sources today (`PlaneIssueSearch.cpp:588, 606`), and Linear prefers the active view's stored text.

### The path, hop by hop

| Hop | Today | Change |
|---|---|---|
| Recognition | none | `ReadNamedView(backend, query)` answers `NotNamed`, `Named` (keys, place) or `Malformed`. It runs before the translators, which stay as they are |
| `FetchIssues`, `FetchIssuesStreamed` | search or list | `Named`: check the place, then `ReadNamedIssues`. `Malformed` or another place: refused unsent |
| `FetchIssuesChangedSince` | `updated >= …` | Place check, then the named issues. **Ok with the answered rows** when only some are unanswered; an error only when nothing was answered. The contract allows a heavier answer |
| `FetchIssueKeysForView` | keys-only walk | Place check, then the query's own keys, **with no request**. Refused: an error, which skips the cycle |
| `FetchMissingParentsIntoQueue`, `FetchChildrenIntoQueue` | always run after a full fetch (`RunFullFetch`) | Skipped when `summary.NamesItsIssues` |
| `BuildQueryBrowseUrl` | GitHub: search page | One key: its page. Several: empty, so the button is off (`SmatchetViewsDashboardUi.cpp:379`) |
| Editor validation | `IgnoredClauseNote` runs the translator | `Named`: silent. `Malformed`: says that the view lists fixed issues and must keep its form |
| Facet chips | each judges its own clause | All locked for a named view, with that note. Otherwise a chip would add a clause and the view would be refused |
| Project pill, `ExtractProjectFromQuery` | reads `project_id`, a leading `owner/repo`, or the team | Plane keeps working. GitHub and Linear answer empty, and callers fall back to the settings |
| Commands and MCP | pass the query through | None |

Why `FetchIssueKeysForView` needs no request: membership of this view is its text. An issue can be deleted, but it cannot leave the view. The monitor compares that list with the pane's rows by exact text (`MembershipDiffPure.h`). Linear and Plane keys are already in row-id form. GitHub's row ids carry GitHub's own spelling of the repository, so the client remembers the spelling of its last named read, only if it equals the configured repository without regard to case, and answers in it. The joint read is asked in it too, because it compares exactly (`GitHubIssueHierarchy.cpp:322-363`) and would otherwise read every issue twice. Before the first read `FetchIssueKeysForView` returns an error, which only skips the cycle.

### What a sync of a named view does to rows

`ReadNamedIssues` returns rows plus the keys that got **no answer**. The query is known before the read, so the sync knows the named keys whatever happens.

| Situation | Pane | Cache |
|---|---|---|
| Always, also on failure or refusal | Rows and owned ids that are not named keys are dropped (compared without case) | **Never touched** |
| Rows came back and every key was answered | Named keys without a row are dropped too | Untouched |
| Some keys unanswered, or no row at all | Named rows stay, with a warning | Untouched |
| The read failed | Named rows stay, `FetchError` with its kind | Untouched |
| Refused place or malformed | The pane is emptied and the error's text says why | Untouched |

- **A named view never marks a cached row stale.** A list of keys says nothing about other rows, and "no such issue" is also what a token without access gets. `FullSyncCompleted` stays false for the cache step (`PublishWorkerResult`); the pane step uses its own fields. A deleted issue leaves the cache when an ordinary view of the tracker syncs, as today.
- **No row at all is never a complete answer**: a wrong token looks the same.
- The first line needs a step of its own. Today the roster converges only after a complete, non-empty sync (`TicketSyncService.cpp`, `ConvergeActiveTicketsToSessionKeepSet`), so rows of the previous view would stay in the pane and the monitor would report each of them as having left.
- "No such issue" is GitHub 404 or 410, Linear returning no row, and Plane 404 for the key. Unanswered is a GitHub 301, 307 or 308 and a Plane project that answers 403. Plane's present call gives Ok without the key for both (`PlaneIssueSearch.cpp:759-770`) and an error when all projects are refused, so it gets an out-parameter for refused keys.

### Limit

**20 issues per view.** Two reasons:

- Plane looks up at most 20 keys one by one (`FetchRowsNotMet`, `kMaxRequests = 20`). Above that, a server that ignores the list filter answers "too large to look through".
- Every GitHub pull request in the list costs one request per read, because the joint read returns issues only (`GitHubIssueHierarchy.cpp`, `FetchIssuesTogether`). The monitor polls every 120 s by default.

One constant, `tracker::kMaxNamedKeys`, serves the gesture and the clients. A longer list with a place is refused, not cut, so no key beyond the limit can count as missing. The 511-byte cap of the Jira query is not copied: the Views editor now holds a growing string (`viewJqlEditor.buf`).

## C2. Pull requests, closed and moved issues (GitHub)

- **Pull requests** work through the existing single read, with their merged or closed status. The columns that only the search fills (`pr.*`) stay empty in this view. A newer version of the row also replaces them in the shared cache until a view that searches syncs again. Every read by key already does that; accepted.
- **Closed issues** need nothing: a read by key has no state filter.
- **Moved issues or a renamed repository.** Redirects are never followed (`TrackerHttpUtils.cpp`, `MakeTrackerRedirectPolicy`). Today one 301 fails the whole read. For a named view, that key becomes unanswered, the others open, and the message says it could not be read. `FetchIssuesForKeys*` keeps today's behaviour for its other callers.
- **An issue of another repository is never read or shown.** Every key must be in the place. The single read compares only the number today and takes the repository from the answer (`GitHubIssueSearch.cpp:937-942`, `GitHubIssueSearchMapping.cpp:91-113`). For a named view the row's id must equal an asked key without regard to case, else the read is a Parse error.
- **Parent titles** are still read for the parent column, as for every read by key.

## C3. Linear team known by id only

Not opened. The message names the **Team Key** setting. Preferences already require the key (`SmatchetPreferencesUi.cpp:460`), so this is a hand-edited or old configuration. A lookup would be a request caused by untrusted text, and guessing the team from cached rows could be wrong.

## C4. A view reopened after the settings changed place

Before any request the client builds the place it is about to send to and compares it with the one in the query. On a difference it returns `InvalidRequest` with `RequestNotSent`; the text says that the view belongs to another repository, workspace or team and names Preferences > Tracker. An empty setting is a difference.

- **GitHub:** the place comes from the address that the request will really use. With an empty `GitHubBaseUrl` the client pairs the live token with the address it was built with (`GitHubClientHelpers.cpp:354-375`), so the settings alone do not say where a request goes. A named view also passes the server check that writes use (`WriteAuth`), so the token never reaches another server.
- **Linear:** the team is part of the place, because the read by key does not look at the configured team (`LinearClient.cpp:325-329`), and with a team id set the cache key ignores the team key (`CacheBackendKeyPure.cpp:86-96`).
- **Plane:** the place has the port and the path prefix. Cache keys, and so `CheckSite`, drop both.
- **The Linear workspace address is typed by hand** and could disagree with the API key. Every returned row must have a `url` that the strict grammar accepts, on `linear.app`, in the workspace of the place. A missing or odd `url` fails the read and no row is shown.
- **Cached Linear rows of another workspace.** The cache key names the team, not the workspace. A cached row is put into a named pane, by the gesture or at a restart, only when its stored `url` is in the workspace of the place.
- DEF-03 (the same gap for Jira) stays as it is. Ordinary Linear views keep today's behaviour with such rows; that is noted in `Spawned.md`.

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
    std::string Id;            // PlaceId: the text in the query
    std::string ApiAddress;    // compared with Id before opening; never shown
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
    std::string PlaceId, ApiAddress; // both compared again before opening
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
enum class NamedViewKind : unsigned char { NotNamed, Named, Malformed };
struct NamedView { NamedViewKind Kind = NamedViewKind::NotNamed; std::vector<std::string> Keys; std::string Place; };
NamedView ReadNamedView(const std::string& backendKind, const std::string& query); // pure
struct NamedIssueRead { std::vector<CachedTicket> Rows; std::vector<std::string> Unanswered; };
/// Emits the rows and fills the summary: counts, warning, NamesItsIssues, NamedKeys, NamedAnswerComplete.
/// FullSyncCompleted stays false.
void PublishNamedIssues(Result<NamedIssueRead, TrackerError> read, const ITrackerIssueReader::BatchCallback& onBatch,
                        TrackerIssueFetchSummary& summary);
```

### One gesture, several trackers

1. No tracker but Jira is configured: `ReadTrackerLinks` is not called and `ParseLinkText` gets the original text. The Jira result is the same by construction.
2. Otherwise the tracker links are read first. **Every recognised tracker link is claimed, in or out of its place**, and also one whose place has a gap: overwritten, same length, with a harmless address (`https://x/xxx…`) before `ParseLinkText`. Word boundaries, the URL cap and "bare keys only" then behave as if it were any other web link. The claimed count is taken off "not Jira links" in the message.
3. **Why claim first:** some tracker addresses are read as Jira links today, because `/browse/KEY`, `/issue/…` with certain title words, and `?selectedIssue=KEY` match on any host (`KeyFromUrl`, `KeyOnJiraRoute`). Unclaimed, a Plane link to another workspace would open the dialog for an unknown Jira site.
   - **Exception:** on a host that is also a configured Jira site (Plane or a GitHub server), only an in-place link is claimed.
   - **The rule to test:** the Jira result equals that of the same text with each claimed link replaced by an ordinary web link. So a text whose first link is a Plane link can now lead to another Jira site than before. That is the result the user would get without the Plane link.
   - A tracker plan that fails later never falls back to a Jira plan.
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

`BuildPlaces` treats an empty `GitHubBaseUrl` as github.com and ignores case and a trailing slash in the configured addresses. A link that touches a non-ASCII byte is not opened: such a byte ends a web address for the scanner, so the number before it may be cut short.

The settings are read at the start, at Commit and at AwaitPane, and a different place or API address ends the gesture with a message. At AwaitPane the pane exists already, so it is closed. Between these reads the client's check decides (C4).

## Threat model

The text is written by whoever sent the message. What must hold: it can only pick issues in a place that the user already set up.

| Stage | Threat | Answer |
|---|---|---|
| Text in | Size, many links | 64 KiB, 200 links, 8,192 bytes per link, one linear scan |
| Host | Look-alike, login part, escapes, port | Shared strict grammar, then exact comparison |
| Path | Escapes, extra segments, odd keys | Whole-path match per tracker. Allowed bytes only, no `%`, number of 1 to 10 digits with no leading zero |
| Key | Injection into a query, name or GraphQL | Rebuilt from checked parts, at most 64 letters, digits or underscores and 10 digits, Linear and Plane in upper case. Owner, repository, workspace and team text comes from the settings. Only Plane's project part comes from the link |
| Out of place | A request that tells the sender something | Nothing is sent. The message gives a count and a reason, never the address |
| Opening, reopening | Settings change in between, or later | The client's own check just before sending is the control (C4); the earlier ones give better messages |
| Sending | Token to another host | The place is built from the address the request will use; redirects are not followed |
| Answer | Hostile or partial answer | Rows must match an asked key (GitHub: new check), Linear rows the workspace. The cache is never pruned |
| Log | Token or link text | The gesture logs counts and tracker names. Clients may log the checked key of an opened link, as today. Text of a link that is not opened is never logged |

`security-review` runs on the client slices and on the reader and gesture slices.

## C7. Offline

- The pane is seeded with the named keys, so cached rows show at once with the existing freshness cue. Linear rows pass the workspace filter of C4 first.
- A transient failure shows no count, as for Jira today (`ServiceLinkWatch`).
- For the three trackers the count comes from the answer, not from the pane: `SyncSessionStats::BodiesFetched` against the keys asked for. With no parent walk, the two match. Rows seeded from the cache cannot hide a missing issue.
- `NamedAnswerComplete == false` changes the wording from "returned 3 of 5" to "3 of 5 could be read". An unanswered key is never called missing.

## C8. Contracts

No command, config key, MCP tool, Lua function or saved-file format changes. No new virtual. Requests keep their shapes. Only a query with a `place`, which no snapshot of #3408 has, causes a read by key where a list read ran.

**One exception:** Linear's issue query has no `includeArchived`, so an archived issue does not come back, and Linear archives closed issues by itself. The specification asks for issues "whatever their state". Adding the argument to the read by key is a new request shape. It is its own slice and waits for #3408.

- A refused place is `InvalidRequest`, which the watch words as "rejected the query" today (`SmatchetGridPaneWindows.cpp:379-385`). For the three trackers it shows the error's own text. `FetchIssuesForKeys*` never returns this error, because the sync reads it there as "issue gone" (`RefusalIsolatingFetchPure.h:42`).

## Risks

- **Cross-tracker opening is not new code**, but this gesture is a new caller. The "+" picker on another tracker uses the same request.
- **Plane keys of several projects.** The field catalog comes from the first project (`PlaneFieldCatalog.cpp:634`), so status choices for the others may be wrong or missing. Same limit as any Plane view that shows a foreign issue.
- **Repository spelled differently in Preferences than on GitHub:** cached rows are not found before the first answer, because row ids compare exactly. The online result is right.
- **A key that stays unanswered** keeps a warning at each sync. The other issues stay live.
- **Localization:** new keys only. Existing Jira texts keep their keys and wording.
- **Both targets** compile everything here. No GLFW or OpenGL include is added.
