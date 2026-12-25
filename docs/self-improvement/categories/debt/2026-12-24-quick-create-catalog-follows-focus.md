- 2026-12-24 · code-review · [debt] · P3 — Quick Create and the new-issue row remember the fetched project, not the pane it was fetched for
  Details: `quickCreateLastFetchedProjectKey` and `newIssueDraftLastFetchedProjectKey` (`Source/Core/include/Ui/SmatchetUiSession.h`)
  are set before the catalog refresh starts and hold the project only. When focus moves to another pane while Quick
  Create is open, the catalog lands in the pane that asked (`AppController::StartFieldCatalogRefresh`), but
  `GetRequiredFieldSet` and `CreateIssueAsync` read the newly focused pane, and the marker stops a second fetch. A
  refresh that is dropped (tracker switch, catalog clear) is not retried for the same reason. The effect is missing
  required-field marks until the project changes again.
  "Create another" makes it last longer: it carries the project and the marker from issue to issue. After a refresh
  that failed offline the fields therefore stay missing for every following issue, also back online. The tracker then
  refuses the create; the text stays in the form.
  Concrete next action: key the marker by pane and project, and clear it when the refresh reports false.
  Status: open
  Last-reviewed: 2026-12-25
