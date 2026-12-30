# The differential run does not compare the Linear and Plane clients, and five more declared limits

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-30 (GitHub is compared since then: `scripts/publish/lib/differential_github.py` and the `github-*` sessions)

## What happened

Release gate R5 ([plan](../../../plans/shipped/release-gate-r5-differential.md)) drives the previous release and the candidate with one script and compares what they answer, send, store and draw. It says in its report, its workflow header and `scripts/publish/INSTALLER_SMOKE_TEST.md` what it leaves out. Each item below is a regression the gate cannot see today:

1. **Linear and Plane.** The trackers are `scripts/publish/lib/differential_jira.py` and `differential_github.py`, recording stand-ins. The two other clients accept a loopback base URL per source in 0.6.9, 0.7.0 and the current tree, but no stand-in exists for them, so a change in what they send or store is not compared.
2. **Read requests are compared as a set.** A read sent twice and not once is counted in the report and does not fail; only a read that one build alone sends, or one sent at least three times and five requests more often, does.
3. **Answers that are timings are compared by shape** (keys and JSON types), and the prose that describes a command is not compared.
4. **Not driven at all:** the scenarios that write no image (listed and compared by name), the `imgui.*` draw calls and `ai.*` bindings of the Lua API, the commands `differential-run.py coverage` lists as excluded (update check, attachment preview, speech, AI provider, and `fields.refresh_catalog` until the previous release holds #2375), and every guard for a local user (the builds run with `--ephemeral`).
5. **No fixed clock in the product.** The `run-clock` rule replaces a time that falls inside the run. A build that wrote a wrong time that still falls inside the run would compare equal.
6. **An edited issue keeps its `updated` time** (added 2026-12-30). The stand-ins answer with one fixed time, before and after an edit. A build that syncs by "what changed" sees the edited row as unchanged, so a change in how the clients use that time is not compared. A time that moves on by a second with each accepted write would show it, and would be the same for both builds.

## Proposed change

A recording stand-in for one more tracker at a time (their requests are already frozen in `tests/contracts/`), each a subclass of `RecordingTracker` with a set of sessions like `GITHUB_SESSIONS`. A `SMATCHET_FAKE_NOW` test hook in the product would retire the `run-clock` rule; that is a product change and needs its own plan.

**Compare one build with itself (added 2026-12-29).** Driving the GitHub sessions of one Linux build 21 times showed three races in the sessions and two in what is compared, none of which the stub-driven tests can show. Nothing in the repository repeats that: a `--self` mode that drives the candidate twice and requires zero differences would catch the next one before it reads as a regression. It should also hold back the first search answer of a replay session, because a race of about one run in ten passes a dozen plain runs. The Jira `replay` session had the same race (a Windows run on 2026-12-29 showed it); it now syncs before it lists, as the GitHub one does. Until then a step's expected outcome is also held against the real previous release only in the Windows lane.
