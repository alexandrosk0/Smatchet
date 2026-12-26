#pragma once

#include "LocalCacheManager.h"
#include "OfflineFirstPure.h"
#include "SpreadsheetState.h"
#include "TrackerFieldSchema.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

class IAppTicketData;
class IAppTrackerLabels;
struct PendingFieldEdit;

namespace TrackerLabelsEditor {

bool IsLabelsField(const std::string& fieldId);

/// Where the suggestions of one open labels list come from. `Field` is borrowed for the call.
struct SuggestionSources {
    const TrackerField& Field;                                ///< its catalog options, and the tickets' field to read
    std::shared_ptr<const std::vector<CachedTicket>> Tickets; ///< loaded tickets; may be null
    std::vector<std::string> ProjectKeys;                     ///< the projects whose tracker label lists apply
    std::string CurrentValue;                                 ///< the edited value, comma-separated
    /// The cache key of the tracker the labels go to. The label lists come from the focused pane's tracker, so
    /// another tracker's cell gets none of them: its own would be the wrong ones.
    std::string BackendKey;
};

/// The labels to offer, and how fresh the tracker's part of them is.
struct LabelOffer {
    const std::vector<std::string>& Labels; ///< valid until the next LabelSuggestions call
    /// The stalest of the tracker lists asked for; Fresh when none is (no label list, or another tracker's pane).
    smatchet::offline::DataFreshness Freshness;
    std::string Error; ///< why a tracker list could not be fetched; "" otherwise
};

/// Every label to offer, sorted, without case-insensitive duplicates: the current value, the field's catalog options,
/// the tracker's own label lists and the labels on loaded tickets. The tracker's lists arrive later on a worker; until
/// then, offline, or for a tracker without one, the rest stands. Call it only while a labels list is open. UI thread
/// only.
LabelOffer LabelSuggestions(const IAppTrackerLabels& lists, const SuggestionSources& sources);

/// Draws the body of an open labels list (a line when the tracker's labels are saved, loading or missing, tick boxes,
/// filter, recent picks, an Add row for a label that does not exist yet). True when the user changed the set; `out` is
/// then the whole new set.
bool DrawLabelsList(const std::vector<std::string>& selectedLabels, const LabelOffer& offer,
                    const std::string& recentsScope, std::vector<std::string>& out);

using QueueLabelEditFn =
    std::function<void(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values)>;

/// `preview` is the text the closed cell shows for `currentValue`.
/// `queueEdit` gets the whole new label set at each tick (the caller collects it, GridListEdit.h); an edit another
/// cell left unfinished goes to `pendingEdits`.
/// `cacheBackendKey` is the drawn pane's AppController::PaneCacheBackendKey; it scopes the Recent section.
void RenderLabelsFieldEditor(const IAppTrackerLabels& lists, const IAppTicketData& tickets, const CachedTicket& ticket,
                             const TrackerField& field, const std::string& currentValue, const std::string& preview,
                             const QueueLabelEditFn& queueEdit, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, const std::string& cacheBackendKey,
                             bool singleClickToEdit = true);

} // namespace TrackerLabelsEditor
