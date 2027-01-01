// User Info window — lifecycle + async fetch plumbing. Section draws live in
// SmatchetUserInfoUi_Sections.cpp (docs/plans/user-info-window.md, Slice 5).

#include "Ui/SmatchetUserInfoUi.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "P4Annotate.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Ui/P4ClPreview.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetLayoutBreakpoints.h"
#include "Ui/UserInfoTargetPure.h"
#include "Vcs/GitHubCommits.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <chrono>
#include <ctime>
#include <utility>

namespace {

smatchet::ui::DialogScopeState s_windowKeys; // for Esc; there is one User Info window

// The groups / members error while the tracker is offline (no request is sent; Retry tries again).
std::string OfflineLookupError() {
    return SmatchetLocalization::T("user_info.offline",
                                   "Not available offline \xE2\x80\x94 the tracker is unreachable.");
}

} // namespace

std::string SmatchetUserInfoUi::IsoDateUtcDaysAgo(int daysBack) {
    const std::time_t t = std::time(nullptr) - static_cast<std::time_t>(daysBack) * 86400;
    std::tm tmv = {};
#if defined(_WIN32)
    if (gmtime_s(&tmv, &t) != 0) {
        return std::string();
    }
#else
    if (gmtime_r(&t, &tmv) == nullptr) {
        return std::string();
    }
#endif
    char buf[16] = {};
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tmv) == 0) {
        return std::string();
    }
    return std::string(buf);
}

void SmatchetUserInfoUi::Open(UiDrawSession& d, const std::string& sourcePaneId, const std::string& displayName,
                              const std::string& email, const std::string& accountId) {
    d.userInfoSourcePaneId = sourcePaneId;
    d.userInfoDisplayName = displayName;
    d.userInfoEmail = email;
    d.userInfoAccountId = accountId;
    d.userInfoRequestPending = true;
    d.showUserInfo = true;
    d.requestUserInfoFocus = true;
}

void SmatchetUserInfoUi::DrawWindow(AppController& app, UiDrawSession& d, bool* open) {
    // Always poll, even hidden: in-flight workers must drain (and relaunch
    // flags fire) regardless of window visibility.
    pollFutures(app, d);
    if (open == nullptr || !*open) {
        if (wasOpen_) {
            closeCleanup(app);
            wasOpen_ = false;
        }
        s_windowKeys = smatchet::ui::DialogScopeState();
        return;
    }
    if (d.userInfoRequestPending) {
        adoptPendingRequest(app, d);
    } else {
        followSite(app, d);
        resumeInterruptedFetches(app, d);
    }
    wasOpen_ = true;
    SmatchetWindowExpand::BeginWindow(d, "User Info");
    if (!ImGui::Begin("User Info", open)) {
        s_windowKeys = smatchet::ui::DialogScopeState();
        ImGui::End();
        return;
    }
    SmatchetWindowExpand::DrawToggle(d);
    if (smatchet::ui::EscCloses(s_windowKeys)) {
        *open = false;
    }
    const bool narrow = ImGui::GetContentRegionAvail().x < smatchet::ui::kNarrowLayoutWidthPx;
    drawIdentitySection();
    if (!onSite_) {
        ImGui::TextWrapped("%s", SmatchetLocalization::T("user_info.other_site",
                                                         "This user is from another tracker site than the grid in use "
                                                         "now. What was loaded stays here; open a user from the "
                                                         "grid to look up someone on its site."));
    }
    drawVcsSection(app, d, narrow);
    drawActivitySection(app, d, narrow);
    drawGroupsSection(app, d);
    smatchet::ui::RememberWindowKeys(s_windowKeys);
    ImGui::End();
    if (!*open) {
        closeCleanup(app);
        wasOpen_ = false;
    }
}

void SmatchetUserInfoUi::CloseForAnotherLinearUser(AppController& app, UiDrawSession& d, bool& open) {
    if (isForAnotherLinearUser(app, d)) {
        forgetTarget(app, d);
        open = false;
    }
}

