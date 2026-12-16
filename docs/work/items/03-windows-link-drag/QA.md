# 03-windows-link-drag — QA

Manual checks only: a real drag from a real browser or chat window cannot be automated yet. Generated from `3-plan.md` § QA. This
sheet records no results and gates nothing; a defect found while working a step goes into `Spawned.md`. Windows only.

### Windows drag

- **1.** Drag the address-bar link of a Jira issue from Chrome onto the Smatchet window and release => a `Links: …` view opens in a new pane and the toast names the issue and your site.
- **2.** Repeat from Edge and from Firefox => the same result in each.
- **3.** Select a sentence that mentions `BLOOP-109` (a project you have opened) in a chat window or web page, drag it onto the window => the view opens for the key.
- **4.** Drag a link to an Atlassian Cloud site you have not set up onto the window so that the **Open Jira links** dialog shows, then drag a second Jira link over the window => the cursor shows "no drop" and releasing it does nothing.
- **5.** Drag a link to a non-Jira page onto the window => nothing opens and no "File not opened" message appears.
- **6.** Drag a `.md` file from Explorer onto the window => it opens in the Plan Docs viewer; drag a `.png` => the "File not opened" notice appears (both as before this change).
