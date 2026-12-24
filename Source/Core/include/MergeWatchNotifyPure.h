#pragma once

#include "Ui/ToastHistoryPure.h"

#include <cstddef>
#include <string>

/**
 * Pure request-validation core of the merge-watch notify endpoint (gap map Tier 1 #6 — the
 * SECURITY_AUDIT.md-flagged localhost network listener). Byte-identical lift of the
 * POST /merge-watch/notify handler's parse → shape/type validation → state allow-list →
 * sanitize → toast-plan pipeline out of SmatchetMergeWatchNotifyServer.cpp, so the entire
 * attacker-reachable decision surface is doctestable without cpp-httplib / AppController /
 * the dispatcher. The server shell owns only transport: it maps the plan onto the httplib
 * response and posts the toast to the UI thread when `Ok`.
 *
 * Owner: core (merge-watcher Phase 4b). Test surface: tests/Core/MergeWatchNotifyPure.test.cpp.
 */
namespace MergeWatchNotifyPure {

/** Decision output for one request body: the exact HTTP response, plus the toast when Ok. */
struct NotifyPlan {
    bool Ok = false;
    int HttpStatus = 400;
    std::string ResponseBody; // exact JSON body the endpoint returns
    std::string Title;        // toast title (only when Ok)
    std::string Message;      // sanitized, length-capped toast message (only when Ok)
    ToastType Type = ToastType::Warning;
};

/**
 * Validate one attacker-controlled request body and produce the response + toast plan.
 * Never throws; every rejection is a 400 with a stable, input-free error body (except the
 * bad-JSON path, which embeds ParseBounded's own stable message).
 */
NotifyPlan PlanMergeWatchNotify(const std::string& body);

/** Largest request body the endpoint reads; a notification is a few hundred bytes. */
const std::size_t kMaxNotifyBodyBytes = 16u * 1024u;

/**
 * Whether the endpoint listens at all. It serves one developer tool (the merge-watcher daemon), so a
 * normal install opens no port for it: the user opts in by setting SMATCHET_MERGE_WATCH_NOTIFY to
 * 1, true, yes or on (any letter case, surrounding spaces ignored). `envValue` is that variable's
 * value, empty when unset.
 */
bool IsMergeWatchNotifyOptedIn(const std::string& envValue);

/**
 * True for a request a local tool sends: a loopback-literal Host (127.0.0.1, localhost or [::1], with
 * or without a port) and no Origin header. A web page open in the user's browser can reach a loopback
 * port; its request carries an Origin, and after DNS rebinding its own hostname in Host. Both are
 * refused, so a page cannot put text in the app's notifications.
 */
bool IsLocalToolRequest(const std::string& hostHeader, const std::string& originHeader);

} // namespace MergeWatchNotifyPure
