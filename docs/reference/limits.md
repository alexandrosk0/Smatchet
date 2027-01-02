# Tunable limits (`config.json` → `"limits"`)

Caps, timeouts and cache sizes that used to be hardcoded `constexpr` literals are user-tunable. They live under
the top-level `"limits"` object in `config.json` and are written in full on every Save, so every key is
discoverable by opening the file. No Preferences UI — edit the file and restart (`Load()` caches the parsed config, so a hand edit is picked up on next launch).

- **Single source of truth:** [`Source/Core/include/Config/TunableLimits.h`](../../Source/Core/include/Config/TunableLimits.h).
  One `SMATCHET_LIMITS_TABLE` row per limit gives the struct field, JSON key, default, and clamp range.
- **Load behaviour:** missing key → default; non-integer value → default (siblings unaffected); out-of-range
  value → clamped to the row's `[min, max]`.
- **Publishing:** `ConfigManager::Load()` calls `smatchet::limits::Set(cfg.Limits)`. Code reads values through
  `smatchet::limits::Get().<Field>` (thread-safe by-value snapshot; read once before a loop, not per iteration).
- **Units:** `*Ms` milliseconds, `*MiB` mebibytes (`limits::MiB()` converts to bytes), everything else a count.

## Adding a limit

1. Append one `X(Field, "json_key", default, min, max)` row to `SMATCHET_LIMITS_TABLE`.
2. Replace the hardcoded constant with `smatchet::limits::Get().Field`.

The defaults/clamp unit test (`tests/Core/ConfigManager.test.cpp`) covers the new row automatically. Keys are
persisted: never rename or renumber an existing one.

## What is deliberately not a limit

Recursion-depth guards, parser buffer ceilings, log-string truncation, wire-protocol page sizes (`kPageSize`),
and audio sample rates are safety bounds or protocol facts, not preferences, and stay `constexpr`.

## Behaviour notes

- Search result-count caps default to what v0.7.0 loaded: **5000** for Jira and Plane
  (`jira_search_max_results`, `plane_search_max_results`) and **1000** for GitHub (`github_search_max_results`).
  The walk stops as soon as a page brings the total to the cap and more pages remain, and the fetch summary
  carries one truncation warning. A cap that is not a multiple of 100 rounds up to a whole page. A walk that
  ends on its last page is never reported as truncated, even when it holds exactly the cap. Change the key to
  fetch more or fewer.
- Builds made from `develop` before 0.8.0 used 500 for these caps, 10 pages, 32 MiB and 120 s, and every save
  wrote those values to `config.json`. No release did. If you ran such a build and a view stops at 500, close the
  app, delete the `"limits"` object (or only the `*_search_max_*`, `search_max_total_seconds` and `membership_probe_max_fetch_mib` keys) and start
  it again.
- `github_search_max_pages` is clamped to 10: GitHub's search API returns at most 1000 results.

## Guards against a mistakenly huge query

A view whose query matches far more than intended (for example `project is not EMPTY`) is bounded four ways, and
the first one to trip stops the walk with a truncation warning on the fetch summary:

| Guard | Keys | Default |
| --- | --- | --- |
| Rows (soft, rounded up to a whole page) | `jira_search_max_results`, `plane_search_max_results`, `github_search_max_results` | 5000, 5000, 1000 |
| Pages | `jira_search_max_pages`, `plane_search_max_pages`, `github_search_max_pages` | 50, 50, 10 |
| Response bytes (all pages) | `jira_search_max_fetch_mib`, `plane_search_max_fetch_mib`, `github_search_max_fetch_mib` | 200, 200, 40 MiB |
| Wall clock (whole walk) | `search_max_total_seconds` | 1500 s |

The defaults agree with each other, so the row and page caps decide. One page holds 100 rows and at most 4 MiB,
and 50 pages of 4 MiB are 200 MiB. 1500 s is 50 pages that each take the whole 30 s request timeout: a slow
server, answering within that timeout, can still deliver all 50 pages. Only a walk with many repeated requests,
or with per-issue comment fetches on a slow server, can take longer.

The per-request timeouts (`tracker_*_timeout_ms`) only bound a single call; the wall-clock guard is what stops a
walk from holding a sync worker for pages × request-timeout.

**Background probes have caps of their own.** The Jira keys-only reconcile and the Jira/Plane changed-since probes
must see a whole view or update window, and refuse to act on a truncated list. They use
`membership_probe_max_pages` (50), `membership_probe_max_results` (5000) and `membership_probe_max_fetch_mib`
(200) instead of the caps above. If you raise a search cap, raise the probe cap with it, or a view above the
probe cap no longer reconciles. A probe that exceeds its caps reports a partial walk and the reconcile is skipped
(non-destructive). The GitHub changed-since probe keeps the search caps: GitHub's search API returns at most 1000
results regardless.

Background reads also have a shorter time limit, `membership_probe_max_total_seconds` (120 s). A walk of the ticket
monitor cannot be cancelled: the next one starts after the poll interval whether or not it has ended, and quitting
waits for it. The limit applies to each such walk on Jira, Plane and GitHub, and to Plane's reads by key. Linear has
a page cap only. What a walk read before it ran out of time is discarded; on Jira the monitor may then try its
next kind of walk, with a time limit of its own.

The wall-clock guard is checked between pages, so one page's work is not interrupted: the real bound is
the time limit plus the time to finish the page in flight (for Jira, including any per-issue comment
fetches that page triggers).

If you raise a row cap, raise the page cap with it (pages × 100 ≥ rows) or the page cap binds first.