bool SmatchetUserInfoUi::isForAnotherLinearUser(const AppController& app, const UiDrawSession& d) const {
    const auto isOther = [&d](const std::string& key) {
        return !key.empty() && !smatchet::cache_keys::ShowsRowsOf(d.shownLinearRows, key);
    };
    return isOther(siteKey_) || (d.userInfoRequestPending && isOther(app.PaneCacheBackendKey(d.userInfoSourcePaneId)));
}

void SmatchetUserInfoUi::forgetTarget(AppController& app, UiDrawSession& d) {
    if (wasOpen_) {
        closeCleanup(app);
        wasOpen_ = false;
    }
    clearLists();
    siteKey_.clear();
    paneId_.clear();
    displayName_.clear();
    email_.clear();
    accountId_.clear();
    gitAuthor_.clear();
    supportsActivity_ = false;
    d.userInfoRequestPending = false;
    d.userInfoSourcePaneId.clear();
    d.userInfoDisplayName.clear();
    d.userInfoEmail.clear();
    d.userInfoAccountId.clear();
}

void SmatchetUserInfoUi::clearLists() {
    vcsInterrupted_ = false;
    activityInterrupted_ = false;
    groupsInterrupted_ = false;
    vcs_ = VcsPayload();
    activity_ = ActivityPayload();
    groups_ = GroupsPayload();
    vcsLoaded_ = false;
    activityLoaded_ = false;
    groupsLoaded_ = false;
    membersCache_.clear();
    membersErrors_.clear();
    membersReload_.Clear();
}

void SmatchetUserInfoUi::adoptPendingRequest(AppController& app, UiDrawSession& d) {
    d.userInfoRequestPending = false;
    appForShutdownCancel_ = &app;
    LatchShutdownCancelHook();
    // WS-A: signal any abandoned workers from the previous target (cooperative flag
    // + the backend's in-scan IO cancel for the OLD pane), then hand the new workers
    // a fresh (un-cancelled) flag. Workers still holding the OLD token copy keep
    // observing the cancelled flag and stop; the relaunched ones run against the new
    // flag.
    cancelGate_.SignalAndReset();
    paneId_ = d.userInfoSourcePaneId;
    siteKey_ = app.PaneCacheBackendKey(paneId_);
    onSite_ = true;
    displayName_ = d.userInfoDisplayName;
    email_ = d.userInfoEmail;
    accountId_ = d.userInfoAccountId;
    gitAuthor_ =
        smatchet::ui::GitAuthorOf(email_, accountId_, smatchet::cache_keys::CacheBackendKeyKind(siteKey_) == "GitHub");
    ++generation_;
    clearLists();
    annotateCfg_ = ConfigManager::LoadAnnotateAnalysis();
    supportsActivity_ = app.PaneSupportsActivity(paneId_);
    activityDayFilter_ = d.cfg.UserActivityDayWindow > 0 ? d.cfg.UserActivityDayWindow : 30;
    startVcsFetch(d);
    if (supportsActivity_) {
        startActivityFetch(app);
        startGroupsFetch(app);
    }
}

void SmatchetUserInfoUi::followSite(const AppController& app, const UiDrawSession& d) {
    const std::string shown = app.PaneCacheBackendKey(paneId_);
    if (shown != siteKey_ && smatchet::cache_keys::IsSameLinearSiteIdentified(d.cfg, siteKey_, shown)) {
        siteKey_ = shown; // the same Linear user, known by now
    }
    onSite_ = shown == siteKey_;
}

void SmatchetUserInfoUi::startVcsFetch(UiDrawSession& d) {
    if (vcsLoading_) {
        vcsRelaunch_ = true;
    } else {
        launchVcsFetch(d);
    }
}

void SmatchetUserInfoUi::startActivityFetch(AppController& app) {
    if (activityLoading_) {
        activityRelaunch_ = true;
    } else {
        launchActivityFetch(app);
    }
}

void SmatchetUserInfoUi::startGroupsFetch(AppController& app) {
    if (groupsLoading_) {
        groupsRelaunch_ = true;
    } else {
        launchGroupsFetch(app);
    }
}

