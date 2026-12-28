#pragma once

// Offline Queue panel: queued Linear writes that wait for their account (cache_keys::QueuedHold), and "Send with the
// current key...", which asks before it gives such a row to the account of the current API key. UI thread only.

#include "CacheBackendKeyPure.h"
#include "ISyncCache.h"
#include "Types/ConnectivityTypes.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct OfflineQueueSnapshot;
struct TrackerField;
class IAppPendingActions;

namespace SmatchetOfflineQueueAccountUi {

/// Whether anything below has work to do: a Linear row is queued, or the question is open. Scans the queues only when
/// they changed.
bool IsNeeded(const IAppPendingActions& app, const std::shared_ptr<const OfflineQueueSnapshot>& queues);

/// Call once per draw, before the tables. `catalog` is the field catalog of a view of the workspace that `cfg` names,
/// or null: without it a value that is only an id cannot be shown, and its row is not offered.
void Refresh(const IAppPendingActions& app, const std::shared_ptr<const OfflineQueueSnapshot>& queues,
             const TrackerConfig& cfg, const std::shared_ptr<const std::vector<TrackerField>>& catalog);

/// Why a queued Linear row waits for its account. None for every other row, and for one that waits for its site.
smatchet::cache_keys::QueuedHold HoldOf(SyncQueue queue, std::int64_t id);
/// The state cell of a row with a hold: its label, and what to say while it is hovered.
const char* StateLabel(smatchet::cache_keys::QueuedHold hold);
void ShowTooltip(smatchet::cache_keys::QueuedHold hold);

/// Drawn for a row with a hold, nothing for others: the button of a table cell (true when it drew one) and the item of
/// the row's menu. Both open the confirmation; they are disabled, with the reason, while it is not known whose the
/// current key is.
bool DrawSendButton(SyncQueue queue, std::int64_t id);
void DrawSendMenuItem(SyncQueue queue, std::int64_t id);

/// Draws the confirmation while it is open. Outside every table and popup.
void DrawConfirmation(IAppPendingActions& app, const TrackerConfig& cfg);

/// Above the grid: while Linear has not said whose the API key is, the rows shown may be those of the last known
/// workspace. `paneKey` is the pane's cache key, `state` what the last connection check found. Draws nothing otherwise,
/// and nothing once Linear has answered without naming the account or refuses the key.
void DrawAccountNotice(const TrackerConfig& cfg, const std::string& paneKey, TrackerConnectivityState state);

/// What the open confirmation shows, for the UI tests. All empty while it is closed.
struct QuestionShown {
    std::string Workspace;
    std::string Subject;
    std::string Value;
};
QuestionShown QuestionForTest();
std::string NoticeForTest(); ///< what the last DrawAccountNotice drew

} // namespace SmatchetOfflineQueueAccountUi
