#pragma once

// CollaborationPreconditionPure — the error mapping shared by the AppController collaboration READ
// delegators (FetchIssueComments / FetchUserGroupNames / FetchPaneGroupMembers / …): a backend call's
// TrackerError becomes the user-facing message. Tracker WRITES (comments, worklogs, watchers) go
// through the pending-action queue instead (Sync/PendingActionQueueService.h), which owns their
// read-only / backend / capability checks. Pure, so the mapping is unit-tested without AppController.

#include "Config/CacheBackendKeyPure.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <string>

namespace smatchet {
namespace collab {

/// Fallback message for a failing TrackerError whose Detail is empty, so a failure never surfaces as
/// an empty, success-looking message.
inline const char* CollaborationErrorFallbackMessage() { return "Tracker collaboration request failed."; }

/// Maps a payload-bearing backend call (`Result<T, TrackerError>`) onto the AppController-facing
/// `Result<T>`: Ok passes the payload through by move; an error surfaces `err.Detail` (the fallback
/// when it is empty). The read delegators keep their backend / capability guards inline
/// (Collaboration() vs Activity(), no read-only gate); only this mapping is shared.
template <typename T> inline Result<T> CollaborationResultToResult(Result<T, TrackerError>&& backendResult) {
    if (backendResult.has_value()) {
        return Result<T>::Ok(std::move(backendResult.value()));
    }
    const std::string& detail = backendResult.error().Detail;
    if (detail.empty()) {
        return Result<T>::Err(std::string(CollaborationErrorFallbackMessage()));
    }
    return Result<T>::Err(detail);
}

/// The refusal decision of AppController::SearchUsersForBackendTyped: a pane-bound search runs only when the
/// pane's cache backend key equals the key the caller latched. An empty expected key never matches (nothing was
/// latched). `requestJiraSiteKey` is cache_keys::ActiveJiraSiteCacheKey of the config the request is sent with: the
/// Jira client takes its site and token from that config, and after a site switch the pane keeps its old key until
/// the running sync ends, so a Jira pane whose site differs from the config's is refused too. A refusal is
/// InvalidRequest, not Transport, so KeyedLookupCache does not read it as an outage.
inline TrackerError PaneBoundSearchPrecondition(const std::string& expectedCacheBackendKey,
                                                const std::string& paneCacheBackendKey,
                                                const std::string& requestJiraSiteKey) {
    if (expectedCacheBackendKey.empty() || expectedCacheBackendKey != paneCacheBackendKey) {
        return TrackerErrorInvalidRequest("The focused pane changed to another tracker site; search not sent.");
    }
    if (cache_keys::IsOffActiveJiraSite(paneCacheBackendKey, requestJiraSiteKey)) {
        return TrackerErrorInvalidRequest("The active Jira site changed; sync the pane before searching its people.");
    }
    return TrackerError::Ok();
}

} // namespace collab
} // namespace smatchet
