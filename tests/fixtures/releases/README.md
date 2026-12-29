# Release fixture sets

Each directory here named after a release (`v0.7.0`) holds the user data that the **published build of that release** wrote: its config, cache database, views, panes and layout files. [`tests/Core/ReleaseFixturesCompat.test.cpp`](../../Core/ReleaseFixturesCompat.test.cpp) opens every set with the current code (the cache database, config, views and panes are read; `imgui.ini` is only checksummed, and a set holding a file the test has no reader for fails), so a change that can no longer read what a released build left on a user's disk fails a unit test instead of a user's upgrade. This is release gate R4 of [`docs/audits/TESTING_INFRA_AUDIT.md`](../../../docs/audits/TESTING_INFRA_AUDIT.md) (§ 6.3, finding 17).

Sets are kept forever. A set is never edited, regenerated or deleted: it is the record of what that release wrote.

## Rules

1. **A set is written by the released binary.** Never by current code writing an old format, never by hand. A file that did not come out of `capture-release-fixtures.py capture` does not belong in a set.
2. **A captured file is never changed**, not even to remove something. If a capture holds machine or account data, the capture fails and the cause is fixed (a scratch path that names nobody, an input without the data); the file is not rewritten.
3. **No private data.** The tracker data is the synthetic [`_capture-input/linear-backend.json`](_capture-input/linear-backend.json), served by the Linear fixture backend that ships in release builds. No tracker account, token, user name or machine path is involved, and the capture scans for them. The scan is a backstop, not proof: it skips machine and account values shorter than five characters and knows a fixed list of token shapes, so read a new set's files before committing them.
4. **Every set is listed in [`index.json`](index.json).** The test and `verify` both fail when a directory is not in the index, or an index entry has no directory.

## Layout

```text
tests/fixtures/releases/
  index.json                      {"schema": 1, "sets": ["v0.6.9", "v0.7.0"]}
  _capture-input/
    linear-backend.json           the issues every capture loads (synthetic)
  v0.7.0/
    manifest.json                 how the set was made, and what it must hold
    smatchet_config.json          as written by Smatchet v0.7.0
    Smatchet_LocalCache.sqlite    "
    smatchet_views.json           "
    smatchet_panes.json           "
    imgui.ini                     "
```

A set holds only the files the build wrote; `manifest.json` § `files` is the list for that set. The Linear fixture backend publishes no field catalog, so v0.6.9 and v0.7.0 have no `smatchet_field_catalog_cache.json`. Both builds put the cache database in their working directory, not the user-data directory; `files[].found_in` records that.

Three things in a set do not come from the build alone. The manifest records the first; the other two are visible only in the captured config:

- **The seed config** (`captured.seed_config`, `{"read_only_mode": false}`). A profile with no config file is read-only and refuses a queued create, so the capture starts from the one setting a configured user has turned off. The build rewrites the file with all of its own keys when a setting is saved.
- **Scratch paths.** The builds save default paths into the config (v0.6.9 its script files and the global `agents.md`, v0.7.0 only the latter). The capture gives the build a profile inside its work directory, so those paths read `C:/smatchet-fixture/work-vX.Y.Z/...` and name no account.
- **Environment.** The capture names the tracker (`SMATCHET_TRACKER_TYPE=Linear`; a new profile defaults to another one), which the build saved as `tracker_type`, and the renderer (`dx12`, the software adapter a hosted runner has).

`manifest.json`:

| Key | Meaning |
|---|---|
| `schema` | Manifest format, `1`. |
| `version` | The release tag; equals the directory name. |
| `asset` | The published file the build came from: name, SHA-256, size, and `source`: the download URL, or `local-zip` for the zip a release run captured before it was published. |
| `captured` | When, by what (the workflow run URL), on which runner image, with which input (path and SHA-256) and which seed config. |
| `steps` | Every command sent to the build, with its arguments and whether it succeeded. |
| `files` | Each captured file: name, size, SHA-256, and where the build had put it. |
| `not_kept` | What else the build left in its user-data directory (lock files, the audit log) and the set does not hold. |
| `reported` | What the build itself answered: its version, the tickets it listed, its views. |
| `expect` | What the test must find, read from the captured database and config: the tickets (backend key, id, summary), the queued creates (live and dead), per-table row counts, `user_version`, `layout_schema_version`. |

## How a set is captured

`scripts/publish/capture-release-fixtures.py capture --version vX.Y.Z` runs on Windows, because a release is a Windows build:

1. downloads `Smatchet-vX.Y.Z-windows-portable.zip` from the published GitHub release and records its SHA-256;
2. starts that `Smatchet.exe` hidden (`--ephemeral --mcp-port N`, the way the build's own `cmd --spawn` starts an instance) with a `SMATCHET_USER_DATA` directory that holds only the seed config, a profile (`USERPROFILE`, `LOCALAPPDATA`, `APPDATA`) inside the work directory, and the capture input as its Linear fixture;
3. sends it commands through its local command endpoint: waits until it lists the input's issues (the sync wrote them to the cache), creates a view, changes a setting (`logMinLevel` to `debug`), queues an issue create offline, then `app.quit`;
4. requires a clean exit, copies the files, checks them (the tickets and a queued create are in the database, the set is under 2 MiB, no machine or credential data), and writes the manifest.

A Linux machine cannot do step 2, so the capture runs on a Windows runner: in the release run itself (below), or for a release that is already public in [`.github/workflows/release-fixtures-capture.yml`](../../../.github/workflows/release-fixtures-capture.yml), which uploads the sets as the artifact `release-fixtures-<run id>`.

## Adding the set for a new release

The release workflow captures it. Its job `capture-fixtures` runs the capture on the zip that run built, before anything is public, so a build whose data cannot be captured stays a draft. The same capture runs on every develop commit (`windows-x64-installer` in `build-and-test.yml`), where a command that changed shows first. After the release is public, `store-fixtures` pushes the set and its `index.json` entry to the branch `release-fixtures/vX.Y.Z`. **Open the pull request from the link in the run summary, read the files once (rule 3), and merge it.** The next release is refused until then.

By hand, when that branch is missing:

1. Run the workflow for the new tag: **Actions → Release fixtures capture → Run workflow**, `versions` = `vX.Y.Z`.
2. Download the artifact, then `python3 scripts/publish/capture-release-fixtures.py add --root tests/fixtures/releases --from <the artifact's directory> --version vX.Y.Z`. It checks the set, copies it unchanged and adds it to `index.json`.
3. Run the unit tests.
4. Commit with the workflow run URL in the message.

The two sets here were captured by workflow run [51953414497](https://github.com/alexandrosk0/Smatchet/actions/runs/51953414497); each manifest's `captured.by` names its run.

## When the test fails

- **A set no longer opens, or a row is missing after the open.** The current code lost the ability to read data a release wrote. Fix the code. Do not touch the set.
- **A set is on disk but not in the index (or the reverse).** Finish the "adding" steps above.
- **A file differs from its manifest.** Something edited a captured file. Restore it from git.
- **A new release's capture fails.** The capture drives the build through commands that release must still have. Read the step that failed in the job log; change the script, never the set.
