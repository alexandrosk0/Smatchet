# The file of a report's screenshot: check the write, the read and the clean-up

- **Category**: security
- **Priority**: P3
- **Date**: 2027-01-01
- **Status**: open
- **Last-reviewed**: 2027-01-01

## What happened

Found in the review of report-image-redaction, and older than it. The file checks and the clean-up concern a picture that is already redacted. Whether the OpenGL point can matter for the content was not shown either way.

- `WriteCapturePng` (`StandaloneBoot_detail.cpp`) trusts `stbi_write_png`, which does not report a short write. A full disk gives a damaged picture that counts as taken. When the file cannot be read at all, the report goes out with a note instead of the picture (`ReportSender.posix.test.cpp` pins that).
- The OpenGL capture (`main.cpp`) reads the front buffer after the swap and does not check for an error. OpenGL does not define the pixels of a covered window there. The DX12 host checks this.
- The captured file `bug_reports/_pending_<ms>.png` is never deleted.

## Proposed change

Encode in memory and write with a checked close. Read the back buffer before the swap and fail on `glGetError`. Delete the file when the send has ended, and old ones at start, but keep the copy that a report's text names. Add the report screenshot to `docs/security/attack-surface.md`: who may mark a picture as redacted, and that a new font is merged before the redaction font is made.
