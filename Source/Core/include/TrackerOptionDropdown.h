#pragma once

#include "FilterDropdown.h"
#include "SmatchetLocalization.h"
#include "Tracker/TrackerFieldSchema.h"

#include <string>
#include <vector>

// How a tracker field option becomes a row of the shared dropdown. Every picker that lists
// TrackerFieldOption values goes through here, so they all pick, compare and remember an option by the
// same id.

namespace smatchet {
namespace dropdown {

/// The id an option is picked, compared and remembered by: its Id, or its Value when it has none. An
/// option without an Id must never be picked as "" (that would read as a field clear).
inline const char* OptionPickId(const TrackerFieldOption& option) {
    return option.Id.empty() ? option.Value.c_str() : option.Id.c_str();
}

/// A dropdown row for `option`: the id above, the Value as the label, the SecondaryValue (when it has
/// one) as the dimmed text, and Disabled when the tracker marks the option disabled, so no picker can
/// pick a value the tracker would reject. Checked and Tooltip are the caller's. The row points into
/// `option`, which must outlive the DrawBody call.
inline Item ItemForOption(const TrackerFieldOption& option) {
    Item item;
    item.Id = OptionPickId(option);
    item.Label = option.Value.c_str();
    item.Secondary = option.SecondaryValue.empty() ? nullptr : option.SecondaryValue.c_str();
    item.Disabled = option.Disabled;
    return item;
}

/// Rows for a label list: id and label are the label itself. `isChecked(const char* id)` decides Checked. The
/// rows point into `labels`, which must outlive the DrawBody call.
template <class IsChecked>
std::vector<Item> ItemsForLabels(const std::vector<std::string>& labels, IsChecked isChecked) {
    std::vector<Item> items;
    items.reserve(labels.size());
    for (const std::string& label : labels) {
        Item item;
        item.Id = label.c_str();
        item.Label = label.c_str();
        item.Checked = isChecked(item.Id);
        items.push_back(item);
    }
    return items;
}

template <class IsChecked> std::vector<Item> ItemsForLabels(std::vector<std::string>&&, IsChecked) = delete;

/// Rows for an option list (ItemForOption each). `tooltipFromSecondary` makes the SecondaryValue the hover
/// tooltip too (a component's description). `isChecked(const char* id)` decides Checked. The rows point into
/// `options`, which must outlive the DrawBody call.
template <class IsChecked>
std::vector<Item> ItemsForOptions(const std::vector<TrackerFieldOption>& options, bool tooltipFromSecondary,
                                  IsChecked isChecked) {
    std::vector<Item> items;
    items.reserve(options.size());
    for (const TrackerFieldOption& option : options) {
        Item item = ItemForOption(option);
        if (tooltipFromSecondary) {
            item.Tooltip = item.Secondary;
        }
        item.Checked = isChecked(item.Id);
        items.push_back(item);
    }
    return items;
}

template <class IsChecked>
std::vector<Item> ItemsForOptions(std::vector<TrackerFieldOption>&&, bool, IsChecked) = delete;

/// The tick-box picker for a labels field: clear-all row, create-on-no-match, and the empty text for a
/// tracker with no labels yet. Same lifetime rule for `recentsScope` as TickBoxes.
inline Options LabelsDropdownOptions(const std::string& recentsScope) {
    Options options = TickBoxes(recentsScope, SmatchetLocalization::T("field.clear_all", "<clear all>"));
    options.AllowCreate = true;
    options.EmptyText = SmatchetLocalization::T("field.no_labels", "(no labels discovered yet)");
    return options;
}
Options LabelsDropdownOptions(std::string&&) = delete;

} // namespace dropdown
} // namespace smatchet
