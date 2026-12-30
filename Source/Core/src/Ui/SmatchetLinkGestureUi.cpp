// SmatchetLinkGestureUi.cpp — the link gesture's stages, dialogs and paste hook (work item 02, design C4 and
// C9). A pasted or dropped text reaches the slot of Ui/SmatchetLinkGesture.h; applyPendingLinkGesture takes it at
// the top of the next Draw, plans it (Tracker/JiraLinkGesturePure.h) and moves it through consent, the wait for
// unsent grid edits, the view and pane request, and the wait for the pane, one step per frame.
//
// Trust: the text is someone else's. Only the plan's grammar-checked authority and keys reach the configuration,
// a dialog, a toast or the log; nothing is written or sent for an unknown site before the user picks Add site.
// The dialogs only record the pick; the next top of Draw acts on it. This TU does not include AppController.h:
// the steps that need it live in SmatchetGridPaneWindows.cpp. UI thread only.

#include "SmatchetUI.h"

#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "GridPane.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "SmatchetPreferencesUi_detail.h"
#include "SmatchetUiSession.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Ui/DialogKeysPure.h"
#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/SmatchetLinkGestureTrackers.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace lg = smatchet::linkgesture;
namespace jl = smatchet::jira_links;

namespace {

constexpr double kAddSiteArmSeconds = 0.25;
constexpr double kStageWaitSeconds = 2.0;
constexpr double kFirstFetchWatchSeconds = 120.0;
constexpr float kDialogWidth = 520.0f;
const char* const kJiraBackend = "Jira";

smatchet::ui::DialogScopeState s_siteDialog;
smatchet::ui::DialogScopeState s_authDialog;
/// The site dialog is to be opened at the end of this frame's Draw (the stage just became AwaitConsent).
bool s_openSiteDialog = false;
/// The site dialog was opened and is not known to be closed; a frame that finds it closed with no pick is Cancel.
bool s_siteDialogShown = false;
bool s_authDialogShown = false;
/// The ImGui context the paste hooks are registered on; cleared by its Shutdown hook.
ImGuiContext* s_pasteHookContext = nullptr;

/// Jira's title until another tracker's view is planned.
const char* ToastTitle(const lg::Session& s) {
    return lg::GestureToastTitle(s.opened.BackendKey.empty() ? std::string(kJiraBackend) : s.opened.BackendKey);
}

/// The view in `s.opened` is one of GitHub, Linear or Plane.
bool OpensOtherTracker(const lg::Session& s) {
    return !s.opened.BackendKey.empty() && s.opened.BackendKey != kJiraBackend;
}

const char* WritesPendingText() {
    return SmatchetLocalization::T("link_gesture.toast.edits_pending",
                                   "Changes are still being sent to the tracker, so the Jira site was not changed "
                                   "and the links were not opened. Try again in a moment.");
}

const char* PaneFailedText() {
    return SmatchetLocalization::T("link_gesture.toast.pane_failed",
                                   "The view for these links could not be opened in a new pane.");
}

std::string SiteDialogTitle() {
    return SmatchetLocalization::WindowTitle("link_gesture.site.title", "Open Jira links", "LinkGestureSite");
}

std::string AuthDialogTitle() {
    return SmatchetLocalization::WindowTitle("link_gesture.auth.title", "Jira did not accept the account",
                                             "LinkGestureAuth");
}

bool PopupOpen(const std::string& title) {
    return ::ImGui::IsPopupOpen(SmatchetLocalization::WindowTitleFromSource(title.c_str()));
}

/// Closes the popup with this title, and any popup above it, when it is open. For a dialog whose state is
/// reset on a path that does not draw it: ImGui keeps an undrawn modal on its stack, where it still counts as
/// an open modal (shortcuts stay muted, a paste or a drop is refused).
void ClosePopupByTitle(const std::string& title) {
    ImGuiContext& g = *::ImGui::GetCurrentContext();
    const ImGuiID id = ::ImGui::GetID(SmatchetLocalization::WindowTitleFromSource(title.c_str()));
    for (int i = 0; i < g.OpenPopupStack.Size; ++i) {
        if (g.OpenPopupStack[i].PopupId == id) {
            ::ImGui::ClosePopupToLevel(i, false);
            return;
        }
    }
}

/// Back to Idle. The first-fetch watches, a pending auth notice and a noted paste chord belong to no gesture in
/// progress, so they stay.
void ResetGesture(lg::Session& s) {
    std::vector<lg::FirstFetchWatch> watches = std::move(s.watches);
    lg::AuthNotice auth = std::move(s.auth);
    const bool chordPending = s.pasteChordPending;
    const bool chordEligible = s.pasteEligible;
    s = lg::Session();
    s.watches = std::move(watches);
    s.auth = std::move(auth);
    s.pasteChordPending = chordPending;
    s.pasteEligible = chordEligible;
    s_openSiteDialog = false;
}

std::string SiteAddedLine(const std::string& authority) {
    return SmatchetLocalization::Format("link_gesture.toast.site_added",
                                        "Added %s as an additional Jira site that signs in with the first "
                                        "site's account.",
                                        authority.c_str());
}

/// Ends the gesture with a warning. A site this gesture already added stays configured, so the toast says so.
void EndWithWarning(lg::Session& s, const std::string& text) {
    std::string msg = text;
    if (s.siteAdded) {
        msg += '\n';
        msg += SiteAddedLine(s.plan.Authority);
    }
    SmatchetToastManager::Instance().Push(ToastTitle(s), msg, ToastType::Warning, s.siteAdded ? 8000 : 6000);
    ResetGesture(s);
}

bool NeedsConsent(const lg::Session& s) {
    return s.plan.Action == jl::SiteAction::PreferencesOnly ||
           (s.plan.Action == jl::SiteAction::OfferAddSite && s.consentedAuthority != s.plan.Authority);
}

bool NeedsSiteSwitch(const jl::GesturePlan& plan) {
    return plan.Action == jl::SiteAction::SwitchToKnown || plan.Action == jl::SiteAction::OfferAddSite;
}

void EnterConsent(lg::Session& s) {
    s.stage = lg::Stage::AwaitConsent;
    s.consent = lg::Consent::None;
    s_openSiteDialog = true;
}

/// The two-second bound starts at the first wait of the gesture and is not renewed by a later one.
void EnterDrain(lg::Session& s, double now) {
    s.stage = lg::Stage::AwaitEditsDrain;
    if (s.drainDeadline <= 0) {
        s.drainDeadline = now + kStageWaitSeconds;
    }
}

void EnterCommit(lg::Session& s, double now) {
    s.stage = lg::Stage::Commit;
    s.commitDeadline = now + kStageWaitSeconds;
}

void RouteAfterPlan(lg::Session& s, double now) {
    if (s.plan.Action == jl::SiteAction::None) {
        ResetGesture(s);
    } else if (NeedsConsent(s)) {
        EnterConsent(s);
    } else if (NeedsSiteSwitch(s.plan)) {
        EnterDrain(s, now);
    } else {
        EnterCommit(s, now);
    }
}

/// The distinct project keys of the bare keys, in first-seen order: what the lookup is asked about.
std::vector<std::string> AskedProjects(const jl::ParsedLinks& parsed) {
    std::vector<std::string> projects;
    for (const std::string& key : parsed.BareKeys) {
        const std::string project = jl::ProjectOfKey(key);
        if (std::find(projects.begin(), projects.end(), project) == projects.end()) {
            projects.push_back(project);
        }
    }
    return projects;
}

/// The one warning of a text of bare keys that opened nothing (spec B6.6), or nothing for any other text.
void WarnAboutUnplacedKeys(const lg::Session& s) {
    const lg::BareKeyWarning warning =
        lg::ChooseBareKeyWarning(s.parsed.BareKeysOnly, s.plan.Keys.size(), s.bareKeysNotOpened, s.projectsUnchecked);
    if (warning == lg::BareKeyWarning::None) {
        return;
    }
    const std::string& project = s.bareKeyUnknownProject;
    const std::string msg =
        warning == lg::BareKeyWarning::Unchecked
            ? SmatchetLocalization::Format("link_gesture.toast.keys_unchecked_project",
                                           "Could not check which Jira site has the project %s (the lookup was not "
                                           "answered). Try again when the tracker is online.",
                                           project.c_str())
            : SmatchetLocalization::Format("link_gesture.toast.keys_unknown_project",
                                           "No Jira site you use is known to have the project %s. Open a view of "
                                           "that project once and Smatchet will know it.",
                                           project.c_str());
    SmatchetToastManager::Instance().Push(ToastTitle(s), msg, ToastType::Warning, 8000);
}

/// Nothing opens: says why the links of the other trackers in the text were left out, if it had any.
void WarnAboutTrackerLinks(const lg::Session& s) {
    const std::string text = lg::LeftOutTrackerLines(s);
    if (!text.empty()) {
        SmatchetToastManager::Instance().Push(lg::GestureToastTitle(std::string()), text, ToastType::Warning, 8000);
    }
}

/// Plans the parsed text against the live configuration and routes it, or ends the gesture when nothing opens.
void PlanAndRoute(UiDrawSession& d, double now) {
    lg::Session& s = d.linkGesture;
    s.plan = jl::PlanGesture(s.parsed, lg::BuildSiteTable(d.cfg));
    const char* what = s.source == lg::Source::Drop ? "drop" : "paste";
    if (s.plan.Action == jl::SiteAction::None) {
        LOG_DEBUG("link gesture: %s held no Jira link and no bare key of a known project (%zu not opened)", what,
                  s.bareKeysNotOpened);
        WarnAboutUnplacedKeys(s);
        WarnAboutTrackerLinks(s);
        ResetGesture(s);
        return;
    }
    LOG_INFO("link gesture: %s with %zu Jira link(s), %zu key(s) kept, %zu bare key(s) not opened, action %d", what,
             s.parsed.Links.size(), s.plan.Keys.size(), s.bareKeysNotOpened, static_cast<int>(s.plan.Action));
    RouteAfterPlan(s, now);
}

void StartGesture(UiDrawSession& d, double now) {
    std::string text;
    lg::Source source = lg::Source::Paste;
    bool truncated = false;
    if (!smatchet::ui::TakeLinkText(text, source, truncated)) {
        return;
    }
    lg::Session& s = d.linkGesture;
    ResetGesture(s);
    s.source = source;
    const GridPane* const focused = FindGridPaneById(d.gridPanes, d.focusedPaneId);
    if (lg::ReadGestureText(s, d.cfg, focused == nullptr ? d.cfg.TrackerType : focused->backendKey, text, truncated)) {
        EnterCommit(s, now); // no site to switch and nothing to ask
        return;
    }
    if (!s.parsed.BareKeys.empty() && lg::BuildSiteTable(d.cfg).Sites.empty()) {
        // No Jira site is set up, so a bare key has nothing to open on (spec B6.3): the text is read as it was
        // before bare keys, links only, and no lookup or warning follows.
        s.parsed.BareKeys.clear();
        s.parsed.BareKeysOnly = false;
        s.parsed.BareKeyCapHit = false;
    }
    if (!s.parsed.BareKeys.empty()) {
        // Which site has the project of a bare key is read off the UI thread; plan once it answers (design C10.4).
        LOG_INFO("link gesture: %s with %zu bare key(s), %zu Jira link(s); looking up their projects",
                 source == lg::Source::Drop ? "drop" : "paste", s.parsed.BareKeys.size(), s.parsed.Links.size());
        s.stage = lg::Stage::AwaitProjects;
        s.projectsStartedAt = now;
        s.projectsDeadline = now + lg::kProjectWaitSeconds;
        return;
    }
    PlanAndRoute(d, now);
}

/// Ends the AwaitProjects stage: resolves the bare keys against what the lookup learned (nothing, when it timed
/// out), then plans and routes as for any other text.
void FinishProjects(UiDrawSession& d, double now, bool timedOut) {
    lg::Session& s = d.linkGesture;
    std::vector<jl::SiteProjects> known;
    bool unchecked = timedOut;
    if (!timedOut && s.projects) { // Done was read with acquire: the worker has finished writing
        known = s.projects->Sites;
        unchecked = s.projects->Offline || s.projects->ReadFailed;
    }
    s.projects.reset(); // the worker keeps its own handle; a late answer is ignored
    const jl::BareKeyResolution resolved = jl::ResolveBareKeys(s.parsed, lg::BuildSiteTable(d.cfg), known);
    s.bareKeysNotOpened = resolved.NotOpened;
    s.bareKeyUnknownProject = resolved.FirstUnknownProject;
    s.projectsUnchecked = unchecked;
    if (timedOut) {
        LOG_INFO("link gesture: the project lookup did not answer in %.0f s", lg::kProjectWaitSeconds);
    }
    PlanAndRoute(d, now);
}

/// One frame of the AwaitProjects stage: the cue after 0.3 s of a live list, then the answer or the deadline.
void StepProjects(UiDrawSession& d, double now) {
    lg::Session& s = d.linkGesture;
    const bool done = s.projects && s.projects->Done.load(std::memory_order_acquire);
    switch (lg::StepProjectWait(done, now, s.projectsDeadline)) {
    case lg::ProjectWait::Ready:
        FinishProjects(d, now, false);
        return;
    case lg::ProjectWait::TimedOut:
        FinishProjects(d, now, true);
        return;
    case lg::ProjectWait::Waiting:
        break;
    }
    const bool live = s.projects && s.projects->LiveAsked.load(std::memory_order_acquire);
    if (!lg::ProjectCueDue(s.parsed.BareKeysOnly, live, s.projectsCueShown, now, s.projectsStartedAt)) {
        return;
    }
    s.projectsCueShown = true;
    const std::string key = s.parsed.BareKeys.empty() ? std::string() : s.parsed.BareKeys.front();
    SmatchetToastManager::Instance().Push(ToastTitle(s),
                                          SmatchetLocalization::Format("link_gesture.toast.keys_looking_up",
                                                                       "Looking up the project of %s\xE2\x80\xA6",
                                                                       key.c_str()),
                                          ToastType::Info, 3000);
}

void ApplyConsent(UiDrawSession& d, double now) {
    lg::Session& s = d.linkGesture;
    switch (s.consent) {
    case lg::Consent::None:
        return;
    case lg::Consent::Cancel:
        WarnAboutTrackerLinks(s);
        ResetGesture(s);
        return;
    case lg::Consent::OpenPreferences:
        OpenPreferencesAtJiraSite(d, s.plan.Authority);
        WarnAboutTrackerLinks(s);
        ResetGesture(s);
        return;
    case lg::Consent::AddSite:
        if (s.plan.Action != jl::SiteAction::OfferAddSite) {
            ResetGesture(s);
            return;
        }
        s.consentedAuthority = s.plan.Authority;
        s.consent = lg::Consent::None;
        EnterDrain(s, now);
        return;
    }
}

void StepDrain(lg::Session& s, double now, bool switchSafe) {
    if (switchSafe) {
        EnterCommit(s, now);
    } else if (now > s.drainDeadline) {
        EndWithWarning(s, WritesPendingText());
    }
}

/// Appends the consented site: the plan still offers it (unknown, Cloud, the first site Cloud with an account),
/// and the host normaliser of the configuration agrees it is unknown. Empty e-mail and token: it inherits.
bool AddConsentedSite(UiDrawSession& d) {
    const std::string authority = d.linkGesture.plan.Authority;
    if (smatchet::jira_backends::FindByHost(d.cfg, authority) != nullptr) {
        return false;
    }
    JiraBackendInstance site;
    site.Domain = authority;
    if (!smatchet::jira_backends::AddExtra(d.cfg, site)) {
        return false;
    }
    PreferencesNoteJiraSiteAdded(d, authority);
    MarkPrefsDirty(d);
    LOG_INFO("link gesture: added Jira site %s, signing in with the first site's account", authority.c_str());
    d.linkGesture.siteAdded = true;
    return true;
}

/// The stored Domain of the known site to switch to. The planner's authority match and the configuration's own
/// host lookup must name the same row, or the switch could land on another one.
bool KnownSiteDomain(const TrackerConfig& cfg, const jl::GesturePlan& plan, std::string& outDomain) {
    if (plan.SiteIndex < 0 || static_cast<std::size_t>(plan.SiteIndex) >= cfg.JiraBackends.size()) {
        return false;
    }
    const JiraBackendInstance& row = cfg.JiraBackends[static_cast<std::size_t>(plan.SiteIndex)];
    if (smatchet::jira_backends::FindByHost(cfg, row.Domain) != &row) {
        return false;
    }
    outDomain = row.Domain;
    return true;
}

/// Commit for GitHub, Linear and Plane: the settings must still name the place the view was planned for.
bool CheckTrackerPlace(const UiDrawSession& d, lg::Session& s) {
    if (lg::PlaceStillSet(s.opened, d.cfg)) {
        return true;
    }
    EndWithWarning(s, lg::PlaceChangedText());
    return false;
}

/// Commit, up to the view: waits for a free pane request and a focused pane, plans again against the live
/// configuration, and adds or checks the site. True with `outDomain` ("" for the active site) when the view and
/// pane may now be made.
bool PrepareCommit(UiDrawSession& d, double now, bool switchSafe, std::string& outDomain) {
    lg::Session& s = d.linkGesture;
    const bool paneFree = d.paneAddRequest.sourceId.empty() && !d.focusedPaneId.empty() &&
                          FindGridPaneById(d.gridPanes, d.focusedPaneId) != nullptr;
    if (!paneFree) {
        if (now > s.commitDeadline) {
            EndWithWarning(s, PaneFailedText());
        }
        return false;
    }
    outDomain.clear();
    if (OpensOtherTracker(s)) {
        return CheckTrackerPlace(d, s);
    }
    s.plan = jl::PlanGesture(s.parsed, lg::BuildSiteTable(d.cfg));
    if (s.plan.Action == jl::SiteAction::None && s.plan.BareKeysDropped > 0) {
        // The configuration changed while the gesture waited and every key it had placed lost its site.
        EndWithWarning(s,
                       SmatchetLocalization::Format("link_gesture.toast.keys_not_opened",
                                                    "%d issue key(s) were not opened: no project known on this site.",
                                                    static_cast<int>(s.plan.BareKeysDropped)));
        return false;
    }
    if (s.plan.Action == jl::SiteAction::None || NeedsConsent(s)) {
        RouteAfterPlan(s, now);
        return false;
    }
    if (NeedsSiteSwitch(s.plan) && !switchSafe) {
        EnterDrain(s, now);
        return false;
    }
    bool ok = true;
    if (s.plan.Action == jl::SiteAction::OfferAddSite) {
        ok = AddConsentedSite(d);
        outDomain = s.plan.Authority;
    } else if (s.plan.Action == jl::SiteAction::SwitchToKnown) {
        ok = KnownSiteDomain(d.cfg, s.plan, outDomain);
    } else {
        // No switch: the site the requests go to (the live Domain) must be the one the links name. The two
        // differ while an edited first-site domain is not saved yet.
        ok = jl::ConfiguredSiteAuthority(d.cfg.Domain) == s.plan.Authority;
    }
    if (!ok) {
        EndWithWarning(s, PaneFailedText());
        return false;
    }
    s.opened = lg::OpenedView();
    s.opened.BackendKey = kJiraBackend;
    s.opened.Query = s.plan.Jql;
    s.opened.Label = s.plan.Authority;
    s.opened.Keys = s.plan.Keys;
    return true;
}

void IssuePaneRequest(UiDrawSession& d, const std::string& viewId, bool viewReused, const std::string& domain) {
    lg::Session& s = d.linkGesture;
    if (viewId.empty()) {
        EndWithWarning(s, PaneFailedText());
        return;
    }
    // A retry finds the view the first attempt made; the toast reports what the first attempt found.
    if (s.commitAttempts == 0) {
        s.viewReused = viewReused;
    }
    ++s.commitAttempts;
    s.viewId = viewId;
    s.siteSwitched = s.siteSwitched || !domain.empty();
    d.lastPaneAddCreatedId.clear();
    d.paneAddRequest.sourceId = d.focusedPaneId;
    d.paneAddRequest.targetBackendKey = s.opened.BackendKey;
    d.paneAddRequest.targetViewId = viewId;
    d.paneAddRequest.targetJiraDomain = domain;
    d.paneAddRequest.viewIsFixed = true;
    s.stage = lg::Stage::AwaitPane;
}

std::string JoinHosts(const std::vector<std::string>& hosts) {
    std::string out;
    for (const std::string& h : hosts) {
        if (!out.empty()) {
            out += ", ";
        }
        out += h;
    }
    return out;
}

/// The one message of a completed gesture for Jira (B5.1): what opened where, and what was left out.
void PushResultToast(const lg::Session& s) {
    const jl::GesturePlan& p = s.plan;
    const char* host = p.Authority.c_str();
    std::string msg = SmatchetLocalization::Format("link_gesture.toast.opened", "Opened %d issue link(s) on %s.",
                                                   static_cast<int>(p.Keys.size()), host);
    auto addLine = [&msg](const char* line) {
        msg += '\n';
        msg += line;
    };
    if (s.viewReused) {
        addLine(SmatchetLocalization::T("link_gesture.toast.reused", "Reused the saved view for these links."));
    }
    if (s.siteAdded) {
        addLine(SiteAddedLine(p.Authority).c_str());
    } else if (s.siteSwitched) {
        addLine(SmatchetLocalization::Format("link_gesture.toast.site_switched",
                                             "The active Jira site is now %s, for every Jira pane.", host));
    }
    const std::size_t keysLeft = s.bareKeysNotOpened + p.BareKeysDropped;
    const std::size_t webLinks = lg::OtherWebLinks(s);
    const std::string trackerLines = lg::LeftOutTrackerLines(s);
    const bool leftOut = p.OtherSiteLinks > 0 || p.KeysOverCap > 0 || webLinks > 0 || p.TextTruncated || p.UrlCapHit ||
                         keysLeft > 0 || s.parsed.BareKeyCapHit || !trackerLines.empty();
    if (p.OtherSiteLinks > 0) {
        const std::string hosts = JoinHosts(p.OtherSiteHosts);
        addLine(SmatchetLocalization::Format("link_gesture.toast.other_sites",
                                             "%d link(s) on other sites were not opened: %s.",
                                             static_cast<int>(p.OtherSiteLinks), hosts.c_str()));
    }
    if (p.KeysOverCap > 0) {
        addLine(SmatchetLocalization::Format("link_gesture.toast.over_cap",
                                             "%d more issue key(s) did not fit in one view.",
                                             static_cast<int>(p.KeysOverCap)));
    }
    if (!trackerLines.empty()) {
        addLine(trackerLines.c_str());
    }
    if (webLinks > 0) {
        addLine(SmatchetLocalization::Format("link_gesture.toast.not_jira", "%d link(s) were not Jira issue links.",
                                             static_cast<int>(webLinks)));
    }
    if (keysLeft > 0) {
        addLine(SmatchetLocalization::Format("link_gesture.toast.keys_not_opened",
                                             "%d issue key(s) were not opened: no project known on this site.",
                                             static_cast<int>(keysLeft)));
    }
    if (p.TextTruncated) {
        addLine(SmatchetLocalization::T("link_gesture.toast.truncated", "Only the first 64 KiB of the text was read."));
    }
    if (p.UrlCapHit) {
        addLine(SmatchetLocalization::T("link_gesture.toast.url_cap", "Only the first 200 links were read."));
    }
    if (s.parsed.BareKeyCapHit) {
        addLine(SmatchetLocalization::T("link_gesture.toast.key_cap",
                                        "Only the first 200 issue keys without a link were read."));
    }
    SmatchetToastManager::Instance().Push(ToastTitle(s), msg, leftOut ? ToastType::Warning : ToastType::Success,
                                          leftOut ? 8000 : 5000);
}

void PushTrackerResultToast(const lg::Session& s) {
    const lg::ToastText toast = lg::OpenedTrackerText(s);
    SmatchetToastManager::Instance().Push(ToastTitle(s), toast.Text,
                                          toast.LeftOut ? ToastType::Warning : ToastType::Success,
                                          toast.LeftOut ? 8000 : 5000);
}

void PushWatch(lg::Session& s, const std::string& paneId, double now) {
    lg::FirstFetchWatch w;
    w.PaneId = paneId;
    w.ViewId = s.viewId;
    w.BackendKey = s.opened.BackendKey;
    w.Query = s.opened.Query;
    w.Authority = s.opened.Label;
    w.Keys = s.opened.Keys;
    w.SiteAdded = s.siteAdded;
    w.Deadline = now + kFirstFetchWatchSeconds;
    if (s.watches.size() >= lg::kMaxWatches) {
        s.watches.erase(s.watches.begin());
    }
    s.watches.push_back(std::move(w));
}

/// AwaitPane: the frame after the request, the pane it made is checked against the view and the planned site.
void StepAwaitPane(UiDrawSession& d, double now) {
    lg::Session& s = d.linkGesture;
    if (!d.paneAddRequest.sourceId.empty()) {
        if (now > s.commitDeadline) {
            EndWithWarning(s, PaneFailedText());
        }
        return;
    }
    GridPane* const pane =
        d.lastPaneAddCreatedId.empty() ? nullptr : FindGridPaneById(d.gridPanes, d.lastPaneAddCreatedId);
    if (pane == nullptr || pane->viewId != s.viewId || pane->backendKey != s.opened.BackendKey) {
        // Another pane request (a "+" click) took the slot that frame, or the request was dropped because a
        // tracker write appeared before the site switch: try once more.
        if (s.commitAttempts < 2) {
            EnterCommit(s, now);
        } else {
            EndWithWarning(s, s.switchDeferred ? WritesPendingText() : PaneFailedText());
        }
        return;
    }
    if (s.siteSwitched && jl::ConfiguredSiteAuthority(d.cfg.Domain) != s.plan.Authority) {
        EndWithWarning(s, SmatchetLocalization::T("link_gesture.toast.switch_failed",
                                                  "The active Jira site could not be changed, so the view shows the "
                                                  "site that was already active."));
        return;
    }
    if (OpensOtherTracker(s) && !CheckTrackerPlace(d, s)) {
        pane->open = false; // its view would only say that it belongs to another place
        return;
    }
    LOG_INFO("link gesture: opened %zu key(s) on %s", s.opened.Keys.size(), s.opened.Label.c_str());
    if (OpensOtherTracker(s)) {
        PushTrackerResultToast(s);
    } else {
        PushResultToast(s);
    }
    PushWatch(s, pane->id, now);
    ResetGesture(s);
}

/// The mobile layout draws neither dialog, so one left open by the desktop layout is closed here.
void DiscardForMobile(lg::Session& s) {
    std::string text;
    lg::Source source = lg::Source::Paste;
    bool truncated = false;
    if (smatchet::ui::TakeLinkText(text, source, truncated)) {
        LOG_DEBUG("link gesture: %zu byte(s) ignored in the mobile layout", text.size());
    }
    if (s_siteDialogShown) {
        ClosePopupByTitle(SiteDialogTitle());
        s_siteDialogShown = false;
    }
    if (s_authDialogShown) {
        ClosePopupByTitle(AuthDialogTitle());
        s_authDialogShown = false;
        s.auth = lg::AuthNotice();
    }
    if (s.stage != lg::Stage::Idle) {
        ResetGesture(s);
    }
}

void DrawWrappedText(const char* text) {
    ::ImGui::PushTextWrapPos(::ImGui::GetCursorPosX() + kDialogWidth);
    ::ImGui::TextUnformatted(text);
    ::ImGui::PopTextWrapPos();
}

/// The sentence that explains the site dialog's variant. The host is a grammar-checked authority, passed as an
/// argument.
std::string SiteDialogExplanation(const jl::GesturePlan& plan) {
    const char* h = plan.Authority.c_str();
    switch (plan.Reason) {
    case jl::PreferencesReason::NotCloud:
        return SmatchetLocalization::Format(
            "link_gesture.site.not_cloud",
            "%s is not an Atlassian Cloud site. Smatchet does not send your saved API key to a site it cannot "
            "recognise as Atlassian's. You can add the site by hand in Preferences > Tracker.",
            h);
    case jl::PreferencesReason::FirstSiteNotCloud:
        return SmatchetLocalization::Format(
            "link_gesture.site.first_not_cloud",
            "Your first Jira site is not an Atlassian Cloud site, so its account is not reused for %s. You can give "
            "%s its own e-mail and API token in Preferences > Tracker.",
            h, h);
    case jl::PreferencesReason::NoFirstSite:
        return SmatchetLocalization::Format(
            "link_gesture.site.no_first_site",
            "Jira has no first site with a domain, an e-mail and an API token, so there is no account to reuse for "
            "%s. Set Jira up in Preferences > Tracker.",
            h);
    case jl::PreferencesReason::KnownWouldInherit:
        return SmatchetLocalization::Format(
            "link_gesture.site.known_inherits",
            "%s has no e-mail and API token of its own and is not an Atlassian Cloud site, so Smatchet does not "
            "switch to it from a link. Give it its own account in Preferences > Tracker.",
            h);
    case jl::PreferencesReason::AmbiguousSite:
        return SmatchetLocalization::Format(
            "link_gesture.site.ambiguous",
            "%s is set up more than once, or with another port, so Smatchet cannot tell which site the link means. "
            "Check the Jira sites in Preferences > Tracker.",
            h);
    case jl::PreferencesReason::None:
        break;
    }
    return SmatchetLocalization::Format("link_gesture.site.add_body",
                                        "Add %s as an additional Jira site that signs in with your first Jira "
                                        "site's account and API key?",
                                        h);
}

void DrawSiteDialogBody(const UiDrawSession& d) {
    const jl::GesturePlan& plan = d.linkGesture.plan;
    ::ImGui::TextUnformatted(SmatchetLocalization::T("link_gesture.site.host_label", "Site in the link:"));
    ::ImGui::Indent();
    ::ImGui::TextUnformatted(plan.Authority.c_str());
    ::ImGui::Unindent();
    const jl::SiteTable sites = lg::BuildSiteTable(d.cfg);
    if (!sites.Sites.empty() && !sites.Sites.front().Authority.empty()) {
        ::ImGui::TextUnformatted(SmatchetLocalization::Format(
            "link_gesture.site.first_site", "Your first Jira site: %s", sites.Sites.front().Authority.c_str()));
    }
    ::ImGui::Spacing();
    DrawWrappedText(SiteDialogExplanation(plan).c_str());
    if (plan.Action == jl::SiteAction::OfferAddSite) {
        ::ImGui::Spacing();
        DrawWrappedText(SmatchetLocalization::Format(
            "link_gesture.site.add_warning",
            "Anyone can create an Atlassian site. Once it is added, all Jira panes switch to %s and edits made "
            "there go to it. You can remove the site in Preferences > Tracker.",
            plan.Authority.c_str()));
    }
    ::ImGui::Spacing();
    if (::ImGui::Button(
            SmatchetLocalization::Label("link_gesture.btn.copy_host", "Copy host", "LinkGestureCopyHost"))) {
        ::ImGui::SetClipboardText(plan.Authority.c_str());
    }
    ::ImGui::Separator();
}

/// Cancel holds the keyboard in every variant, so Enter and Esc cancel; Add site arms a quarter second after the
/// dialog appeared.
smatchet::ui::ConfirmFooterSpec SiteDialogFooter(const lg::Session& s, double now) {
    const char* openPrefs = SmatchetLocalization::T("link_gesture.btn.open_prefs", "Open Preferences");
    if (s.plan.Action != jl::SiteAction::OfferAddSite) {
        return smatchet::ui::ConsentFooter(openPrefs);
    }
    smatchet::ui::ConfirmFooterSpec spec =
        smatchet::ui::ConsentFooter(SmatchetLocalization::T("link_gesture.btn.add_site", "Add site"));
    spec.AlternateLabel = openPrefs;
    spec.PrimaryEnabled = (now - s.dialogOpenedAt) >= kAddSiteArmSeconds;
    return spec;
}

void DrawSiteDialog(UiDrawSession& d) {
    lg::Session& s = d.linkGesture;
    if (s.stage != lg::Stage::AwaitConsent) {
        s_siteDialogShown = false;
        return;
    }
    const std::string title = SiteDialogTitle();
    if (s_openSiteDialog) {
        // Opening over another modal would close it; the dialog waits until that one is gone.
        if (smatchet::ui::AnyModalDialogOpen()) {
            return;
        }
        SmatchetLocalizedImGui::OpenPopup(title.c_str());
        s_openSiteDialog = false;
        s_siteDialogShown = true;
        s.dialogOpenedAt = ::ImGui::GetTime();
    } else if (s_siteDialogShown && s.consent == lg::Consent::None && !PopupOpen(title)) {
        // Closed from outside (another window took focus): the same as Cancel.
        s.consent = lg::Consent::Cancel;
        s_siteDialogShown = false;
        return;
    }
    if (!s_siteDialogShown) {
        return;
    }
    ::ImGui::SetNextWindowSize(ImVec2(kDialogWidth + 40.0f, 0.0f), ImGuiCond_Appearing);
    if (!smatchet::ui::BeginDialog(s_siteDialog, title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    DrawSiteDialogBody(d);
    const smatchet::dialogkeys::ConfirmPick pick =
        smatchet::ui::ConfirmFooter(s_siteDialog, SiteDialogFooter(s, ::ImGui::GetTime()));
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        s.consent = s.plan.Action == jl::SiteAction::OfferAddSite ? lg::Consent::AddSite : lg::Consent::OpenPreferences;
        ::ImGui::CloseCurrentPopup();
    } else if (pick == smatchet::dialogkeys::ConfirmPick::Alternate) {
        s.consent = lg::Consent::OpenPreferences;
        ::ImGui::CloseCurrentPopup();
    } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
        s.consent = lg::Consent::Cancel;
    }
    smatchet::ui::EndDialog(s_siteDialog);
}

void DrawAuthDialog(UiDrawSession& d) {
    lg::AuthNotice& notice = d.linkGesture.auth;
    if (!notice.Pending) {
        s_authDialogShown = false;
        return;
    }
    const std::string title = AuthDialogTitle();
    if (!s_authDialogShown) {
        if (smatchet::ui::AnyModalDialogOpen()) {
            return;
        }
        SmatchetLocalizedImGui::OpenPopup(title.c_str());
        s_authDialogShown = true;
    } else if (!PopupOpen(title)) {
        notice = lg::AuthNotice();
        s_authDialogShown = false;
        return;
    }
    ::ImGui::SetNextWindowSize(ImVec2(kDialogWidth + 40.0f, 0.0f), ImGuiCond_Appearing);
    if (!smatchet::ui::BeginDialog(s_authDialog, title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    const std::string authority = notice.Authority;
    DrawWrappedText(SmatchetLocalization::Format("link_gesture.auth.body",
                                                 "%s did not accept the e-mail and API token used for these links.",
                                                 authority.c_str()));
    if (notice.SiteAdded) {
        ::ImGui::Spacing();
        DrawWrappedText(SmatchetLocalization::T("link_gesture.auth.reused_key",
                                                "The key reused from your first Jira site was not accepted there. "
                                                "The site's row in Preferences > Tracker takes its own e-mail and "
                                                "API token."));
    }
    ::ImGui::Separator();
    smatchet::ui::ConfirmFooterSpec spec;
    spec.PrimaryLabel = SmatchetLocalization::T("link_gesture.btn.open_prefs", "Open Preferences");
    spec.CancelLabel = SmatchetLocalization::T("common.close", "Close");
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(s_authDialog, spec);
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        OpenPreferencesAtJiraSite(d, authority);
        ::ImGui::CloseCurrentPopup();
        notice = lg::AuthNotice();
    } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
        notice = lg::AuthNotice();
    }
    smatchet::ui::EndDialog(s_authDialog);
}

/// No grid pane reported focus this frame, or the one that did has no selection: Ctrl+V there is not a cell paste.
bool FocusedGridAllowsLinkPaste(const UiDrawSession& d) {
    if (d.paneWindowFocusedThisFrame.empty()) {
        return true;
    }
    const GridPane* pane = FindGridPaneById(d.gridPanes, d.paneWindowFocusedThisFrame);
    return pane == nullptr || lg::GridHasNoSelection(pane->gridState);
}

/// RenderPre: every window of the frame has drawn, so io.WantTextInput is final (plugin windows included). Reads
/// at most kMaxTextBytes + 1 bytes of the clipboard, so the slot can tell a longer text was cut. The platform
/// hands over the whole clipboard on this thread first, as it does for a text-field or grid paste; the read
/// happens only on the chord, never per frame, and cannot move to a worker (the platform call is UI-thread only).
void PostPasteIfEligible(lg::Session& s) {
    if (!s.pasteChordPending) {
        return;
    }
    const bool eligible = s.pasteEligible;
    s.pasteChordPending = false;
    s.pasteEligible = false;
    if (!eligible || ::ImGui::GetIO().WantTextInput || ::ImGui::GetTopMostPopupModal() != nullptr) {
        return;
    }
    const char* clip = ::ImGui::GetClipboardText();
    if (clip == nullptr) {
        return;
    }
    const std::size_t limit = jl::kMaxTextBytes + 1;
    std::size_t len = 0;
    while (len < limit && clip[len] != '\0') {
        ++len;
    }
    if (len > 0) {
        smatchet::ui::PostLinkTextPaste(std::string(clip, len), false);
    }
}

void LinkPasteRenderPreHook(ImGuiContext*, ImGuiContextHook* hook) {
    PostPasteIfEligible(static_cast<UiDrawSession*>(hook->UserData)->linkGesture);
}

// A context made later may get the address of the one going away.
void LinkPasteShutdownHook(ImGuiContext*, ImGuiContextHook*) { s_pasteHookContext = nullptr; }

void AddLinkPasteHook(ImGuiContext* ctx, ImGuiContextHookType type, ImGuiContextHookCallback callback, void* user) {
    ImGuiContextHook entry;
    entry.Type = type;
    entry.Callback = callback;
    entry.UserData = user;
    ::ImGui::AddContextHook(ctx, &entry);
}

void EnsureLinkPasteHooks(UiDrawSession& d) {
    ImGuiContext* const ctx = ::ImGui::GetCurrentContext();
    if (ctx == nullptr || ctx == s_pasteHookContext) {
        return;
    }
    AddLinkPasteHook(ctx, ImGuiContextHookType_RenderPre, &LinkPasteRenderPreHook, &d);
    AddLinkPasteHook(ctx, ImGuiContextHookType_Shutdown, &LinkPasteShutdownHook, nullptr);
    s_pasteHookContext = ctx;
}

} // namespace

