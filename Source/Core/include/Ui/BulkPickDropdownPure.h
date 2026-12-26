#pragma once

#include "FilterDropdown.h"
#include "SmatchetLocalization.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Tracker/TrackerLabelsPure.h"
#include "TrackerOptionDropdown.h"
#include "Ui/BulkFieldEditPure.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

// The pure half of the bulk-edit value picker: which rows it lists, what a tick-box event does to the picked set, and
// which dropdown options it opens with. ImGui-free, so doctest drives it without the popup.

namespace smatchet {
namespace grid {
namespace bulk {

/// The picker's rows by field kind. Labels: the suggestions, ticked when picked. MultiChoice: the options with their
/// description as tooltip, ticked when picked. SingleChoice: the options, the one every row already has ticked. The
/// rows point into `suggestions` / `opts`, which must outlive the DrawBody call (so no temporaries).
inline std::vector<dropdown::Item> BuildBulkPickItems(BulkFieldKind kind, const std::vector<std::string>& suggestions,
                                                      const std::vector<std::string>& picked,
                                                      const std::vector<TrackerFieldOption>& opts,
                                                      const std::string& commonBefore) {
    const auto isPicked = [&picked](const char* id) {
        return std::find(picked.begin(), picked.end(), id) != picked.end();
    };
    if (kind == BulkFieldKind::Labels) {
        // Without case, like the pick itself: the tracker's list may arrive with another spelling of a ticked label.
        return dropdown::ItemsForLabels(suggestions, [&picked](const char* id) {
            return TrackerLabelsPure::ContainsLabelCaseInsensitive(picked, id);
        });
    }
    if (kind == BulkFieldKind::MultiChoice) {
        return dropdown::ItemsForOptions(opts, true, isPicked);
    }
    return dropdown::ItemsForOptions(
        opts, false, [&commonBefore](const char* id) { return !commonBefore.empty() && commonBefore == id; });
}

/// What an event did to a tick-box picker. A clear empties `picked` and sets `clear`. A pick toggles (labels match
/// case-insensitively, as the grid's labels editor does; option ids are exact: two components may differ only by
/// case), keeping tick order. A label typed in the filter (Created) is not among the suggestions: it is added so the
/// picker can show it ticked. Any pick or create resets `clear`; None / Done change nothing.
inline void ApplyBulkPickEvent(BulkFieldKind kind, const dropdown::Event& ev, std::vector<std::string>& picked,
                               std::vector<std::string>& suggestions, bool& clear) {
    if (ev.Kind == dropdown::EventKind::Cleared) {
        picked.clear();
        clear = true;
        return;
    }
    if (ev.Kind != dropdown::EventKind::Picked && ev.Kind != dropdown::EventKind::Created) {
        return;
    }
    const bool created = ev.Kind == dropdown::EventKind::Created;
    if (kind == BulkFieldKind::Labels) {
        const bool added =
            TrackerLabelsPure::ApplyLabelEvent(picked, ev.Id, created) == TrackerLabelsPure::LabelEventOutcome::Added;
        if (added && created && std::find(suggestions.begin(), suggestions.end(), ev.Id) == suggestions.end()) {
            suggestions.push_back(ev.Id);
            suggestions = TrackerLabelsPure::SortAndUniqueLabels(std::move(suggestions));
        }
    } else {
        const auto it = std::find(picked.begin(), picked.end(), ev.Id);
        if (it == picked.end()) {
            picked.push_back(ev.Id);
        } else if (!created) {
            picked.erase(it);
        }
    }
    clear = false;
}

/// The dropdown options the picker opens with. Labels: the shared labels preset. Other multi-value: tick boxes. Single
/// choice: a plain single-select with a clear row, except a status (it cannot be emptied). A transition list with
/// nothing in common says so. Points into `recentsScope` (so no temporary).
inline dropdown::Options BulkPickOptions(BulkFieldKind kind, bool multi, bool isStatusField, bool isTransitionList,
                                         const std::string& recentsScope) {
    dropdown::Options options;
    if (kind == BulkFieldKind::Labels) {
        options = dropdown::LabelsDropdownOptions(recentsScope);
    } else if (multi) {
        options = dropdown::TickBoxes(recentsScope, SmatchetLocalization::T("field.clear_all", "<clear all>"));
    } else {
        options = dropdown::SingleSelect(recentsScope);
        if (!isStatusField) {
            options.ClearLabel = SmatchetLocalization::T("field.clear", "<clear>");
        }
    }
    if (kind != BulkFieldKind::Labels && isTransitionList) {
        options.EmptyText =
            SmatchetLocalization::T("grid.bulk.no_common_status", "(no status that every selected row can move to)");
    }
    return options;
}
dropdown::Options BulkPickOptions(BulkFieldKind, bool, bool, bool, std::string&&) = delete;

} // namespace bulk
} // namespace grid
} // namespace smatchet
