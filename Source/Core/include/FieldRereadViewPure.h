#pragma once

#include "TrackerFieldPayloadPure.h" // OtherEstimateFieldId
#include "ViewColumnsPure.h"

#include <string>
#include <utility>

/// The view that reads an issue for an edit of `fieldId`: that field and, for an estimate, the other one. Jira returns
/// only the fields a view asks for, so with the user's own view a field without a column would look blank (#3384,
/// #3387).
inline ViewsStore ViewsForFieldReread(const std::string& fieldId) {
    ViewDefinition view;
    view.Id = "field_reread";
    view.Columns.push_back({"field:" + fieldId, 0.0f});
    if (const char* const otherEstimate = TrackerFieldPayloadPure::OtherEstimateFieldId(fieldId)) {
        view.Columns.push_back({std::string("field:") + otherEstimate, 0.0f});
    }
    NormalizeViewDefinition(view);
    ViewsStore views;
    views.ActiveViewId = view.Id;
    views.Views.push_back(std::move(view));
    return views;
}