void SmatchetUI::applyPendingLinkGesture(AppController& app, UiDrawSession& d) {
    lg::Session& s = d.linkGesture;
    if (d.effectiveUiMode == EffectiveUiMode::Mobile || d.mobileDockSeeded) {
        if (s.stage != lg::Stage::Idle || s_siteDialogShown || s_authDialogShown || smatchet::ui::LinkTextPending()) {
            DiscardForMobile(s);
        }
        return;
    }
    if (s.stage == lg::Stage::Idle && !smatchet::ui::LinkTextPending()) {
        return;
    }
    const double now = ::ImGui::GetTime();
    if (s.stage == lg::Stage::AwaitPane) {
        StepAwaitPane(d, now);
        return;
    }
    if (s.stage == lg::Stage::Idle) {
        StartGesture(d, now);
    }
    if (s.stage == lg::Stage::AwaitProjects) {
        if (!s.projects && !startLinkGestureProjectLookup(app, d, AskedProjects(s.parsed), s.parsed.BareKeysOnly)) {
            FinishProjects(d, now, true);
        } else {
            StepProjects(d, now);
        }
    }
    if (s.stage == lg::Stage::AwaitConsent) {
        ApplyConsent(d, now);
    }
    if (s.stage == lg::Stage::AwaitEditsDrain) {
        StepDrain(s, now, linkGestureSiteSwitchSafe(app, d));
    }
    if (s.stage != lg::Stage::Commit) {
        return;
    }
    std::string domain;
    if (!PrepareCommit(d, now, linkGestureSiteSwitchSafe(app, d), domain)) {
        return;
    }
    bool reused = false;
    const std::string viewId = addOrReuseLinkView(d, s.opened, reused);
    IssuePaneRequest(d, viewId, reused, domain);
}

void SmatchetUI::drawLinkGestureDialogs(UiDrawSession& d) {
    DrawSiteDialog(d);
    DrawAuthDialog(d);
}

void SmatchetUI::noteLinkGesturePasteChord(UiDrawSession& d) {
    EnsureLinkPasteHooks(d);
    lg::Session& s = d.linkGesture;
    const ImGuiIO& io = ::ImGui::GetIO();
    // A chord pressed into an armed shortcut capture is being bound, not pasted (#2719).
    if (!smatchet::ui::HotkeyCaptureArmedRecently() && (io.KeyCtrl || io.KeyShift) &&
        (::ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V) ||
         ::ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_Insert))) {
        s.pasteChordPending = true;
        s.pasteEligible = s.stage == lg::Stage::Idle && FocusedGridAllowsLinkPaste(d);
    }
    smatchet::ui::SetLinkTextDropAcceptable(s.stage == lg::Stage::Idle && !smatchet::ui::AnyModalDialogOpen());
}