void SmatchetUserInfoUi::resumeInterruptedFetches(AppController& app, UiDrawSession& d) {
    if (vcsInterrupted_) {
        startVcsFetch(d);
    }
    vcsInterrupted_ = false;
    if (!onSite_) {
        return; // these wait until the pane is back on the user's site
    }
    if (activityInterrupted_) {
        startActivityFetch(app);
    }
    if (groupsInterrupted_) {
        startGroupsFetch(app);
    }
    activityInterrupted_ = false;
    groupsInterrupted_ = false;
}

void SmatchetUserInfoUi::launchVcsFetch(UiDrawSession& d) {
    if (vcsLoading_) {
        return;
    }
    vcsLoading_ = true;
    const int gen = generation_;
    const int maxN = d.cfg.MaxUserChanges > 0 ? d.cfg.MaxUserChanges : 50;
    const int dayWindow = d.cfg.UserActivityDayWindow > 0 ? d.cfg.UserActivityDayWindow : 30;
    const std::string cutoff = IsoDateUtcDaysAgo(dayWindow);
    const std::string email = email_;
    const std::string gitAuthor = gitAuthor_;
    const AnnotateAnalysisConfig annotateCfg = annotateCfg_;
    const TrackerConfig cfg = d.cfg;
    const smatchet::ui::CancelToken cancel = cancelGate_.Token();
    vcsFuture_ = std::async(std::launch::async, [gen, maxN, cutoff, email, gitAuthor, annotateCfg, cfg, cancel]() {
        VcsPayload p;
        p.Gen = gen;
        // WS-A cooperative cancel: bail before the p4 round-trip if already abandoned. The p4 calls take the flag
        // too, so a running p4 is stopped instead of holding the join until its timeout (#3279).
        if (cancel.IsCancelled()) {
            return p;
        }
        // Prefer the authoritative email->login map from `p4 users` (the p4 login often
        // differs from the email local-part, e.g. "alexk" for "alexkonstantonis@gmail.com");
        // fall back to the naive local-part strip when p4 has no matching user.
        std::string p4User = P4UserForEmail(annotateCfg, email, cancel.Flag());
        if (p4User.empty()) {
            p4User = Vcs::P4UserFromEmail(email);
        }
        if (p4User.empty()) {
            p.P4Error = "No Perforce user (email unknown).";
        } else {
            Result<std::vector<P4ChangeSummary>> changesResult =
                P4ChangesForUser(annotateCfg, p4User, maxN, cancel.Flag());
            if (changesResult.has_value()) {
                const std::vector<P4ChangeSummary>& changes = changesResult.value();
                for (size_t i = 0; i < changes.size(); ++i) {
                    Vcs::VcsSubmission row = Vcs::FromP4Change(changes[i]);
                    if (Vcs::KeepOnOrAfterCutoff(row.Timestamp, cutoff)) {
                        p.P4Rows.push_back(std::move(row));
                    }
                }
            } else {
                p.P4Error = changesResult.error().empty() ? "p4 changes failed." : changesResult.error();
            }
        }
        // WS-A: skip the second (GitHub) round-trip when cancelled between IO chunks.
        if (cancel.IsCancelled()) {
            return p;
        }
        std::vector<Vcs::VcsSubmission> commits;
        std::string gitErr;
        if (Vcs::GitHubCommitsForUser(cfg, gitAuthor, maxN, commits, gitErr, cancel)) {
            for (size_t i = 0; i < commits.size(); ++i) {
                if (Vcs::KeepOnOrAfterCutoff(commits[i].Timestamp, cutoff)) {
                    p.GitRows.push_back(std::move(commits[i]));
                }
            }
            // Per-repo failures are non-fatal — keep partial rows, surface the note.
            p.GitError = gitErr;
        } else {
            p.GitError = gitErr.empty() ? "Git commit feed unavailable." : gitErr;
        }
        p.Unified = Vcs::MergeFeedsNewestFirst(p.P4Rows, p.GitRows);
        return p;
    });
}

