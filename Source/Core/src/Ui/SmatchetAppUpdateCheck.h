#pragma once

// Start of the app-update check, shared by SmatchetUI (startup), the Help menu and Preferences > General.

class IAppMeta;
struct UiDrawSession;

namespace smatchet {
namespace ui_detail {

// Starts one update check on a worker; SmatchetUI::Draw takes the result. Does nothing while a check runs: the session
// has one future slot, and assigning over a running std::async future blocks the UI thread until that check ends.
// `meta` must outlive the check (DrainUiDrawSessionFuturesBeforeAppTeardown waits for it).
void StartAppUpdateCheck(UiDrawSession& d, const IAppMeta& meta, bool manual);

} // namespace ui_detail
} // namespace smatchet
