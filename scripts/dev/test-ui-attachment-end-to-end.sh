#!/usr/bin/env bash
# test-ui-attachment-end-to-end.sh — bucket-E driver for what the attachment surfaces share: the hover
# outline, a drop under a dialog, removing a chip with the keyboard, WM_DROPFILES, and the offline replay
# of files (docs/plans/input-ux-w3-attachments-drop-paste.md § Verification, S8).
# Thin wrapper over test-ui-attachment-comments.sh: same exe, seeded profile, offline-first fixture and
# in-memory local cache, with the AttachmentEndToEnd group. Exit codes are the wrapped driver's.
# ui-test-home: opt-out — launches no exe itself; the exec'd driver isolates and seeds the profile.
set -euo pipefail
export UI_TEST_FILTER="${UI_TEST_FILTER:-AttachmentEndToEnd}"
exec bash "$(dirname "$0")/test-ui-attachment-comments.sh"
