- 2026-12-27 · security-review · [debt] · P3 — User Info window: a cancel can be missed, all rows are drawn, GitHub's texts have no limit

Details:
Left open by the reviews of #3415. The rows, the texts and the cancel of an activity read are older than that change; the rest came with it.

- **A cancel can be missed.** The window checks its own cancel token and then calls the tracker. When it closes between the two, the read does not notice and runs to its page limit. Jira, Plane and Linear reset a flag at the start of `FetchUserActivity`; GitHub counts the cancels, which keeps parallel reads apart but leaves the same gap. On Linear the teams and members requests have no cancel at all, so leaving the app waits for one request with its retries.
- **A cancel can hit another window.** On GitHub the profile popup of the annotate window uses the same client, so closing User Info also ends the popup's request for teams. The popup then shows an error until it is opened again. `FetchPaneUserGroupNames` and `FetchPaneGroupMembers` also log a cancel as an error; `FetchPaneUserActivity` does not.
- **Every activity row is drawn in each frame** (`SmatchetUserInfoUi_Sections.cpp`). A copy of the row code took 25 ms per frame for 2,500 rows with 2,000-byte texts.
- **GitHub's feed takes link and texts as they come** (`GitHubActivityFeedPure.cpp`). A hostile server could put any web page behind "Open in browser". `LinearHistoryPure.cpp` checks the link and cuts the texts.

Concrete next action:
Pass the window's cancel token into the `ITrackerActivity` calls, draw the rows through `ImGuiListClipper`, and build GitHub's link from the configured server and the issue key.

Status: open
Last-reviewed: 2026-12-27
