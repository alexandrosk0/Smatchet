# Four checks still read the command envelope with a greedy first-`{`-to-last-`}` match

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-22
- **Observed on**: closing `2026-12-05-bucket-e-clean-attempt-treated-as-collapse`, whose "not checked" list named them.
- **Status**: open

## What happened

`re.search(r'\{.*\}', text, re.S)` takes everything from the first `{` to the last `}` in the output. A log line with a brace before or after the JSON envelope makes the match invalid JSON, and the check then reports a parse failure for a run that passed. It is in `scripts/dev/test-theme-roundtrip.sh`, `scripts/dev/test-lua-error-log.sh`, `scripts/dev/test-screenshot-diff.sh` and the mobile texture-guard step of `.github/workflows/build-and-test.yml`. No failure from it has been seen; this was found by reading.

## Concrete next action

Read the envelope the way the bucket-E step does since #2615 (scan for a JSON object that has the expected keys), from one shared helper in `scripts/dev/lib/`, with a bats case that puts a brace before and after the envelope. `test-theme-roundtrip.sh` is also edited by #2806, so start after that merges.

Last-reviewed: 2026-12-22
