#include "TrackerLabelsPure.h"

#include "StringUtil.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace TrackerLabelsPure {

std::vector<std::string> ParseCsv(const std::string& csv) {
    std::vector<std::string> result;
    std::string current;
    for (char ch : csv) {
        if (ch == ',') {
            const std::string trimmed = TrimCopy(current);
            if (!trimmed.empty()) {
                result.push_back(trimmed);
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    const std::string trimmed = TrimCopy(current);
    if (!trimmed.empty()) {
        result.push_back(trimmed);
    }
    return result;
}

bool LabelsEqualCaseInsensitive(const std::string& a, const std::string& b) {
    return ToLowerAsciiCopy(a) == ToLowerAsciiCopy(b);
}

bool ContainsLabelCaseInsensitive(const std::vector<std::string>& values, const std::string& needle) {
    return std::any_of(values.begin(), values.end(),
                       [&](const std::string& value) { return LabelsEqualCaseInsensitive(value, needle); });
}

std::vector<std::string> SortAndUniqueLabels(std::vector<std::string> values) {
    std::vector<std::string> trimmedValues;
    trimmedValues.reserve(values.size());
    for (const auto& value : values) {
        const std::string trimmed = TrimCopy(value);
        if (!trimmed.empty()) {
            trimmedValues.push_back(trimmed);
        }
    }
    values = std::move(trimmedValues);
    std::sort(values.begin(), values.end(), [](const std::string& a, const std::string& b) {
        const std::string lowerA = ToLowerAsciiCopy(a);
        const std::string lowerB = ToLowerAsciiCopy(b);
        if (lowerA != lowerB) {
            return lowerA < lowerB;
        }
        return a < b;
    });
    values.erase(
        std::unique(values.begin(), values.end(),
                    [](const std::string& a, const std::string& b) { return LabelsEqualCaseInsensitive(a, b); }),
        values.end());
    return values;
}

std::vector<std::string> SuggestedLabels(const TrackerField& field, std::vector<std::string> used) {
    used.reserve(used.size() + field.AllowedValueOptions.size());
    std::transform(field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(), std::back_inserter(used),
                   [](const TrackerFieldOption& option) { return option.Value; });
    return SortAndUniqueLabels(std::move(used));
}

void AppendCsvLabels(std::vector<std::string>& out, const std::string& csv) {
    for (std::string& part : ParseCsv(csv)) {
        out.push_back(std::move(part));
    }
}

LabelEventOutcome ApplyLabelEvent(std::vector<std::string>& labels, const std::string& id, bool create) {
    if (!ContainsLabelCaseInsensitive(labels, id)) {
        labels.push_back(id);
        return LabelEventOutcome::Added;
    }
    if (create) {
        return LabelEventOutcome::Unchanged; // "Add" of a label that is already set: nothing to change
    }
    labels.erase(std::remove_if(labels.begin(), labels.end(),
                                [&](const std::string& label) { return LabelsEqualCaseInsensitive(label, id); }),
                 labels.end());
    return LabelEventOutcome::Removed;
}

bool LabelsAfterComboEvent(const std::vector<std::string>& selected, const smatchet::dropdown::Event& ev,
                           std::vector<std::string>& out) {
    using smatchet::dropdown::EventKind;
    if (ev.Kind == EventKind::Cleared) {
        if (selected.empty()) {
            return false;
        }
        out.clear();
        return true;
    }
    if (ev.Kind != EventKind::Picked && ev.Kind != EventKind::Created) {
        return false;
    }
    std::vector<std::string> updated = selected;
    if (ApplyLabelEvent(updated, ev.Id, ev.Kind == EventKind::Created) == LabelEventOutcome::Unchanged) {
        return false;
    }
    out = SortAndUniqueLabels(std::move(updated));
    return true;
}

} // namespace TrackerLabelsPure
