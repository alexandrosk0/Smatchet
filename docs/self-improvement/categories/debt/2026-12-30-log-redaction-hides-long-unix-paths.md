# The log hides every long path on Linux and macOS

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-30
- **Status**: open
- **Last-reviewed**: 2026-12-30

## What happened

`RedactLongTokens` (`Source/Core/src/Privacy/TextRedaction.cpp`) replaces every run of 40 or more characters of the base64 alphabet, which has `/` in it. A Unix path without a dot or a space is one such run, so the log says `opening db <redacted>.sqlite` and `the older cache '<redacted>.sqlite' holds 2 queued change(s)`. The second line is there to name the file. Windows paths have `\` between their parts and stay readable. Seen when the upgrade matrix ran with real Linux builds: its check that the log names the older cache file cannot pass there.

## Proposed change

Leave a run alone when it is a path: it starts with `/`, and no part between two slashes is itself 40 or more characters long. A base64 secret can also start with `/` and hold more slashes, so the rule needs the secret-shaped cases of the redaction tests beside it, and a review by `security-review`.
