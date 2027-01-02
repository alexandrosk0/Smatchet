# Installer Smoke Test

This guide documents the Windows installer smoke test used for Smatchet release validation and provides the exact scripts to run it repeatably.

## What the smoke test covers

- release assets exist
- portable Windows ZIP contains the expected standalone exe
- Windows version metadata is readable from the packaged exe
- the portable, the light and the installed exe load the DLLs they are linked with from System32 only
  (`check-dll-search.py`)
- installer runs silently
- installed `Smatchet.exe` exists and launches
- uninstall registration is created
- installed uninstaller exists
- the install directory is removed on uninstall, except the Lua scripts the user can edit
  (`upgrade-matrix.py` checks the same after an upgrade from each published release)
- a reinstall keeps an edited Lua script
- user data is written under `%LocalAppData%\Smatchet`
- Unreal plugin ZIP contains synced plugin version metadata
- Fab submission bundle contains synced version metadata
- each package's file list against the previous release (see "Package contents")
- with `--launch-packages`: the portable and the light app each start and answer a command
- with `--require-valid-signatures`: every exe and the installer carry a valid signature

`.github/workflows/release.yml` runs all of this on the signed packages before a release becomes
public, and the "Windows x64 installer smoke" lane of `build-and-test.yml` runs it on every
`develop` commit, without the checks of the light app, both through
`scripts/publish/verify-shipped-binaries.sh`.

Upgrading from a published release is a separate check: `scripts/publish/upgrade-matrix.py`
installs each of the newest published releases, creates data with that build, installs the new
installer over it and checks the data, the offline queue (two creates and a field edit, each sent once)
and the layout, then uninstalls, and does one downgrade and, per release, two ways back and forward
again: one after the new build delivered the queue, one with changes queued in the old build. It
installs per-user and uses the real `%LocalAppData%\Smatchet`, so it runs only on a throwaway
machine and refuses to start without `--disposable-machine`. The release workflow runs it as
`verify-upgrade`, the installer lane runs it on every `develop` commit, and the workflow
"Release upgrade matrix" runs it with the newest published installer as the candidate when the script changes
(`SIGNING.md`, "What a release run checks").

Whether the new build behaves like the previous release is a third check:
`scripts/publish/differential-run.py` installs the previous release and the candidate one after
the other, sends both the same steps and compares what they answer, send, store and draw. See
"Differential run" below. It wipes the same per-user directories, and it too refuses to start
without `--disposable-machine`.

## Differential run

```bash
python scripts/publish/differential-run.py run --candidate-installer <setup.exe> --repo <owner/name> \
  --work <empty dir> --approved scripts/publish/differential-approved.json --disposable-machine
```

The steps come from the candidate's own command list, expanded by
`scripts/publish/lib/differential_script.py`: each command is sent for real, as a dry run, or
without its confirmation (a destructive command that must not run), or is excluded with a reason.
The same file holds the JSON-RPC calls, the command-line runs, the Lua snippets (one call for
each binding) and the screenshot scenarios. A command the candidate lists that the file does not
classify ends the run; `differential-run.py coverage` checks the file against the frozen surfaces
in `tests/contracts/`.

Six streams are compared, each difference at the smallest unit that can be named:

| Stream | What it holds |
|---|---|
| `surface` | the command list with parameters, the tool schemas, the Lua globals, the scenario names |
| `answers` | every step's answer, member by member; exit code, stdout and stderr of the command-line runs; each session's exit code |
| `requests` | what the build sent to the tracker stand-in: the writes in order with body and headers, the reads as a set |
| `database` | the cache after each session: where it is, its format number, its schema, every row |
| `files` | the settings and layout files after each session, and the names of every file in the user data |
| `images` | seven screenshot scenarios, each drawn twice by each build |

