# 02-jira-link-drop-paste-view — QA

Manual checks only: real clipboards, a real Jira site's answers, real OS drags, and reading the
messages. Generated from `3-plan.md` § QA. This sheet records no results and gates nothing; a
defect found while working a step goes into `Spawned.md`.

### Paste

- **1.** Copy an issue link from the browser's address bar, focus a Jira grid pane with no cell selected and press Ctrl+V => a `Links: …` view opens in a new pane, and the toast names one issue and your site's host.
- **2.** Copy a rendered chat or e-mail message that contains two issue links and other text, and paste it the same way => both issues open, and the toast reads naturally in the app's language (check French once).
- **3.** Paste text that holds a link on your site and a link on another Jira site => the view opens for your site and the toast says one link on the other host was not opened.
- **4.** With the Views window focused (not a grid), paste an issue link => the view opens in a new pane.
- **5.** Go offline, then paste a link to an issue you opened earlier => the pane opens and shows the cached row with its freshness cue.

### Second site

- **1.** Paste a link to an Atlassian Cloud site Smatchet is not set up for, where your account has access, and choose **Add site** => the site appears under Preferences > Tracker as an additional site with empty e-mail and token, the toast says the site was added and is now active, and the view shows the issue.
- **2.** With two sites set up, make the first active and paste a link to the second => the active site switches, the other Jira panes follow, and the toast says so.
- **3.** Paste a link to an Atlassian Cloud site where your account has no access and choose **Add site** => either the dialog says the key was not accepted and **Open Preferences** brings that site's row into view, or the toast says none of the issues were found and points at that site's e-mail and API token.

### Linux drag

- **1.** On an X11 session, drag an issue link from Firefox onto the standalone window => the view opens.
- **2.** Drag a link to any non-Jira page onto the window => nothing happens and no "File not opened" message appears.

### Unreal

- **1.** In the Unreal plugin, focus a Jira grid pane with no cell selected and press Ctrl+V with issue links on the clipboard => the view opens in a new pane.
