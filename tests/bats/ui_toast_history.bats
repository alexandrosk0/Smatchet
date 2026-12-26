#!/usr/bin/env bats
# tests/bats/ui_toast_history.bats
# ----------------------------------------------------------------------------
# A UI test must not judge the whole toast history: once frames run, the background sync adds toasts of its own, and
# the test fails by chance. tests/ui/ToastHistoryTestHelpers.h finds or counts a test's own toasts by their text.
#
# A line that is safe anyway says why at its end: `// whole history: <reason>`, for example because it reads the
# history in the frame that cleared it. A search loop from the newest entry (`i = history.size(); i > 0`) is allowed.
# Limit: a reference to the history is only known by the name `history`.
# ----------------------------------------------------------------------------

setup() { REPO_ROOT="$(git rev-parse --show-toplevel)"; }

# Reads source lines (or grep output) on stdin and prints those that judge the whole history.
judgements() {
    grep -E '(History\(\)|\bhistory)(\.(empty|size|front|back|at)\(|\[[0-9]|\.r?begin\(\)->)' |
        grep -vE '// whole history: [^ ]|i = history\.size\(\); i > 0'
}

@test "a judgement of the whole history is found, also through a reference" {
    for line in 'IM_CHECK(toasts.History().empty());' 'IM_CHECK(history.size() == 1);' 'history.back().Message' \
        'toasts.History()[0].Title' 'toasts.History().rbegin()->Title' 'history.empty() // whole history: ' \
        'history.rbegin()->Title' 'history.at(0).Title'; do
        echo "not found: $line"
        judgements <<< "$line"
    done
}

@test "a search, a reason and other histories are not found" {
    for line in 'for (std::size_t i = history.size(); i > 0; --i) {' 'if (history[i - 1].Title == title) {' \
        'return std::any_of(history.begin(), history.end(),' 'toasts.ClearHistory();' \
        'g_ui.gridUndo = smatchet::grid::undo::History();' \
        'toasts.History().empty() // whole history: same frame as ClearHistory'; do
        echo "found: $line"
        run judgements <<< "$line"
        [ "$status" -eq 1 ]
    done
}

@test "no UI test judges the whole toast history" {
    cd "$REPO_ROOT"
    [ -f tests/ui/ToastHistoryTestHelpers.h ]
    found="$(grep -rnE 'istory' tests/ui --include=*.cpp --include=*.h | judgements || true)"
    echo "Find your toast by its text (tests/ui/ToastHistoryTestHelpers.h): $found"
    [ -z "$found" ]
}