These rules make two runs comparable, and nothing else is left out: times that fall inside the run
itself, the build's own version, the value of a credential setting (whether it is encrypted is
kept), three columns of the queue tables that move with each replay tick, the order in which two
threads wrote to the audit log (each source's own order is compared, a change of order between
the two is not seen), a second read of the GitHub field catalog (a build that has one stored reads
it again at start or not; many repeats still show, and the first GitHub session, which has none,
is compared), the permission rows the build saves for a new issue of GitHub, Plane or Linear (it makes one only if it
draws the issue before the next sync), the tracker key a row
is filed under as the row's identity (it is still compared as a value), the port and the log
path in two `[spawn]` lines of the command-line client (every line stays, a warning included),
the commit, build time and branch that the build's own `app.version` reports (the branch only as
`git.branch`, and not when it reads `unknown` or `(detached)`; the report prints both branches, because a draft build is
stamped with its branch and the release build of the same commit with its tag), and a process
id, a clock time or a memory address inside a name (`Smatchet-<pid>.log`,
`perf-snapshot-<time>.json`, `sol.gc@<address>`; how many there were stays in the name, except
for the logs, whose number is printed: Windows may give two processes one id). The three
ports a run picked (the tracker stand-in's, the build's endpoint's, the command-line client's) read
`127.0.0.1:<tracker port>`, `<endpoint port>` and `<cli port>`, in a value, a key and a row's identity
(each run picks free ports, so the number would make an approved entry of one run match nothing in the
next); any other port stays, so a build that uses a wrong one differs. The hash of the run's API key, which
the current build stores with a Linear account and in the names of its caches, reads `<api key hash>` for the same reason, and only
if it is that key's hash. A Linear field catalog stored under that hash is left out (the build files it
there only when it arrives before Linear has said whose key it is); the one under the account is
compared. In "Failed to connect to ... after 3 ms" the number is replaced. The
compiler and CMake versions a build reports are compared by major and minor only (the runner
image moves by a patch between a draft run and the tag build; the report prints both). The
pretty-printed version answer is compared by its layout (indentation, line breaks, names); its
values must be the ones the one-line form printed in the same build, or the run fails. The surface stream also holds the
names of the files the installer put beside the program. Each rule is a function in `scripts/publish/lib/differential.py` with
a test for what it replaces and a test for what it must not hide
(`tests/bats/release_differential.bats`).

Images are compared build against build, never against a stored golden: a pixel counts as
different above 4 steps in any channel. Each build draws a scenario twice. Pixels that differ
between the OLD build's own two captures are left out; pixels that flicker in the candidate alone
count as a difference; a candidate whose own captures disagree in more than 0.5 % of the picture
fails the run for that scenario, and the other scenarios and streams are still compared. An OLD
build whose two captures disagree that much is drawn up to twice more, and the first two captures
that agree are compared; the report names them.

### The approved-changes file

`scripts/publish/differential-approved.json` names the previous release (`baseline`) and lists
one entry for each intended difference:

```json
{"where": ["surface", "commands", "view.export"], "from": "<absent>", "to": {"destructive": false},
 "kind": "intended", "why": "new command: export the active view", "ref": "#1234"}
```

- `where` is the path the run prints; `from` and `to` are the two values, exactly. An image
  entry has a `region` (left, top, right, bottom) and `pixels` in their place: the region must
  contain the changed pixels and be no more than 16 pixels wider on any side, and the number of
  changed pixels must be within a quarter of `pixels` (or within 8, and never by more than 200).
  The report lists where the pixels of an unapproved difference are, the largest place first, and which
  places lie outside the approved region. The entry itself checks the region and the number only.
  When the OLD build draws a scenario in more than one way from run to run (the report's notes
  say so), the entry may list the other measured differences in `other_draws`, each a `region`
  and `pixels`; any other difference is still unapproved.
  One whose pictures nobody has opened also says `"not_seen": true`, and the report prints
  `(not seen by anyone)` beside `DRAWN AS` whenever that measurement is the one that matched;
  the key is removed when someone has looked and written what the pictures show into `why`.
  A release run refuses a difference that matched such a draw; between two published releases
  it is accepted, because there it can hide nothing about a candidate.
- A difference that stays after later sessions is listed once, with those sessions; the entry
  repeats them in `also_in`. The same difference in one session more is another difference.
- `*` may stand for a row key or a list position only, never for a stream, a session, a file, a
  table, a member name or a read request, and such an entry must say with `count` how many differences it names.
- An entry that matches nothing fails the run, and so does one difference matched by two entries.
- `kind` is `intended`, `regression` or `old-build-defect`. A release run refuses `regression`:
  that kind exists for the pull-request lane, which compares two releases that are already
  published.