void SmatchetUserInfoUi::launchActivityFetch(AppController& app) {
    if (activityLoading_ || !supportsActivity_) {
        return;
    }
    if (app.IsTrackerOffline()) {
        // Pillar 6: no request while offline. Activity already on screen stays under the error; Reload
        // tries again.
        activity_.Error = OfflineLookupError();
        activityLoaded_ = true;
        return;
    }
    activityLoading_ = true;
    // Previous worker has drained (activityLoading_ was false) — safe to reset.
    activityProgress_.Current.store(0);
    activityProgress_.Total.store(0);
    const int gen = generation_;
    const std::string dayFrom = IsoDateUtcDaysAgo(activityDayFilter_ > 0 ? activityDayFilter_ : 30);
    const std::string dayTo = IsoDateUtcDaysAgo(0);
    const std::string paneId = paneId_;
    const std::string siteKey = siteKey_;
    const std::string accountId = accountId_;
    AppController* appPtr = &app;
    TrackerActivityProgress* progress = &activityProgress_;
    const smatchet::ui::CancelToken cancel = cancelGate_.Token();
    activityFuture_ =
        std::async(std::launch::async, [gen, dayFrom, dayTo, paneId, siteKey, accountId, appPtr, progress, cancel]() {
            ActivityPayload p;
            p.Gen = gen;
            // WS-A (Pillar-3): if cancel was signalled before the worker started, return
            // WITHOUT dereferencing appPtr — the multi-second p4-annotate scan is the
            // #1150 shutdown-stall case. The scan polls the same token, so a later cancel ends
            // it from inside, whenever it comes (#3418).
            if (cancel.IsCancelled()) {
                p.Cancelled = true;
                return p;
            }
            Result<std::vector<TrackerActivityEntry>> r =
                appPtr->FetchPaneUserActivity(paneId, accountId, dayFrom, dayTo, std::string(), *progress, siteKey,
                                              [cancel]() { return cancel.IsCancelled(); });
            if (r.has_value()) {
                p.Entries = std::move(r.value());
            } else {
                p.Error = r.error().empty() ? "Activity fetch failed." : r.error();
                p.Cancelled = cancel.IsCancelled();
            }
            return p;
        });
}

void SmatchetUserInfoUi::launchGroupsFetch(AppController& app) {
    if (groupsLoading_ || !supportsActivity_) {
        return;
    }
    if (app.IsTrackerOffline()) {
        // Pillar 6: no request while offline; the section offers Retry.
        groups_.Error = OfflineLookupError();
        groupsLoaded_ = true;
        return;
    }
    groupsLoading_ = true;
    const int gen = generation_;
    const std::string paneId = paneId_;
    const std::string siteKey = siteKey_;
    const std::string accountId = accountId_;
    AppController* appPtr = &app;
    const smatchet::ui::CancelToken cancel = cancelGate_.Token();
    groupsFuture_ = std::async(std::launch::async, [gen, siteKey, paneId, accountId, appPtr, cancel]() {
        GroupsPayload p;
        p.Gen = gen;
        // WS-A (Pillar-3): bail before dereferencing appPtr if cancelled.
        if (cancel.IsCancelled()) {
            return p;
        }
        Result<std::vector<std::string>> r =
            appPtr->FetchPaneUserGroupNames(paneId, accountId, siteKey, [cancel]() { return cancel.IsCancelled(); });
        if (r.has_value()) {
            p.Names = std::move(r.value());
        } else {
            p.Error = r.error().empty() ? "Group lookup failed." : r.error();
        }
        return p;
    });
}

