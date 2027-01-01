#pragma once

#include "SmatchetFieldIconDiskCache.h"
#include "SmatchetImageTextureCache.h"

#include <cstddef>
#include <functional>
#include <string>

class AppController;
struct CachedTicket;
struct TicketGridColumn;
struct TrackerField;

namespace SmatchetFieldIconRender {

/**
 * DR28 backoff decision (pure, dependency-free so it is unit-testable without the icon/HTTP rig).
 * Given whether a prior fetch/resolve failure was recorded for a candidate, when that failure
 * happened, the current time and the backoff window (all as steady-clock milliseconds), returns
 * true when a fresh attempt is warranted and false while the candidate is still within backoff.
 * Callers use this to keep an unresolvable icon from re-issuing a multi-second HTTP GET every frame.
 */
inline bool ShouldAttemptIconResolve(bool haveNegativeEntry, long long lastFailureMs, long long nowMs,
                                     long long backoffMs) {
    if (!haveNegativeEntry || backoffMs <= 0) {
        return true;
    }
    return (nowMs - lastFailureMs) >= backoffMs;
}

/**
 * Draw icon-only for built-in Jira priority and Lua `register_field_icon_map` (read-only cells only).
 * Returns false to fall back to text / normal editors.
 * @param allowCellEdits when true: Lua icon maps are skipped (preserve editors); editable `priority`
 *   draws its icon in the combo row (via `TryGetInlineFieldIconTexture`) instead of full-cell here.
 */
bool TryDrawFieldValueIcon(const AppController& app, const std::string& fieldId, const TrackerField* field,
                           const std::string& rawValue, float availWidth, bool tooltipsEnabled, bool allowCellEdits);

/** Load inline icon texture for SingleSelect (Lua map or priority); does not submit ImGui items. */
bool TryGetInlineFieldIconTexture(const AppController& app, const TrackerField& field, const std::string& rawValue,
                                  SmatchetLoadedIconTexture& outIcon, std::string& outError);

/**
 * Test seam: replace the function workers use to fetch an icon URL (the production one is a capped cpr
 * GET). Pass an empty function to restore the production fetch. Thread-safe.
 */
void SetIconFetchFnForTest(SmatchetFieldIconDiskCache::FetchFn fn);

using IconClockFn = long long (*)();
/// Test seam: the millisecond clock the DR28 backoff and the priority negative memo read (production: steady_clock).
/// nullptr restores it. Thread-safe; `clock` is called from any thread.
void SetIconClockForTest(IconClockFn clock);

using IconTaskLauncherFn = void (*)(std::function<void()> task);
/// Test seam: how icon resolve tasks launch (production: LaunchBackgroundTask), so a test can drop a task unrun,
/// throw, or run it inline. nullptr restores it. Thread-safe.
void SetIconTaskLauncherForTest(IconTaskLauncherFn launcher);

/**
 * Test seam: the production fetch itself (one capped, no-redirect cpr GET of `url`), without the offline gate or
 * the replaceable slot, so a test can drive the streaming size cap against a loopback server. Does network I/O:
 * worker or test thread only.
 */
Result<SmatchetFieldIconDiskCache::IconBytes> ProductionFetchForTest(const std::string& url);

/**
 * Test seam: use `domain` instead of the saved tracker domain for priority icons: relative `iconUrl`s and slug
 * fallbacks resolve against it, and absolute ones are host-checked against it. Pass an empty string to restore the
 * saved configuration. Thread-safe.
 */
void SetPriorityIconDomainForTest(const std::string& domain);

/**
 * Deletes every downloaded field-icon file under `<user data>/cache/field_icons/` (best effort, other files
 * stay) and returns how many went. Does file I/O: worker only. Textures already resident stay until evicted;
 * a later request downloads again.
 */
std::size_t PurgeDiskCache();

/** Lua / scripting: draw an image that a script named: a URL on the configured Jira site, or a local file that
 *  `AppController::ResolveFieldIconAssetPath` accepts. */
bool DrawImagePathOrUrl(AppController& app, const std::string& pathOrUrl, float width, float height);

} // namespace SmatchetFieldIconRender
