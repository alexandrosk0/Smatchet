#ifndef SMATCHET_SYNC_QUEUE_CREATE_OFFLINE_ASYNC_H
#define SMATCHET_SYNC_QUEUE_CREATE_OFFLINE_ASYNC_H

#include <future>
#include <string>

class AppController;
struct IssueCreateResult;
struct IssueDraft;

namespace smatchet {

/// AppController::QueueCreateOffline on a worker, for a click: the insert can wait seconds for the database. The
/// result carries the QueuedOfflineId, or the reason in Error with nothing queued. A `draft.QueuedAccount` that is set
/// is kept, and an empty `backendKey` is the focused pane's at the call. Call it on the UI thread; `app` joins the
/// worker before it is destroyed.
std::future<IssueCreateResult> QueueCreateOfflineAsync(AppController& app, const IssueDraft& draft,
                                                       const std::string& backendKey);

} // namespace smatchet

#endif // SMATCHET_SYNC_QUEUE_CREATE_OFFLINE_ASYNC_H
