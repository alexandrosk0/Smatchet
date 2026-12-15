# Ideas

`IDEA-NN` — proposals the user is **unsure** about, **not yet approved**. The upstream funnel: an
idea can't be promoted to a work item directly; on approval it **graduates** to
[BACKLOG.md](BACKLOG.md) — a move, not a copy: delete the `IDEA-NN`, repoint its cross-references to
the new `BL-NN`, no tombstone. Lifecycle and citation rules:
[work-items.md → Tracking](../../agent-layer/docs/agent-rules/work-items.md#tracking).

Entry shape: `- **IDEA-NN — <title>** — <one-liner>; <source (item / conversation / review)>`.
This ledger holds only **open** and **`Promoted → NN-slug`** entries — resolved ones are deleted.

- **IDEA-01 — A bare key that would switch the active site could ask first** — a key whose project only an additional site (added earlier from a link, inheriting the first site's account) is known to have switches to that site with no dialog, as a link to it would; a key carries less intent than a link, and a project of the same name created by someone else on that site would draw it; a consent step for a switch caused by a bare key, or ranking rows with their own account first, would close it; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security review of S9)
- **IDEA-02 — A live project list for a non-active Jira site** — a bare key whose project only a non-active site has, and that site has never been opened or listed, is "not known"; asking that site's list needs a Jira client bound to a site (#2445); [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (spec B6.3)
- **IDEA-03 — Prune or cap auto-created `Links:` views** — every link gesture can add a saved `Links: …` view, so a user who pastes often accumulates them with nothing to prune; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (threat-model open question)
- **IDEA-04 — Ask before a link switches to an additional site that has no account of its own** — a lighter "Switch to X?" prompt, at least for sites a gesture added; today the first consent covers later links to that host; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security review of S5)
- **IDEA-05 — A shared sentinel-scan helper in `scripts/dev/lib/ui-test-driver.sh`** — clear text, base64 form, child marker and debug level, for every bucket-E driver that seeds credentials; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security review of S5)
- **IDEA-06 — A lint that fails when the Preferences add-site buffer (`extraJiraAddDomainBuf`, `extraJiraRows`) is written outside the Preferences TUs** — the consent flow relies on only the Preferences code writing that buffer, and a test or lint should fail on a write from anywhere else; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (security critique)
- **IDEA-07 — One strict authority parser shared with the field-icon origin check (`ParseHttpOrigin`)** — two strict host/origin parsers now exist and can drift apart; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (threat-model open question)
- **IDEA-08 — Pasting the same links again could focus the existing pane** — the view is reused (one saved view) but each paste opens another pane, so three pastes of one link give three panes; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (manual QA, Paste 4 observation)
- **IDEA-09 — Say sooner when the first fetch of a link-opened pane fails offline** — the "Sync Failed" toast came only after the retries, 31.9 s after the paste, though the cached row and the offline banner showed at once; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (manual QA, Paste 5 observation)
