# 04 · Open GitHub, Linear and Plane links in a new view — Post-implementation review (pass 1)

Problems only. Reviewed commit `5da0bb95b` (feat(tracker): pasted links to archived Linear issues open), with `a502de156` and `c344bc62c`, against
`1-specification.md`, `2-design.md`, `3-plan.md`. No praise, no restatement.

Paths are relative to `Source/Core/` unless they start with another top-level directory. All problems were read from the code; no live tracker was used.

---

## 1. In a Plane view of links from two projects, a status picked for an issue of the second project is always refused

The field list of such a view is the first key's project (`3-plan.md`, S4 deviation), so the status list offers that project's states. The grid
sends the id of the picked state (`src/TicketFieldEditor.cpp:386`), `BuildFieldPayload` passes it on (`src/Tracker/PlaneIssueMutation.cpp:495`), and
`ResolveNamesInPlace` checks it against the states of the issue's own project (`src/Tracker/PlaneIssueMutation.cpp:238-285`).

Scenario: paste links to `WEB-7` and `OPS-3`, then set the status of the issue whose project is not the first. The edit ends with "A chosen state
does not belong to this issue's Plane project", also when both projects have a state of that name. A label picked from the list ends the same way
(`tests/Core/PlaneIssueMutationHttp.test.cpp:261` pins that). Nothing wrong is written.

The check is older than this item, but only a view of links makes issues of two projects its main rows. The specification says that the view can be
edited like any other (B4.3), and QA step 7 of the plan expects "a status edit works on each". The design names the limit under Risks
(`2-design.md:297`); `Spawned.md` does not.

- **Severity:** Medium
- **Disposition:** defer (→ Spawned.md, Bugs). A possible fix: turn the picked id into its name with the loaded list, and look that name up in the
  issue's project. Correct QA step 7 now.

## 2. A link to a GitHub server at `<name>.ghe.com` is dropped without a word

The API address there is `https://api.<name>.ghe.com`. `GitHubWebHost` maps only `api.github.com` and addresses that end in `/api/v3`
(`src/Tracker/TrackerWebAddressPure.cpp:64-75`), so the place becomes `api.<name>.ghe.com/<owner>/<repo>`.

Scenario: GitHub is set up with that address, and the user pastes `https://<name>.ghe.com/<owner>/<repo>/issues/7` of the repository that is set up.
The host matches no place, so the text counts as an ordinary web address: no pane and no message. Priority 3 of the specification says that a link to a
tracker that is set up is opened, or the message says why not. The plan names this under "Out of scope" (`3-plan.md:231`); `Spawned.md` does not.

- **Severity:** Low
- **Disposition:** defer (→ Spawned.md, Bugs). The fix belongs in `GitHubWebHost`, which also builds the browser links.

## 3. Offline, a pasted GitHub link shows nothing when Preferences spell the repository in another case than GitHub

A pasted key takes the spelling of the settings (`src/Sync/TrackerLinkPlaces.cpp:42`), while a saved row has GitHub's
(`src/Tracker/GitHubIssueSearchMapping.cpp:90-113`). The cache is read by exact id (`src/Sync/PaneRowRule.cpp:51-58`), and a new pane has no recorded ids
in GitHub's spelling to fall back on.

Scenario: the settings say `acme/app`, GitHub says `Acme/App`, and issue 7 is saved. Offline, a link to it opens an empty pane, against A8. The first
online answer puts it right. The design accepts this under Risks (`2-design.md:298`); `Spawned.md` does not have it.

- **Severity:** Low
- **Disposition:** defer (→ Spawned.md, Backlog).

## 4. The sheet for the live checks was not made, and `Spawned.md` does not mention them

The plan has a QA section and lists `QA.md` among the files of S8 (`3-plan.md:112`). `agent-layer/docs/agent-rules/work-items.md` § QA asks for the sheet
at the end of the implementation. It does not exist, and § Deviations does not say so. The seven steps and criterion A12 are open only in
`docs/self-improvement/categories/test/2026-12-30-tracker-links-live-qa-not-run.md`, which sends the reader to a plan that the close deletes.

- **Severity:** Low
- **Disposition:** fix. Write `QA.md` from the plan, or record the deviation; copy the seven steps into the backlog entry before the close, and name
  that entry in `Spawned.md`.

## 5. Three planned UI cases are missing, and the plan does not say so

`tests/ui/tracker_link_gesture.test.cpp` has 13 cases. The verification table also plans: refused addresses with an empty request log (A2, `3-plan.md:185`),
a paste with a GitHub pane focused (A4, `:187`), and a view reopened after its place changed (A13, `:196`). The unit and scripted-server tests cover the
rules behind all three, so what is missing is the check through the app. § Deviations and § Verification (actual) do not mention it.

- **Severity:** Low
- **Disposition:** accept — record it under § Deviations; add the A4 and A13 cases when that file is next changed.

## Verdict

```json
{
  "criteria": {
    "task_satisfaction": 0.9,
    "correctness": 0.9,
    "evidence_quality": 0.85,
    "regression_risk": 0.9,
    "security": 0.95,
    "project_invariants": 0.95,
    "scope_discipline": 0.95,
    "verification_completeness": 0.75
  },
  "confidence": 0.8,
  "hard_veto": false,
  "veto_reason": ""
}
```
