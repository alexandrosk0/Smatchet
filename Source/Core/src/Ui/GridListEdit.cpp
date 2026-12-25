#include "GridListEdit.h"

#include "SpreadsheetState.h"
#include "Ui/SmatchetUiSession.h" // PendingFieldEdit

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace gridlist {

namespace {

bool SameValues(std::vector<std::string> a, std::vector<std::string> b) {
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    return a == b;
}

void Finish(GridListEdit& open, std::vector<PendingFieldEdit>& out) {
    if (open.Edit && !SameValues(open.Edit->Values, open.Start)) {
        out.push_back(std::move(*open.Edit));
    }
    open = GridListEdit();
}

} // namespace

std::vector<std::string> OpenValues(SpreadsheetState& state, const std::string& key,
                                    const std::vector<std::string>& current, int frame,
                                    std::vector<PendingFieldEdit>& out) {
    GridListEdit& open = state.ListEdit;
    if (open.Key != key) {
        Finish(open, out);
        open.Key = key;
    }
    open.DrawnFrame = frame;
    if (open.Edit) {
        return open.Edit->Values;
    }
    open.Start = current;
    return current;
}

void Collect(SpreadsheetState& state, PendingFieldEdit edit) {
    GridListEdit& open = state.ListEdit;
    for (const std::string& value : edit.Values) {
        if (std::find(open.Seen.begin(), open.Seen.end(), value) == open.Seen.end()) {
            open.Seen.push_back(value);
        }
    }
    if (open.Edit) {
        open.Edit->Values = std::move(edit.Values);
    } else {
        open.Edit = std::make_shared<PendingFieldEdit>(std::move(edit));
    }
}

void FinishClosed(SpreadsheetState& state, int frame, std::vector<PendingFieldEdit>& out) {
    if (!state.ListEdit.Key.empty() && state.ListEdit.DrawnFrame != frame) {
        Finish(state.ListEdit, out);
    }
}

void FinishNow(SpreadsheetState& state, std::vector<PendingFieldEdit>& out) { Finish(state.ListEdit, out); }

} // namespace gridlist
} // namespace smatchet
