- 2026-12-27 · security-review · [debt] · P3 — User Info window: GitHub's activity feed takes links and texts as they come

Details:
Left open by the reviews of #3415. The missed cancel, the cancel that hit another window and the drawing of every row are fixed (#3418).

- **GitHub's feed takes link and texts as they come** (`GitHubActivityFeedPure.cpp`). A hostile server could put any web page behind "Open in browser". `LinearHistoryPure.cpp` checks the link and cuts the texts. The window itself draws at most 512 bytes of a text in a row and 4,000 in its tooltip.

Concrete next action:
Build GitHub's link from the configured server and the issue key, and cut the texts.

Status: open
Last-reviewed: 2026-12-29
