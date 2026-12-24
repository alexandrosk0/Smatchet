#pragma once

#include "Tracker/IssueDraft.h"
#include "Tracker/ParentHierarchyPure.h"

#include <string>
#include <unordered_map>
#include <vector>

/// The rules that turn the new-issue row's state into the draft that is sent or queued. No ImGui, no app state.
namespace smatchet {
namespace newissue {

/// Puts the typed field texts of a restored row that no input has drawn yet (`kept`: a column the view does not show)
/// into `draft`, over any value inherited for the same field. A field that has an edit buffer in `drawn` is left to
/// that buffer. `kept` itself stays: a create that fails still needs it.
inline void ApplyUndrawnKeptTexts(IssueDraft& draft, const std::unordered_map<std::string, std::string>& kept,
                                  const std::unordered_map<std::string, std::vector<char>>& drawn) {
    for (const auto& field : kept) {
        const auto buffer = drawn.find(field.first);
        if (buffer == drawn.end() || buffer->second.empty()) {
            draft.FieldValues[field.first] = field.second;
        }
    }
}

/// Moves the Parent cell's text into `draft.ParentKey`, where the create payload reads it; an emptied cell clears the
/// parent. With no Parent cell value at all the parent the draft already has stays. Run it on the copy that is sent:
/// the row keeps its cell value, so a second Create sends the same parent.
inline void MapParentCell(IssueDraft& draft) {
    const auto cell = draft.FieldValues.find("parent");
    if (cell == draft.FieldValues.end()) {
        return;
    }
    draft.ParentKey = cell->second.empty() ? std::string() : ParentHierarchyPure::ParentKeyFromFieldValue(cell->second);
    draft.FieldValues.erase(cell);
}

} // namespace newissue
} // namespace smatchet
