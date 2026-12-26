#include "TrackerLabelsPure.h"

#include "StringUtil.h"
#include "Tracker/ProjectResolver.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace TrackerLabelsPure {

namespace {

// Takes `parts` out of `intended` and puts `label` in. A part that is also a label in `keep` stays, spelled as there:
// the edited text can hold it in the case of the comma label it was cut from.
void ReplacePartsWithLabel(const std::vector<std::string>& parts, const std::vector<std::string>& keep,
                           const std::string& label, std::vector<std::string>& intended) {
    std::vector<std::string> result;
    result.reserve(intended.size() + 1);
    for (std::string& value : intended) {
        if (!ContainsLabelCaseInsensitive(parts, value)) {
            result.push_back(std::move(value));
            continue;
        }
        const auto own = std::find_if(keep.begin(), keep.end(),
                                      [&](const std::string& held) { return LabelsEqualCaseInsensitive(held, value); });
        if (own != keep.end()) {
            result.push_back(*own);
        }
    }
    result.push_back(label);
    intended = std::move(result);
}

// A command or a draft hands over the whole joined text as one value, the grid one value per part. This gives both the
// same form. A value that is a label of `known` as it stands is not cut.
std::vector<std::string> SplitUnknownLabels(const std::vector<std::string>& known,
                                            const std::vector<std::string>& values) {
    std::vector<std::string> result;
    result.reserve(values.size());
    for (const std::string& value : values) {
        if (value.find(',') == std::string::npos || std::find(known.begin(), known.end(), value) != known.end()) {
            result.push_back(value);
        } else {
            AppendCsvLabels(result, value);
        }
    }
    return result;
}

} // namespace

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
    return EqualsIgnoreCaseAscii(a, b); // no copies: an open list compares thousands of labels each frame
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

void AppendCsvLabels(std::vector<std::string>& out, const std::string& csv) {
    for (std::string& part : ParseCsv(csv)) {
        out.push_back(std::move(part));
    }
}

bool RejoinCurrentLabels(const std::vector<std::string>& current, std::vector<std::string>& intended,
                         std::string& outUnclear) {
    const std::vector<std::string> edited = intended;
    for (const std::string& label : current) {
        if (label.find(',') == std::string::npos || ContainsLabelCaseInsensitive(edited, label)) {
            continue;
        }
        const std::vector<std::string> parts = ParseCsv(label);
        bool anyLeft = false;
        bool allLeft = !parts.empty();
        bool unclear = false; // a part that is left was no label of its own, or one that is gone was
        for (const std::string& part : parts) {
            const bool left = ContainsLabelCaseInsensitive(edited, part);
            anyLeft = anyLeft || left;
            allLeft = allLeft && left;
            unclear = unclear || left != ContainsLabelCaseInsensitive(current, part);
        }
        if (allLeft) {
            ReplacePartsWithLabel(parts, current, label, intended);
        } else if (anyLeft && unclear) {
            outUnclear = label;
            return false;
        }
    }
    return true;
}

bool RejoinKnownLabels(const std::vector<std::string>& known, std::vector<std::string>& intended,
                       std::string& outUnclear) {
    intended = SplitUnknownLabels(known, intended);
    const std::vector<std::string> edited = intended;
    for (const std::string& label : known) {
        if (label.find(',') == std::string::npos || ContainsLabelCaseInsensitive(edited, label)) {
            continue;
        }
        const std::vector<std::string> parts = ParseCsv(label);
        if (parts.empty() || !std::all_of(parts.begin(), parts.end(), [&](const std::string& part) {
                return ContainsLabelCaseInsensitive(edited, part);
            })) {
            continue;
        }
        if (std::any_of(parts.begin(), parts.end(),
                        [&](const std::string& part) { return ContainsLabelCaseInsensitive(known, part); })) {
            outUnclear = label;
            return false;
        }
        ReplacePartsWithLabel(parts, known, label, intended);
    }
    return true;
}

bool EditCutsKnownLabel(const std::vector<std::string>& known, const std::vector<std::string>& original,
                        const std::vector<std::string>& intended, std::string& outUnclear) {
    const std::vector<std::string> edited = SplitUnknownLabels(known, intended);
    for (const std::string& label : known) {
        if (label.find(',') == std::string::npos || ContainsLabelCaseInsensitive(edited, label)) {
            continue;
        }
        const std::vector<std::string> parts = ParseCsv(label);
        const auto held = [&](const std::string& part) { return ContainsLabelCaseInsensitive(original, part); };
        const auto left = [&](const std::string& part) { return ContainsLabelCaseInsensitive(edited, part); };
        if (!parts.empty() && std::all_of(parts.begin(), parts.end(), held) &&
            std::any_of(parts.begin(), parts.end(), left) && !std::all_of(parts.begin(), parts.end(), left)) {
            outUnclear = label;
            return true;
        }
    }
    return false;
}

std::string UnclearLabelError(const std::string& label) {
    return "The label \"" + label +
           "\" has a comma in its name, so this change to the labels is not clear. Change them in the tracker.";
}

std::string LabelProjectOfIssueKey(const std::string& issueKey) {
    const std::size_t hash = issueKey.rfind('#');
    return hash != std::string::npos ? issueKey.substr(0, hash) : smatchet::ExtractIssueKeyPrefix(issueKey);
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