- `sometimes` is for a known defect that shows in some runs only (a race in a build that is
  already published). It holds the reason, and it lifts one check: the entry may match nothing.
  It does not widen the entry, which still names one place and one `from`/`to`. It is refused on
  an `intended` entry and with `*`. `old-build-defect` is the kind for the release run: the OLD
  build misbehaves in some runs; it must carry `sometimes`, and it is accepted in the answers
  only. When such an entry matches nothing, the two builds answered alike at its place, which is
  true both when the old build behaved and when the candidate has the defect too. So the run
  reads the candidate's answer there: it must be the entry's `to`, or the run fails ("both builds
  have the defect, or the entry is stale"); an entry whose place is not in the candidate's
  answers at all (no such step, nothing above its last name) fails too. Two limits: an entry
  whose `to` is `<absent>` and whose last name is misspelt reads as "gone" and is not caught,
  and a defect of the old build that shows in some runs only in the database, the files, the
  requests or the surface cannot be approved in a release run. Between two published releases the candidate may
  have the same defect: then the file also holds the reverse entry as a `regression` with
  `sometimes`, and the candidate may answer with either value (a release run refuses that
  entry, so a release cannot pass this way). Every run prints each `sometimes` entry with
  `matched` or `matched nothing` and, for an `old-build-defect` entry, which of the cases it
  was; the job summary counts them. The entries for one defect are checked one by one: a mix
  the defect cannot produce (one of its places changed and the others not) is not refused when
  each place alone is approved.
  An ordinary entry at the same place and with the same `to` (or inside an element the
  `sometimes` entry's `to` holds whole, with the same value there; a list inside that element
  is not followed, a `*` entry is never excused this way, and the entry's `from` is not checked
  in such a run, so an entry for a member neither build ever had lives until the next run in
  which the old build behaves) is not stale in a run where the
  `sometimes` entry matched instead (an intended change on top of such a defect shows as one of
  two differences). A publishing run must be given the version, the commit and the ref.
  They belong to one pair of releases: when the next release becomes the old build, each is
  justified again or left out, never carried over.

Known for the first release file (candidate against v0.7.0): v0.7.0 loses the History and
Comments fields from `fields.list_available` in some runs, on Jira and on Linear (#3482, fixed on
develop; v0.6.9 has the same race). Each form of its answer has its own `old-build-defect` entry
with `sometimes`: nine in all, for `history`, `comments`, `total` and the order of the fields.

What the run is told about the candidate is asserted, not compared, and no entry can approve it
away: the version (`--candidate-version`), the commit it was built from (`--candidate-commit`,
the commit `release.yml` proved) and, in a publishing run, the ref (`--candidate-ref`, the tag).
- `ref` is the pull request that made the change, or the issue that tracks it.

The run writes `proposed-entries.json` with an entry for each difference no entry names;
`kind`, `why` and `ref` are left empty for a person to fill in. A draft run whose two builds were
driven also prints those entries into its log, packed, between `PROPOSED ENTRIES` and `PROPOSED END`
(the log cuts a printed value at 200 characters and an entry needs the whole one);
`differential-run.py proposed --log <saved log> --out <file>`
reads them back, and writes nothing unless the block is whole and has its stated checksum. A list that packs
to more than 3 MiB is not printed, and the log says so.

A change that causes many differences needs its reason written once. `differential-rules.json` holds
one rule per change: `name`, `kind`, `ref`, `why`, and `match`, a pattern over the line the report
prints, in which a long value is cut. The first rule that matches decides:

```bash
python3 scripts/publish/differential-run.py annotate --log job.log \
  --rules scripts/publish/differential-rules.json \
  --previous scripts/publish/differential-approved.json --out approved.json
```

- `--previous` is the list to add to, because a draft run proposes only what that list does not approve
  yet. An entry of it is dropped, and named, when the run shows its place differently or a `hold` rule
  matches it. A `sometimes` entry stays beside another value at its place. An entry that matches
  nothing any more is named by the run itself and is removed by hand.
- A rule only supplies the words. When something is new, the command lists every new entry under its
  rule and writes nothing. Read each line and ask whether the rule's reason explains it: a pattern also
  fits changes it was not written for. `CHANGED` marks a place that was approved with another value,
  `GONE` a value that is gone or emptied, `SETTING` a setting that is newly on or changed. Under a line
  that cuts a value or shows only some lines of a text stands the first place where the two sides part;
  the whole values, and a long value that is new or gone, are in the proposed entries (`proposed --log`). Then run it again with
  `--read <checksum>`; the checksum fits only that listing. With nothing new it writes at once.
- A difference that no rule matches, or that a rule of kind `hold` matches (a change that waits for the
  owner's answer), gets no entry and the command fails (exit 1).

After a release is published, set `baseline` to its tag in both files and empty both lists, as for
the package contents.

### What it does not cover

- **The pull-request lane can fail on a draw of v0.6.9 that was not measured yet.** v0.6.9 draws
  several scenarios in more than one way from run to run. A red lane with an unapproved
  `images / ... / pixels` line means "measure it and add it to `other_draws`", not that the
  harness is broken. From v0.7.0 on the captures are the same each time.
- **An old build that draws a scenario in more than one way.** The pair that agrees is compared,
  and it may be the old build's wrong draw: a candidate that always draws what the old build drew
  wrongly some of the time shows no difference, only the note. `other_draws` in an image entry
  is not tied to that note either. Releases from v0.7.0 on draw the scenarios the same way each
  time.
- **The draft run in the installer lane** compares with the `baseline` of
  `differential-approved.json` and does not check that it is the newest release; the deciding
  run in `release.yml` does (`--expect-latest`).
- **A request body the stand-in could not read to its end** is recorded without the body and is
  not yet a failure of its own.
- **The ticket-change monitor.** It is switched off in the run's settings: it polls the tracker
  on a timer of its own, so what it sends depends on how long a session took.
- **Which ref a build was made from, and how many logs it wrote**, are printed and not compared.
  In `release.yml` the candidate's commit is asserted; in the draft lane and the pull-request
  lane a wrong but well-formed 40-digit commit shows no difference.
- **A setting whose name ends in `token`, `pat`, `secret`, `password` or `api_key`** has its
  value replaced even when it is not a credential (a `next_page_token`); only whether it is
  empty is compared.
- **GitHub, Plane and Linear are compared in part.** The trackers are stand-ins on `127.0.0.1`. For these
  three the sessions cover the tracker client (reads, writes, an offline queue and its replay), each on a
  profile of its own; the interface, the command line and the pictures run with Jira.
- **The stand-ins accept more than the trackers do.** The Plane one takes a state by its name, where Plane
  wants an id: v0.7.0 sends the name. The Linear one takes any state, label or person id. The write is
  recorded and compared either way.
- **A fault in reading a Plane assignee can stay hidden.** The stand-in sends the name twice, as
  `assignee_details` (the only place v0.6.9 and v0.7.0 read it) and as the expanded user, which some Plane
  servers send alone. A build that no longer reads the second one shows no difference.
- **The screenshots are as large as the runner's desktop allows.** The scenarios ask for a
  1920x1009 window; on a smaller desktop both builds are clipped alike and what lies outside is
  not compared. The report prints the size drawn.
- **A screenshot depends on what the app drew before it.** Characters enter the font texture in the order they
  are first drawn, and their place there changes how their edges are rounded. The screenshots therefore run with a
  fixed token, not the run's own: the token field in Preferences is drawn first.
- **A request without the run's credential fails the run.** Both builds get a token made for that run.
  A request without it came from another program on the machine, or from a build that lost its token. It
  is reported as a problem of the run, not as a difference, and is not in the record. The app also fetches
  priority icons without a credential, so an issue of the Jira stand-in must not have a priority.
- **The `updated` time of a stand-in issue moves on by a second with each edit and comment the build itself
  sends.** Nobody else writes, so nothing here shows how a build reacts to an issue that someone else changed.
- **A build that does not behave the same from run to run** shows a difference by chance. `run --repeat-candidate`
  (the draft run uses it) drives the candidate a second time, holds back the first answer to a search in each
  replay session, and lists every place where the two records differ: as a failure, or with `--draft` as a
  warning. One more run finds a race that shows often, not every race; the pictures are left out.
- **Requests to other hosts are not seen.** Only what a build sends to the stand-in is recorded.
  Both builds run with the update check off and no AI provider configured.
- **Some files are named, not read**: logs, images, crash dumps, and everything under `perf/`,
  `screenshots/`, `bug_reports/`, `logs/` and `crashes/` in the user-data directory. Lock files,
  `instance.json`, rotated logs and SQLite's journal files are not even named: whether they are
  there when the build has quit is timing.
- **The old build is not held to the script's expected outcomes.** A step it answers differently
  is a difference and a note. A step it does not answer at all, or a session it does not end
  cleanly, fails the run.
- **Steps for a command only the candidate has** run in a session of their own, after everything
  that is compared. Their outcome is checked and what they wrote to the tracker is printed, but
  there is no old answer to compare with.
- **Read requests are a set.** How often a build repeats a read depends on timing; a read that
  only one build sends is a difference, and so is one sent three times more often, but a small
  change in a count is only reported as a number.
- **Timing answers are compared by shape.** For `perf.*`, thread dumps and the like, the keys and
  types are compared and the values are not.
- **The words that describe a command** (summary, description, help text) are not compared.
- **Guards for a local user are off.** The builds run with `--ephemeral`, as every scripted run does.
- **Scenarios that write no image are listed, not run**, and the `imgui.*` and `ai.*` Lua
  bindings are compared by name only.
- **The Lua globals are the ones a script can list or that the gate asks for by name.** A sandbox
  offers what it allows (`error`, `pairs`, `print`, ...) through a lookup that `pairs` does not
  list, and holds `false` for what it blocks. So the listing also asks for every global of
  `tests/contracts/lua-api.snap` and Lua's own by name, and prints such a name's type with
  `(by lookup, not listed)`; the type is always the one a script gets by that name. Listed and reachable are two facts, and a function that moves from
  one to the other is a difference of its own, not a removal. A global outside that list that is
  reachable by lookup only is not seen. The listing ends at the length the build states with it.
- **The audit file is compared kind by kind, one writer after the other.** The lines of an
  append-only `.jsonl` file are first grouped by their `source` (the order between two writers
  is timing and is not compared); within that list each line is found as `<action>.<phase>#<n>`,
  the n-th line of its kind. A line of a kind the other build never writes is one difference and
  moves nothing; a line more of a kind both write, from any writer before the last of that kind,
  still moves the later lines of that kind. The order of the lines both builds wrote is compared
  within the grouped list.
- **Key bindings are found by command and arguments**, as the product tells them apart, so a
  binding added in the middle is one difference. A table that holds the same pair twice is
  compared by position.
- **After the replay the script waits for the result**, each wait bounded: the two creates at the
  tracker and the queue empty (a failure otherwise), then a build that has sent nothing for three
  seconds (a failure when that does not come within 60). The session then sends a sync of its own
  before it lists anything: a build from before the read-back (#3511) shows the new issues without
  status and fields until the next sync, and the one at start may have come before the queue
  delivered them. That a build reads them back with no sync asked for is therefore not compared.
- **Two commands are driven to their refusal only.** `view.save_active` and `view.save_as_new`
  act on a query typed into the grid and not saved yet, and no command types one. The step must
  be refused with that reason and no other, and every report prints both as `REFUSAL ONLY` (or as
  not in the candidate, for a build older than the commands): the saving path is compared by no
  release gate. `differential-report.json` holds both lists as `refusal_only` and `drawn_as`.
- **Commands that are never sent** (they leave the machine, need a microphone or an AI provider)
  are listed with their reason by `differential-run.py coverage`.

## Scripts

- `scripts/publish/test-windows-version-info.py`
- `scripts/publish/test-installer-smoke.sh`
- `scripts/publish/test-release-smoke.sh`
- `scripts/publish/verify-shipped-binaries.sh` (the two above, plus the command-line probes,
  scenarios and screenshots against the shipped exe on DX12)
- `scripts/publish/package-contents.py` (file lists and their comparison)
- `scripts/publish/upgrade-matrix.py` (upgrade from each published release, uninstall, one downgrade, back to each release and forward again, and an upgrade with a queue for Linear)
- `scripts/publish/differential-run.py` (the previous release and the candidate driven by one script and compared)

## Prerequisites

- Windows
- Git Bash (ships with Git for Windows) and Python 3
- a built release bundle from `scripts/publish/release-github.sh`
- if you want signature checks:
  - signed installer and app payload
  - a certificate chain trusted by the machine, or accept that a temporary/self-signed cert will report as present but untrusted

## Typical workflow

Build a release bundle first:

```bash
bash scripts/publish/release-github.sh --allow-dirty
```

Then run the full release smoke test:

```bash
bash scripts/publish/test-release-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7
```

If you also want Authenticode checks:

```bash
bash scripts/publish/test-release-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7 --check-installer-signatures
```

## Individual checks

Validate one exe's Windows version resource:

```bash
python scripts/publish/test-windows-version-info.py build/ninja-publish-msvc/Smatchet.exe --expected-version 0.6.7
```

Run just the installer smoke test:

```bash
bash scripts/publish/test-installer-smoke.sh --release-dir out/releases/v0.6.7-local-20260510-152130 --expected-version 0.6.7
```

Or point directly at an installer:

```bash
bash scripts/publish/test-installer-smoke.sh --installer-path out/releases/v0.6.7-local-20260510-152130/assets/Smatchet-v0.6.7-local-20260510-152130-windows-setup.exe --expected-version 0.6.7
```

## Important options

- `--clear-user-data-before-install`
  - deletes `%LocalAppData%\Smatchet` before the test so the run starts from a clean user-data state
- `--keep-user-data-after-test`
  - leaves `%LocalAppData%\Smatchet` behind for inspection after the run
- `--check-installer-signatures` (`--check-signatures` on `test-installer-smoke.sh`)
  - checks signatures on the installer, installed app exe, and installed uninstaller
- `--require-valid-signatures`
  - fails unless each of those signatures (and the portable exes) is valid; what a signed release uses
- `--previous-release-dir <dir> --previous-tag <tag>` (`--previous-installer-path` on `test-installer-smoke.sh`)
  - compares each package's file list with that release's
- `--launch-packages`
  - starts the portable and the light app once each
- `--skip-unreal`, `--skip-fab-bundle`, `--skip-source-zip`, `--skip-light-standalone`
  - for a bundle that was built without that package

## Package contents

v0.7.0 shipped without its Lua scripts, its third-party notices and its icon font. Nothing looked
at what was inside the packages, so nothing noticed. Now each package's file list is compared
with the same package of the previous release:

- the portable zip and the light portable zip, read straight from the zips;
- the installer, by installing the previous release, listing the files, uninstalling, then
  installing the candidate and listing again.

A file that appeared or disappeared fails the check unless
`scripts/publish/package-contents-approved.txt` lists it:

```text
baseline: v0.7.0

portable + Scripts/Automation.lua
installer - OldHelper.dll
```

`baseline:` is the release the lists are compared with. Each other line is
`<portable|light|installer> <+|-> <path>`: a file that is meant to be new (`+`) or gone (`-`)
in that package since the baseline. The rules:

- An entry that does not match a real difference fails too, so the file cannot collect stale
  approvals.
- The change to this file is the reviewed way through for an intended change: it sits in the same
  pull request as the packaging change, where a reviewer sees it.
- `release.yml` refuses to publish unless `baseline:` is the latest published release. After a
  release is published, set `baseline:` to its tag and delete the entries.

To see a package's list or run the comparison by hand:

```bash
python scripts/publish/package-contents.py list out/releases/<tag>/assets/Smatchet-<tag>-windows-portable.zip
python scripts/publish/package-contents.py fetch --repo alexandrosk0/Smatchet --tag v0.7.0 --dest out/previous
python scripts/publish/package-contents.py compare --package portable \
  --candidate out/releases/<tag>/assets/Smatchet-<tag>-windows-portable.zip \
  --previous out/previous/Smatchet-v0.7.0-windows-portable.zip --previous-tag v0.7.0
```

## Lua scripts and the uninstaller

The uninstaller leaves every `Scripts\*.lua`, edited or not, whichever release installed it. It keeps
the scripts open while it runs, so they are never moved and an interrupted uninstall loses none.
If another program holds a script so that it cannot be opened, the uninstall stops with an error
before it removes anything: close that program, or move the file to
another folder, and uninstall again. After an upgrade from 0.6.9 or
older an interactive uninstall ends with "Some elements could not be removed": those are the scripts.

## Expected results

Success returns JSON that includes:

- release directory
- portable exe version info
- installed exe version info
- plugin version
- Fab submission version
- user-data files observed after launch/uninstall

The scripts exit non-zero immediately on hard failures such as:

- missing assets
- unreadable Windows version info
- missing installed exe
- missing uninstall entry
- install directory still present after uninstall
- version mismatch between expected and packaged artifacts

## Notes

- `test-installer-smoke.sh` uses silent install and uninstall switches:
  - `/VERYSILENT`
  - `/SUPPRESSMSGBOXES`
  - `/NORESTART`
- user data is expected to remain after uninstall unless you remove it explicitly
- signature checks verify signature presence and report status; a self-signed cert will still show as untrusted
