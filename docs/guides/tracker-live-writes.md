# Live write checks for Plane, Linear and GitHub

`tests/live/tracker_live_writes.cpp` writes to real accounts and reads the values back. It is opt-in: no workflow and no
test suite builds or runs it, it needs `SMATCHET_LIVE_WRITES=1`, and it refuses to start where `CI` is set. A tracker
without its key is skipped.

**Use throwaway accounts only.** Each run makes one issue per tracker, titled `[smatchet-live] ...`, and at the end
deletes it (Plane), archives it (Linear) or closes it (GitHub). A run that is cut short leaves the issue behind. Ctrl-C ends it after
the request under way (up to a minute or two when a server does not answer) and still removes the settings folder; a crash or `kill -9` leaves `smatchet_env_test_*` with the keys in the temporary folder, so
delete it by hand.

## What each account must hold

| Tracker | Contents | Key |
|---|---|---|
| Plane | One workspace with one project: two or more states, one label, one cycle that has not ended, one member | API key of a project **admin or member**. Plane offers no narrower permissions for it, so keep the workspace empty otherwise |
| Linear | One workspace with one team: two or more workflow states, one label, one project | Personal API key with **Read** and **Write**, limited to that team |
| GitHub | One **public** repository: one label, one open milestone. One Projects board owned by the same account, with one field each of text, number, date and single select | Classic token with **`public_repo`** and **`project`**. A fine-grained token cannot reach a board owned by a user |

A value to write must differ from the one the issue already has, so one spare is needed: two states, not one.

An item that is missing makes its check say `SKIP`, never `PASS`. With a private GitHub repository the token needs `repo`
instead of `public_repo`. To check that a mention *notifies* somebody, a second person must be named by hand: the
program only sees that the service stored a mention.

The key names and permissions above come from the vendors' SDKs and third-party pages; the vendors' own pages could not
be opened when this was written, so the wording in their settings may differ.

## Running it

Linux. Set the keys in the shell that runs the program, never in a file of this repository. The program removes them
from everything it prints, ignores the app's own `SMATCHET_*` variables (such as `SMATCHET_TRACKER_TOKEN`), keeps its settings in a private temporary folder, and deletes that folder at the end.

```bash
cmake --preset posix-core-check
cmake --build --preset posix-core-check --target SmatchetTrackerLiveWrites

export SMATCHET_LIVE_WRITES=1
read -rs SMATCHET_PLANE_LIVE_API_KEY && export SMATCHET_PLANE_LIVE_API_KEY
export SMATCHET_PLANE_LIVE_WORKSPACE=<workspace-slug> SMATCHET_PLANE_LIVE_PROJECT_ID=<project-uuid>
read -rs SMATCHET_LINEAR_LIVE_API_KEY && export SMATCHET_LINEAR_LIVE_API_KEY
export SMATCHET_LINEAR_LIVE_TEAM_KEY=<ENG>
read -rs SMATCHET_GITHUB_LIVE_PAT && export SMATCHET_GITHUB_LIVE_PAT
export SMATCHET_GITHUB_LIVE_OWNER=<login> SMATCHET_GITHUB_LIVE_REPO=<repo> SMATCHET_GITHUB_LIVE_PROJECT_NUMBER=<n>

build/posix-core-check/SmatchetTrackerLiveWrites
```

`SMATCHET_{PLANE,LINEAR,GITHUB}_LIVE_BASE_URL` point it at a self-hosted server. A Plane server
without custom fields fails "Plane field list" with `Custom fields: HTTP 404`; the other checks still count. Exit code 0: every check that ran
passed. 1: a check failed. 2: refused to start, or no key was set. Without `SMATCHET_LIVE_WRITES=1` it prints `[SKIP]` and exits 0.

## What it checks

- Every writable field of the tracker's own field list: write a value, read the issue again, compare the text.
- Plane and Linear uploads: the requests themselves, because the clients cannot upload yet (slices S10 and S11 of
  `docs/plans/active/tracker-parity.md`). When they can, call the clients here instead.
- Plane: people search.
- Linear: the view query that filters by issue number, which Markdown form becomes a mention, people search, and a
  mention posted and read back through the client.
- GitHub: people search, a mention posted through the client, and the fields of the Projects board.
