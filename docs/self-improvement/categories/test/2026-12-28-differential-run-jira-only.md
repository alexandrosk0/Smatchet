# The differential run compares the Jira client only, and three more declared limits

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-28
- **Status**: open
- **Last-reviewed**: 2026-12-28

## What happened

Release gate R5 ([plan](../../../plans/shipped/release-gate-r5-differential.md)) drives the previous release and the candidate with one script and compares what they answer, send, store and draw. It says in its report, its workflow header and `scripts/publish/INSTALLER_SMOKE_TEST.md` what it leaves out. Each item below is a regression the gate cannot see today:

1. **GitHub, Linear and Plane.** The tracker is `scripts/publish/lib/differential_jira.py`, a recording stand-in for Jira. All four clients accept a loopback base URL per source in 0.6.9, 0.7.0 and the current tree, but no stand-in exists for the other three, so a change in what those clients send or store is not compared.
2. **Read requests are compared as a set.** A read sent twice and not once is counted in the report and does not fail; only a read that one build alone sends, or one sent at least three times and five requests more often, does.
3. **Answers that are timings are compared by shape** (keys and JSON types), and the prose that describes a command is not compared.
4. **Not driven at all:** the scenarios that write no image (listed and compared by name), the `imgui.*` draw calls and `ai.*` bindings of the Lua API, the commands `differential-run.py coverage` lists as excluded (update check, attachment preview, speech, AI provider), and every guard for a local user (the builds run with `--ephemeral`).
5. **No fixed clock in the product.** The `run-clock` rule replaces a time that falls inside the run. A build that wrote a wrong time that still falls inside the run would compare equal.

## Proposed change

A recording stand-in for one more tracker at a time, GitHub first (its REST shapes are already frozen in `tests/contracts/`), each added to the script as a second set of sessions. A `SMATCHET_FAKE_NOW` test hook in the product would retire the `run-clock` rule; that is a product change and needs its own plan.
