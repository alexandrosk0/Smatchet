# Jira link gesture: manual checks never run (real second site, X11 drag, Unreal)

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-14
- **Observed on**: PR #2719 (closed work item [02-jira-link-drop-paste-view](../../../work/closed/02-jira-link-drop-paste-view.md)). The user's manual QA on 2026-12-14 signed the item off but did not run these steps.
- **Status**: open

## What happened

The manual QA sheet of the item had steps that need a real Jira site, a real X11 drag or the Unreal host. The user ran Paste 1-5 (with three bare keys in Paste 2) and the text-field check on Windows 11 and skipped the rest:

- **Second site 1-4:** adding an Atlassian Cloud site from a pasted link and reusing the first key; switching to a known second site (by link and by bare key); a Cloud site where the account has no access (plan probe 12: what Jira answers, a 401 or an empty result).
- **Bare keys 1-4 as written** (a never-opened project on the active site, a sentence with `UTF-8` / `SHA-256`, `NOPE-1` alone, a bare key offline) were not reported one by one; Paste 2 and Paste 5 covered a bare key online and offline.
- **Linux drag 1-2:** an issue link dragged from Firefox on an X11 session opens the view, and a non-Jira page link says nothing (plan probe 9: GLFW delivers the link as an `https://` entry).
- **Unreal 1:** the paste hook fires under the Unreal host (plan probe 10).

The fixture-backed bucket-E group `JiraLinkGesture` (38 cases) already covers the consent, add-site, two-site, auth-reject and bare-key-switch paths against a fake Jira, so the open part is what a fake cannot show: the real site's answers, the real drag source and the real host.

## What would close it

Run the steps once on the matching setup (a second Cloud site, an X11 session, the Unreal plugin) and record the result on a PR or here; or automate the X11 drag and the Unreal paste once those lanes exist (the Windows drag shipped in [03-windows-link-drag](../../../work/closed/03-windows-link-drag.md)).

Last-reviewed: 2026-12-22. Still open: the steps need a second real Atlassian Cloud site, a real browser drag on an X11 desktop, and the Unreal host. None of them exists in CI or in a cloud session.
