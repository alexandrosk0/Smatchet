#pragma once

#include "LocalCacheManager.h"
#include "SpreadsheetState.h"
#include "TrackerFieldSchema.h"
#include <functional>
#include <string>
#include <vector>

class IAppTicketData;
struct PendingFieldEdit;

namespace TrackerLabelsEditor {

bool IsLabelsField(const std::string& fieldId);

using QueueLabelEditFn =
    std::function<void(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values)>;

/// `preview` is the text the closed cell shows for `currentValue`.
/// `queueEdit` gets the whole new label set at each tick (the caller collects it, GridListEdit.h); an edit another
/// cell left unfinished goes to `pendingEdits`.
/// `cacheBackendKey` is the drawn pane's AppController::PaneCacheBackendKey; it scopes the Recent section.
void RenderLabelsFieldEditor(const IAppTicketData& tickets, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, const std::string& preview,
                             const QueueLabelEditFn& queueEdit, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, const std::string& cacheBackendKey,
                             bool singleClickToEdit = true);

} // namespace TrackerLabelsEditor
