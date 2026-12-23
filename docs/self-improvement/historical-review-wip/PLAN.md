# Batch 33 run plan (temporary, removed before the PR)

Scope: everything, as the owner asked on 2026-12-23. No pause between waves.

1. Pass A product 017-047 and gate scripts Ag 001-005: one reviewer each (running).
2. Pass A tests At 001-019 and docs Ad 001-009.
3. Pass B riskiest product code: tracker, security, sync, persistence, config, mcp, lua. Two reviewers.
4. Pass B other product code, then gate scripts Bg, tests Bt, docs Bd. One reviewer.

Settings: `code-review` agent type, high effort, about 30 calls each, one checker per chunk, two skeptics per CRITICAL/HIGH.

Issues filed: #2888 #2889 #2890 #2891 #2892 #2893 #2894 #2895 #2896 #2897.
Ledger only: ShellExecuteW on the UI thread for link clicks (Ap-007.r-high-2), stall not measured.
Tooling finding to log: `fleet-preflight.sh --strict` counts any list literal as fan-out width.
