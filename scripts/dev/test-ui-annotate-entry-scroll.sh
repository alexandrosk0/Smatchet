#!/usr/bin/env bash
# test-ui-annotate-entry-scroll.sh — bucket-E driver for tests/ui/annotate_entry_scroll.test.cpp (#3193): the Entry tab
# opens at the callstack's line, once. Thin wrapper over test-ui-annotate-before-cl-cue.sh with this test's group; exit
# codes are the wrapped driver's (0 pass, 1 fail, 2 binary missing / UI tests not built).
# ui-test-home: opt-out — launches no exe itself; the exec'd driver runs the shared preamble and isolates the profile.
set -euo pipefail
export UI_TEST_FILTER="${UI_TEST_FILTER:-AnnotateEntry}"
exec bash "$(dirname "$0")/test-ui-annotate-before-cl-cue.sh"
