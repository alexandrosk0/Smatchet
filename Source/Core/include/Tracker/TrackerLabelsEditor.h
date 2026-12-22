#pragma once

#include "LocalCacheManager.h"
#include "SpreadsheetState.h"
#include "TrackerFieldSchema.h"
#include <functional>
#include <string>
#include <vector>

class AppController;

namespace TrackerLabelsEditor {

bool IsLabelsField(const std::string& fieldId);

using QueueLabelEditFn =
    std::function<void(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values)>;

/// `cacheBackendKey` is the drawn pane's AppController::PaneCacheBackendKey; it scopes the Recent section.
void RenderLabelsFieldEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, const QueueLabelEditFn& queueEdit,
                             SpreadsheetState& state, const std::string& cacheBackendKey,
                             bool singleClickToEdit = true);

} // namespace TrackerLabelsEditor
