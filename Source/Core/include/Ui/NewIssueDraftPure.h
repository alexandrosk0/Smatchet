#pragma once

#include "Tracker/IssueCreatePipeline.h"
#include "Tracker/IssueDraft.h"
#include "Tracker/ParentHierarchyPure.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <exception>
#include <future>
#include <string>
#include <unordered_map>
#include <utility>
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

/// Runs `create` and turns an exception into a failed result. The throw can come after the request went out, so the
/// issue may exist: the result is ambiguous and is never sent again on its own (#3266).
template <typename CreateFn> IssueCreateResult CreateResultOrAmbiguous(CreateFn&& create) {
    IssueCreateResult failed;
    try {
        return create();
    } catch (const std::exception& e) {
        failed.Error = std::string("The create stopped with an error: ") + e.what();
    } catch (...) {
        failed.Error = "The create stopped with an unknown error.";
    }
    failed.ReplayMayDuplicate = true;
    return failed;
}

/// Takes the result of a finished create. A worker that ended without one (a broken promise) or with an exception
/// gives an ambiguous failure instead of a throw on the UI thread. `future` is invalid afterwards.
inline IssueCreateResult TakeCreateResult(std::future<IssueCreateResult>& future) {
    return CreateResultOrAmbiguous([&future] { return future.get(); });
}

/// Whether the zero-terminated text in `buf` leaves no room for one more whole UTF-8 character. The tail stays zero
/// until the text gets there, so an ordinary text costs one read.
inline bool FieldIsFull(const std::vector<char>& buf) {
    constexpr std::size_t kTail = 5; // the terminator, and the 4 bytes a character may need
    return buf.size() > kTail && buf[buf.size() - kTail] != '\0' && std::strlen(buf.data()) + kTail >= buf.size();
}

/// Runs `launch`, which starts a create and returns its future. When it throws, no worker started and nothing was sent:
/// the future is ready with a definite failure, so the caller's poll reports it like any other.
template <typename LaunchFn> std::future<IssueCreateResult> LaunchCreateOrFail(LaunchFn&& launch) {
    IssueCreateResult failed;
    try {
        return launch();
    } catch (const std::exception& e) {
        failed.Error = std::string("The create could not be started: ") + e.what();
    }
    std::promise<IssueCreateResult> refused;
    refused.set_value(std::move(failed));
    return refused.get_future();
}

/// The draft's project changed: the type id belongs to the old one, since Jira gives each project ids of its own, so
/// only the name stays until ResolveCarriedType finds it in the new project's catalog (#3269).
inline void CarryTypeByName(IssueDraft& draft) {
    if (!draft.IssueTypeName.empty()) {
        draft.IssueTypeId.clear();
    }
}

/// `catalog` is the draft project's: gives the carried type name its id there, and clears a type that project does not
/// have. A catalog that lists no types says nothing, and the name stays.
inline void ResolveCarriedType(IssueDraft& draft, const std::vector<TrackerField>& catalog) {
    const auto type =
        std::find_if(catalog.begin(), catalog.end(), [](const TrackerField& f) { return f.Id == "issuetype"; });
    if (draft.IssueTypeName.empty() || type == catalog.end() || type->AllowedValueOptions.empty()) {
        return;
    }
    const std::vector<TrackerFieldOption>& options = type->AllowedValueOptions;
    auto match = std::find_if(options.begin(), options.end(),
                              [&draft](const TrackerFieldOption& o) { return o.HasName(draft.IssueTypeName); });
    if (match == options.end()) {
        // An `issue_type=` open argument may be an id, which waits in the name.
        match = std::find_if(options.begin(), options.end(),
                             [&draft](const TrackerFieldOption& o) { return o.HasId(draft.IssueTypeName); });
    }
    draft.IssueTypeId = match != options.end() ? match->Id : std::string();
    draft.IssueTypeName = match != options.end() ? match->Value : std::string();
}

} // namespace newissue
} // namespace smatchet
