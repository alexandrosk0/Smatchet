# Agent self-improvement — security

> Format / categories / workflow / priority / triage: see
> [`../AGENT_SELF_IMPROVEMENT.md`](../../../agent-layer/docs/self-improvement/AGENT_SELF_IMPROVEMENT.md) (index + spec).
> Sibling categories: bug · process · tooling · infra · test · security · external-blockers · applied.
> Live entries only. `applied` entries archive immediately to `applied.md`.

<!-- Latest first. Append new entries at the top. -->

<!-- ===========================================================================
     2026-06-13 — deep security audit of all targets + configurations.
     Full report: docs/security/SECURITY_AUDIT_2026-06-13.md
     Two adversarially-verified fleets (11-lane deep-audit + 5-lane re-run).
     Post-verify: 0 CRITICAL · 5 HIGH · ~14 MEDIUM · ~16 LOW · 7 INFO.
     Severity-upgrade flags recorded inline on E2 (→P2), E5 (→P1, superseded
     by the AgentsMdLoader entry below), E6 (re-confirmed HIGH).
     =========================================================================== -->

<!-- ===========================================================================
     2026-06-14 — AUDIT REMEDIATION CAMPAIGN DISPOSITION (single source of truth).
     The 2026-06-13 audit was worked end-to-end. Per-finding outcome below; the
     individual entries further down may still read "Status: open" where a fix
     PR updated only one of the synthesis/re-run DUPLICATE entries — THIS block is
     authoritative. (CodeRabbit / the agents also confirmed 3 audit false
     positives: P4Annotate QuoteWinArgWide line-cite stale; model checksum already
     SHA-256-enforced; MCP thread pool already bounded at 8.)

     FIXED (merged or in-flight PRs):
       H1 AgentsMd path-containment + hard-link guard ......... #1210 (merged)
       H3 JQL AccountId + E1 issue-key (shared escape) ........ #1211 (merged)
       H4/E2 tracker redirect auth-strip ..................... #1212 (merged)
       H5 ai.prompt rate-limit + consent ..................... #1221 (merged)
       ADF unbounded recursion (walkers) .................... #1220 (merged)
       ADF dump-fallback DoS (walkers' sibling, ASan crash) .. #1237
       #6 P4vLaunch QuoteWinArgWide arg-injection ............ #1222 (merged)
       #4 MCP Host/Origin DNS-rebind ........................ #1228 (merged)
       #10 OfflineQueue draft audit redaction ............... #1226 (merged)
       #9 stb decode pre-allocation dimension cap ........... #1225 (merged)
       #11 AI-client redirect auth-strip + #12 tracker error-body redaction #1232 (merged)
       log-redaction gaps (Logger sink / CRLF-ANSI / 36-char UUID) #1230
       #14 SSRF IP-encoding denylist (decimal/octal/hex/IPv6) #1229 (merged)
       #15/#19/#16 subprocess env-scrub / spawn-log race / p4 PATH #1233 (merged)
       #20 MCP SSE bound + Whisper download host-pin/size-cap + http→https #1235
       (gate-fix) CallstackParser ReDoS-sentinel ASan budget . #1215 (merged)

     ACCEPTED — per threat model §1 (same-user code is inside the trust boundary;
     these are LOW/INFO precisely because of that, and coding them adds little on
     a single-user local-first desktop app):
       DPAPI user-scope no-added-entropy (#24); DPAPI plaintext-fallback uniqueness;
       db_path "unsanitised" (the user's own %APPDATA%); SQLite local cache at-rest
       unencrypted; p4/p4vc PATH residual (partially hardened by #1233); legacy
       AiBaseUrl grandfather (cloud-metadata still blocked); attachment-proxy
       user:pass@ userinfo; gradle-wrapper-jar sha (mobile pre-release, tracked).

     DEFERRED — tracked, not coded this campaign (low-value-local or larger scope):
       Crash-handler minidump may include process memory (#17 — minidump scrubbing
       is complex + low-value local); Standalone DLL-search-path full harden (#18);
       MCP attachment-proxy SSRF (#5 — already HTTPS-only + host-allow-listed +
       redirects-disabled; confirm-only, minimal residual); Lua child-coroutine
       hook not inherited (sandbox-completeness; paste-and-run is local).

     STILL OPEN — needs action:
       * #13 Automation-worker hook → shutdown deadlock / UI-thread starvation
         (Pillar 2 MEDIUM) — 2 of 3 sub-parts LANDED (PR #1271): cooperative
         cancel (count-hook's pure abort policy observes automationWorkerShuttingDown_)
         + bounded shutdown join (automationWorkerExited_ atomic + automationJobCv_
         wait for kAutomationJoinWarnDeadline 5 s + LOG_WARN before join). RESIDUAL
         still-open slice: part 3 only — the blocking synchronous tracker call at
         JiraIssueMutation.cpp:206 (the UI-thread-starvation half) is DEFERRED to a
         Tracker-subsystem follow-up (cross-subsystem lift, not a clean Lua-host fix).
         The per-finding entry below keeps Status: open for that residual; see its
         Implementation note (2026-06-15) for detail.
       * #2/#3 base gate — RESOLVED 2026-06-14 (PR #1246 "source-aware
         destructive guard + close MCP/Lua confirm hole"). The trust-model call
         was MADE and shipped, not deferred: CommandRegistry now denies/require-
         confirms destructive commands from automation sources
         (CommandRegistry.cpp:302-307 — IsAutomationSource + RequiresExplicitConfirm),
         so MCP/Lua-sourced destructive ops no longer equal UI reach. The two
         per-finding rows below (CommandRegistry no-authz, MCP dispatch un-gated)
         are marked fixed. RESIDUAL still-open slice: only the Unreal-console embed
         entry-point (#24) — its ctx.Source must be tagged = UnrealConsole so the
         now-live gate fires for it (see the target-24 entry below).
       * The deeper-audit-playbook CANDIDATES (g_ui race, AiAssistant cancel race,
         FormatDateIfIso OOB, Plane/GitHub mapper hardening, JSON→Lua depth bound)
         are a SEPARATE deeper-audit track (not adversarially-confirmed), unchanged.
     =========================================================================== -->

<!-- ===========================================================================
     2026-06-13 — deeper-audit playbook cross-reference (NOT yet confirmed).
     Source: docs/security/DEEPER_AUDIT_PLAYBOOK.md (the 7-tier / 34-target
     follow-up ladder, PR #1191) cross-referenced against this ledger via
     Workflow wf_ccaf45b5-1bc. Of 34 targets: 17 already covered above, 4
     partial, 13 untracked — the 7 finding-bearing rows below are the untracked
     /partial slices that name a concrete code sink. These are CANDIDATES from a
     static cross-reference, NOT adversarially-confirmed bugs (the playbook
     states nothing in it is a confirmed finding). Each names its confirm-step
     (TSan / UBSan / fuzz / review). The 8 audit-METHOD gaps (fuzz lanes, TSan
     CI, CVE/OSV match, SBOM) are filed as one epic in tooling.md
     (`deeper-audit-harness-buildout`), not here — this ledger tracks
     vulnerabilities, not tooling.
     =========================================================================== -->