void SmatchetUserInfoUi::launchMembersFetch(AppController& app, const std::string& groupName) {
    const bool loaded = membersCache_.count(groupName) != 0 && !membersReload_.IsAsked(groupName);
    if (membersLoading_ || loaded || membersErrors_.count(groupName) != 0) {
        return;
    }
    if (app.IsTrackerOffline()) {
        membersErrors_[groupName] = OfflineLookupError(); // Pillar 6: no request; the group offers Retry
        membersReload_.Forget(groupName);
        return;
    }
    membersLoading_ = true;
    const bool forceReload = membersReload_.Begin(groupName);
    membersFetchGroup_ = groupName;
    const int gen = generation_;
    membersFetchGeneration_ = gen;
    const std::string paneId = paneId_;
    const std::string siteKey = siteKey_;
    AppController* appPtr = &app;
    const smatchet::ui::CancelToken cancel = cancelGate_.Token();
    membersFuture_ = std::async(std::launch::async, [gen, siteKey, paneId, groupName, forceReload, appPtr, cancel]() {
        MembersPayload p;
        p.Gen = gen;
        p.GroupName = groupName;
        // WS-A (Pillar-3): bail before dereferencing appPtr if cancelled.
        if (cancel.IsCancelled()) {
            return p;
        }
        Result<std::vector<TrackerUser>> r = appPtr->FetchPaneGroupMembers(paneId, groupName, forceReload, siteKey,
                                                                           [cancel]() { return cancel.IsCancelled(); });
        if (r.has_value()) {
            p.Members = std::move(r.value());
        } else {
            p.Error = r.error().empty() ? "Member lookup failed." : r.error();
        }
        return p;
    });
}

void SmatchetUserInfoUi::pollFutures(AppController& app, UiDrawSession& d) {
    P4ClPreview::ReapDetached();
    pollVcsFuture(d);
    pollActivityFuture(app);
    pollGroupsFuture(app);
    pollMembersFuture();
}

