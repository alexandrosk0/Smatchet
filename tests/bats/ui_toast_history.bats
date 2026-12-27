#!/usr/bin/env bats
# tests/bats/ui_toast_history.bats
# ----------------------------------------------------------------------------
# A UI test must not judge the whole toast history: once frames run, the background sync adds toasts of its own, and
# the test fails by chance. tests/ui/ToastHistoryTestHelpers.h finds or counts a test's own toasts by their text.
#
# A line that is safe anyway says why at its end: `// whole history: <reason>`, for example because it reads the
# history in the frame that cleared it. A search loop from the newest entry (`i = history.size(); i > 0`) is allowed.
# A reference to the history must be named `history`, so that this check knows it.
# Not seen: `history[n]` with a variable index (a search looks the same), a history in brackets, its `data()`, and
# one handed to a function.
# ----------------------------------------------------------------------------

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export LC_ALL=C # a byte that is no valid UTF-8 must not hide its line
}

# Reads source lines (or grep output) on stdin and prints those that judge the whole history.
judgements() {
    local h='(\.History\(\)|\bhistory)'
    grep -aE -e "$h(\.(empty|size|front|back|at)\(|\[[0-9]|\.c?r?begin\(\)(->| *[!=]=)|\.c?r?end\(\)\[)" \
        -e "(\*|\b(prev|next|distance)\()([^;()]|\(\))*$h\.c?r?(begin|end)\(" \
        -e '\.History\(\);' -e '\.History\(\)[[:space:]]*$' |
        grep -avE '// whole history: [^ ]|i = history\.size\(\); i > 0|\bhistory = [^;]*\.History\(\);'
}

@test "a judgement of the whole history is found, also through a reference" {
    for line in 'IM_CHECK(toasts.History().empty());' 'IM_CHECK(history.size() == 1);' 'history.back().Message' \
        'toasts.History()[0].Title' 'toasts.History().rbegin()->Title' 'history.empty() // whole history: ' \
        'history.rbegin()->Title' 'history.at(0).Title' 'toasts.History().crbegin()->Title' \
        '(*toasts.History().rbegin()).Title' 'toasts.History().end()[-1].Title' \
        'std::prev(toasts.History().end())->Title' 'std::distance(history.begin(), history.end()) == 1' \
        'toasts.History().begin() == toasts.History().end()' 'const auto& all = toasts.History();' \
        '    SmatchetToastManager::Instance().History();' \
        'const ToastHistoryEntry& e = toasts.History()' $'history.size(); // \xe9'; do
        echo "not found: $line"
        judgements <<< "$line"
    done
}

@test "a search, a reason and other histories are not found" {
    for line in 'for (std::size_t i = history.size(); i > 0; --i) {' 'if (history[i - 1].Title == title) {' \
        'return std::any_of(history.begin(), history.end(),' \
        'const ToastHistoryEntry* hit = &*std::find_if(history.begin(), history.end(), named);' \
        'for (auto it = history.rbegin(); it != history.rend(); ++it) {' \
        'const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();' 'toasts.ClearHistory();' \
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
    # Both must fail loudly: the search on its own, and the filter through a sample that has to come out.
    lines="$(grep -rnaE 'istory' tests/ui --include='*.cpp' --include='*.h')"
    sample='sample: toasts.History().empty()'
    found="$(judgements <<< "$lines"$'\n'"$sample")"
    echo "Find your toast by its text (tests/ui/ToastHistoryTestHelpers.h): $found"
    [ "$found" = "$sample" ]
}