namespace {

/// Shared ready-check for the poll helpers: true when an in-flight future has a
/// result to adopt this frame.
template <typename T> bool FutureReady(bool loading, const std::future<T>& fut) {
    return loading && fut.valid() && fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

} // namespace

void SmatchetUserInfoUi::pollVcsFuture(UiDrawSession& d) {
    if (!FutureReady(vcsLoading_, vcsFuture_)) {
        return;
    }
    try {
        VcsPayload p = vcsFuture_.get();
        if (p.Gen == generation_) {
            vcs_ = std::move(p);
            vcsLoaded_ = true;
        }
    } catch (const std::exception& ex) {
        vcs_.P4Error = ex.what();
        vcsLoaded_ = true;
    } catch (...) { // catch-all-ok: worker exceptions surface as a section error, never crash the UI thread
        vcs_.P4Error = "VCS fetch failed (unknown error).";
        vcsLoaded_ = true;
    }
    vcsLoading_ = false;
    if (vcsRelaunch_) {
        vcsRelaunch_ = false;
        launchVcsFetch(d);
    }
}

void SmatchetUserInfoUi::pollActivityFuture(AppController& app) {
    if (!FutureReady(activityLoading_, activityFuture_)) {
        return;
    }
    try {
        if (smatchet::ui::AdoptUserActivity(activity_, activityFuture_.get(), generation_)) {
            activityLoaded_ = true;
        }
    } catch (const std::exception& ex) {
        activity_.Error = ex.what();
        activityLoaded_ = true;
    } catch (...) { // catch-all-ok: worker exceptions surface as a section error, never crash the UI thread
        activity_.Error = "Activity fetch failed (unknown error).";
        activityLoaded_ = true;
    }
    activityLoading_ = false;
    if (activityRelaunch_) {
        activityRelaunch_ = false;
        launchActivityFetch(app);
    }
}

void SmatchetUserInfoUi::pollGroupsFuture(AppController& app) {
    if (!FutureReady(groupsLoading_, groupsFuture_)) {
        return;
    }
    try {
        GroupsPayload p = groupsFuture_.get();
        if (p.Gen == generation_) {
            // Pillar 6: a failed refresh keeps the groups already on screen (same target), under its error.
            if (!p.Error.empty() && p.Names.empty()) {
                p.Names = std::move(groups_.Names);
            }
            groups_ = std::move(p);
            groupsLoaded_ = true;
        }
    } catch (const std::exception& ex) {
        groups_.Error = ex.what();
        groupsLoaded_ = true;
    } catch (...) { // catch-all-ok: worker exceptions surface as a section error, never crash the UI thread
        groups_.Error = "Group lookup failed (unknown error).";
        groupsLoaded_ = true;
    }
    groupsLoading_ = false;
    if (groupsRelaunch_) {
        groupsRelaunch_ = false;
        launchGroupsFetch(app);
    }
}

void SmatchetUserInfoUi::pollMembersFuture() {
    if (!FutureReady(membersLoading_, membersFuture_)) {
        return;
    }
    try {
        MembersPayload p = membersFuture_.get();
        if (p.Gen == generation_) {
            if (p.Error.empty()) {
                membersCache_[p.GroupName] = std::move(p.Members);
            } else {
                LOG_WARN("UserInfoUi: group members fetch failed group=%s: %s", p.GroupName.c_str(), p.Error.c_str());
                membersErrors_[p.GroupName] = p.Error;
            }
        }
    } catch (const std::exception& ex) {
        LOG_WARN("UserInfoUi: group members fetch threw: %s", ex.what());
        // Recorded like any failure: without an entry the group would relaunch the fetch every frame.
        if (membersFetchGeneration_ == generation_) {
            membersErrors_[membersFetchGroup_] = std::string("Member lookup failed: ") + ex.what();
        }
    } catch (...) { // catch-all-ok: worker exceptions become the group's error, never crash the UI thread
        LOG_WARN("UserInfoUi: group members fetch threw (unknown error)");
        if (membersFetchGeneration_ == generation_) {
            membersErrors_[membersFetchGroup_] = "Member lookup failed.";
        }
    }
    membersLoading_ = false;
    membersReload_.Finish();
    membersFetchGroup_.clear();
}

void SmatchetUserInfoUi::closeCleanup(AppController& app) {
    // WS-A: signal cooperative cancel so any in-flight worker stops at its next
    // check; ClearPaneUserActivity additionally unblocks the in-progress p4 scan
    // from inside FetchPaneUserActivity. The futures still drain (their destructors
    // join) but near-instantly. Reset() hands the next open a fresh flag.
    appForShutdownCancel_ = &app;
    LatchShutdownCancelHook();
    cancelGate_.SignalAndReset();
    // A cancelled worker still delivers its end, a `Cancelled` error or an answer that was already complete. The new
    // generation drops it, so it never reads as "none", and the sections it was for load again on the next open
    // (#3278). The same goes for the members of a group, which may be on screen from an earlier answer.
    ++generation_;
    membersReload_.CutShort();
    vcsInterrupted_ = vcsInterrupted_ || vcsLoading_;
    activityInterrupted_ = activityInterrupted_ || activityLoading_;
    groupsInterrupted_ = groupsInterrupted_ || groupsLoading_;
    vcsRelaunch_ = false;
    activityRelaunch_ = false;
    groupsRelaunch_ = false;
    P4ClPreview::DetachInFlight();
}

SmatchetUserInfoUi::~SmatchetUserInfoUi() {
    // App-shutdown path: SmatchetUI (owner of this object) is destroyed before
    // AppController, so appForShutdownCancel_ is still valid here. Signal cooperative
    // cancel + the backend's in-scan IO cancel BEFORE the std::async future members
    // destruct (their destructors block until the worker drains) — so the multi-second
    // p4 activity scan returns promptly and teardown does not stall (#1150). The join
    // itself is kept (the future destructors), preserving the no-UAF guarantee: a
    // cancelled worker returns before touching appPtr again, and appPtr outlives this.
    // No body needed: cancelGate_ is the LAST declared member, so
    // ~ShutdownCancelGate::Signal() (cancel + ClearPaneUserActivity via the latched
    // hook) runs first, and vcsFuture_/activityFuture_/groupsFuture_/membersFuture_
    // then destruct — joining fast — as the remaining members unwind.
}

void SmatchetUserInfoUi::LatchShutdownCancelHook() {
    // The backend's in-scan IO cancel for whichever pane is current when the gate
    // fires. Captures `this` (the gate is a member, so it cannot outlive the owner)
    // and re-reads paneId_/appForShutdownCancel_ at signal time rather than latching
    // a stale pane from an earlier retarget.
    cancelGate_.SetIoCancel([this]() {
        if (appForShutdownCancel_ != nullptr && !paneId_.empty()) {
            appForShutdownCancel_->ClearPaneUserActivity(paneId_);
        }
    });
}
