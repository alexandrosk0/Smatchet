// tracker_link_gesture.test.cpp — bucket E for the links of GitHub, Linear and Plane (work item 04): a paste or a drop
// that carries links of the repository, team or workspace that is set up opens them as a saved view in a new pane of
// that tracker; any other link is counted, and nothing is asked of any server about it.
//
// The app boots on link-gesture-basic.json, so its first pane is a Jira pane. The other trackers are
// NamedViewFakeClient (tests/support/), which records what it is asked. Runs from
// scripts/dev/test-ui-jira-link-gesture.sh with the Jira cases, whose sentinel token is every tracker's token here too,
// so the driver's log scan covers these runs.
#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "Config/JiraBackendInstancesPure.h"
#include "Config/LinearAccount.h"
#include "FakeNetworkSwitch.h"
#include "GridPane.h"
#include "NamedViewFakeClient.h"
#include "RequestedDomainLog.h"
#include "SmatchetUiSession.h"
#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/SmatchetToast.h"

#include "two_tracker_panes.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

// A check whose failure must stop the case: later lines depend on what it guards.
#define TRACKER_LINK_REQUIRE(cond)                                                                                     \
    do {                                                                                                               \
        const bool requireOk_ = static_cast<bool>(cond);                                                               \
        IM_CHECK_NO_RET(requireOk_);                                                                                   \
        if (!requireOk_) {                                                                                             \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

namespace {

namespace lg = smatchet::linkgesture;
using two_tracker::YieldUntil;

const char* const kGroup = "TrackerLinkGesture";
const char* const kPrimaryRef = "//Smatchet - Active Project";
const char* const kTitle = "Issue links";
const char* const kJiraHost = "lg-first.atlassian.net";
const char* const kSentinelEmail = "link-gesture-sentinel@example.invalid";
const char* const kSentinelToken = "SENTINEL-TOKEN-7f3a";

bool FixtureActive(ImGuiTestContext* ctx) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (fixture != nullptr && std::strstr(fixture, "link-gesture-basic") != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: fixture link-gesture-basic not active");
    return false;
}

bool GestureIdle() { return g_ui.linkGesture.stage == lg::Stage::Idle && !smatchet::ui::LinkTextPending(); }

const ToastHistoryEntry* LastToast(const char* title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    const auto it = std::find_if(history.rbegin(), history.rend(),
                                 [title](const ToastHistoryEntry& entry) { return entry.Title == title; });
    return it == history.rend() ? nullptr : &*it;
}

bool ToastHas(const char* title, const char* text) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    return std::any_of(history.begin(), history.end(), [title, text](const ToastHistoryEntry& entry) {
        return entry.Title == title && entry.Message.find(text) != std::string::npos;
    });
}

/// How often the issues of a named view were read from `place`.
long AskedFor(const char* place) {
    const std::vector<std::string> asked = smatchet_tests::RequestedDomainLog::Snapshot();
    return static_cast<long>(std::count(asked.begin(), asked.end(), std::string(place)));
}

std::set<std::string> RowIds(const std::string& paneId) {
    std::set<std::string> ids;
    const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
    if (pane != nullptr && pane->ticketsSnapshot) {
        for (const CachedTicket& row : *pane->ticketsSnapshot) {
            ids.insert(row.id);
        }
    }
    return ids;
}

/// The three trackers beside the Jira site, and what a case changed put back.
class Sandbox {
  public:
    explicit Sandbox(ImGuiTestContext* ctx) : ctx_(ctx), app_(SmatchetActiveUiTestAppController()) {}
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;

    bool Begin() {
        if (app_ == nullptr) {
            return false;
        }
        saved_ = g_ui.cfg;
        clipboard_ = ImGui::GetClipboardText() == nullptr ? "" : ImGui::GetClipboardText();
        SetUpTrackers(g_ui.cfg);
        ConfigManager::Save(g_ui.cfg);
        const bool live = YieldUntil(ctx_, [this] {
            g_ui.requestActiveProjectFocus = true;
            return g_ui.gridPanesLoaded && !g_ui.gridPanes.empty() && GestureIdle() && !app_->IsSyncPendingOrActive();
        });
        if (!live || !two_tracker::RetireClosedPanes(ctx_, *app_)) {
            return false;
        }
        homeId_ = g_ui.gridPanes.front().id;
        for (const GridPane& pane : g_ui.gridPanes) {
            paneIds_.insert(pane.id);
        }
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
        smatchet_tests::RequestedDomainLog::Reset();
        return FocusHome();
    }

    void End() {
        if (app_ == nullptr) {
            return;
        }
        if (!YieldUntil(ctx_, GestureIdle, 300)) {
            ctx_->LogError("the link gesture did not settle; its session state is reset");
            g_ui.linkGesture = lg::Session();
        }
        g_ui.linkGesture.watches.clear();
        IM_CHECK_NO_RET(CloseNewPanes());
        g_ui.cfg = saved_;
        ConfigManager::Save(g_ui.cfg);
        app_->SyncWithBackend();
        IM_CHECK_NO_RET(YieldUntil(ctx_, [this] { return !app_->IsSyncPendingOrActive(); }));
        ImGui::SetClipboardText(clipboard_.c_str());
        SmatchetToastManager::Instance().DismissAllLive();
    }

    std::vector<std::string> NewPaneIds() const {
        std::vector<std::string> ids;
        for (const GridPane& pane : g_ui.gridPanes) {
            if (paneIds_.count(pane.id) == 0) {
                ids.push_back(pane.id);
            }
        }
        return ids;
    }

    /// The pane the gesture opened, "" when it opened none or more than one.
    std::string WaitForPane() {
        const bool one = YieldUntil(ctx_, [this] { return GestureIdle() && NewPaneIds().size() == 1; }, 900);
        return one ? NewPaneIds().front() : std::string();
    }

    bool CloseNewPanes() {
        for (const std::string& id : NewPaneIds()) {
            FindGridPaneById(g_ui.gridPanes, id)->open = false;
        }
        return YieldUntil(ctx_, [this] {
            return NewPaneIds().empty() && g_ui.focusedPaneId == homeId_ && g_ui.cfg.TrackerType == "Jira";
        });
    }

    /// The first pane holds the keyboard and has no selection, so Ctrl+V may open links.
    bool FocusHome() {
        ctx_->WindowFocus(kPrimaryRef, ImGuiTestOpFlags_NoError);
        return YieldUntil(ctx_, [] {
            SpreadsheetState& grid = g_ui.gridPanes.front().gridState;
            grid.RectSel.ClearAll();
            grid.ClearActiveCell();
            grid.ClearEditing();
            return g_ui.paneWindowFocusedThisFrame == g_ui.gridPanes.front().id;
        });
    }

    void Paste(const std::string& text) {
        ImGui::SetClipboardText(text.c_str());
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx_->Yield(2);
    }

    AppController& App() const { return *app_; }

  private:
    static void SetUpTrackers(TrackerConfig& cfg) {
        cfg.JiraBackends.clear();
        cfg.ActiveJiraDomain.clear();
        cfg.Domain = kJiraHost;
        cfg.Email = kSentinelEmail;
        cfg.ApiToken = kSentinelToken;
        smatchet::jira_backends::EnsureHydrated(cfg);
        cfg.GitHubBaseUrl.clear();
        cfg.GitHubPat = kSentinelToken;
        cfg.GitHubOwner = "acme";
        cfg.GitHubRepo = "app";
        cfg.LinearBaseUrl = "https://api.linear.app/graphql";
        cfg.LinearApiKey = kSentinelToken;
        cfg.LinearTeamKey = "ENG";
        smatchet::linear_account::LinearAccount account;
        account.KeyHash = smatchet::linear_account::KeyHashOf(cfg.LinearApiKey);
        account.Host = "api.linear.app";
        account.WorkspaceHash = smatchet::linear_account::IdHashOf("workspace", "ui-test-workspace");
        account.UserHash = smatchet::linear_account::IdHashOf("user", "ui-test-user");
        account.WorkspaceUrlName = "acme";
        cfg.LinearAccounts = {account};
        cfg.PlaneUrl = "https://api.plane.so";
        cfg.PlaneApiKey = kSentinelToken;
        cfg.PlaneWorkspaceSlug = "acme";
    }

    ImGuiTestContext* ctx_;
    AppController* app_;
    TrackerConfig saved_;
    std::string clipboard_;
    std::string homeId_;
    std::set<std::string> paneIds_;
};

/// One pane of `tracker` opened, asked its own place once or more, and shows exactly `rows`.
void CheckOpened(ImGuiTestContext* ctx, Sandbox& sb, const char* tracker, const char* place,
                 const std::set<std::string>& rows) {
    const std::string paneId = sb.WaitForPane();
    TRACKER_LINK_REQUIRE(!paneId.empty());
    IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, paneId)->backendKey.c_str(), tracker);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return RowIds(paneId) == rows; }, 900));
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.focusedPaneId == paneId; }));
    IM_CHECK_NO_RET(AskedFor(place) > 0);
    IM_CHECK_NO_RET(LastToast("Jira links") == nullptr);
}

/// No pane opened and no tracker but the first pane's was asked for anything.
void CheckNothingOpened(ImGuiTestContext* ctx, const Sandbox& sb) {
    IM_CHECK_NO_RET(YieldUntil(ctx, GestureIdle));
    ctx->Yield(10);
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    for (const std::string& asked : smatchet_tests::RequestedDomainLog::Snapshot()) {
        IM_CHECK_STR_EQ_NO_RET(asked.c_str(), kJiraHost); // the first pane may refresh itself meanwhile
    }
}

void CaseGitHub(ImGuiTestContext* ctx, Sandbox& sb) {
    sb.Paste("See https://github.com/acme/app/pull/12#issuecomment-5 and https://github.com/Acme/App/issues/11.");
    CheckOpened(ctx, sb, "GitHub", "github.com/acme/app", {"acme/app#11", "acme/app#12"});
    IM_CHECK_NO_RET(ToastHas(kTitle, "Opened 2 issue link(s) on github.com/acme/app."));
    // The same issues in another order: the same view.
    IM_CHECK_NO_RET(sb.CloseNewPanes());
    TRACKER_LINK_REQUIRE(sb.FocusHome());
    sb.Paste("https://github.com/acme/app/issues/11 https://github.com/acme/app/pull/12");
    IM_CHECK_NO_RET(!sb.WaitForPane().empty());
    IM_CHECK_NO_RET(ToastHas(kTitle, "Reused the saved view for these links."));
}

void CaseLinear(ImGuiTestContext* ctx, Sandbox& sb) {
    sb.Paste("https://linear.app/acme/issue/ENG-7/fix-the-login-page");
    CheckOpened(ctx, sb, "Linear", "linear.app/acme/eng", {"ENG-7"});
    IM_CHECK_NO_RET(ToastHas(kTitle, "Opened 1 issue link(s) on linear.app/acme/eng."));
}

void CasePlane(ImGuiTestContext* ctx, Sandbox& sb) {
    sb.Paste("https://app.plane.so/acme/browse/WEB-7/");
    CheckOpened(ctx, sb, "Plane", "app.plane.so/acme", {"WEB-7"});
    IM_CHECK_NO_RET(ToastHas(kTitle, "Opened 1 issue link(s) on app.plane.so/acme."));
}

void CaseDrop(ImGuiTestContext* ctx, Sandbox& sb) {
    TRACKER_LINK_REQUIRE(smatchet::ui::LinkTextDropAcceptable());
    smatchet::ui::PostLinkTextDrop("https://github.com/acme/app/issues/21", false);
    CheckOpened(ctx, sb, "GitHub", "github.com/acme/app", {"acme/app#21"});
}

void CaseMissingIssue(ImGuiTestContext* ctx, Sandbox& sb) {
    sb.Paste("https://github.com/acme/app/issues/31 https://github.com/acme/app/issues/404");
    CheckOpened(ctx, sb, "GitHub", "github.com/acme/app", {"acme/app#31"});
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return ToastHas(kTitle, "GitHub returned 1 of the 2 issues"); }, 900));
}

void CaseAccountRefused(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.cfg.GitHubPat = smatchet_tests::kNamedViewRefusedToken;
    sb.Paste("https://github.com/acme/app/issues/41");
    IM_CHECK_NO_RET(!sb.WaitForPane().empty());
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return ToastHas(kTitle, "GitHub did not accept the saved account"); }, 900));
    IM_CHECK_NO_RET(!g_ui.linkGesture.auth.Pending); // the dialog is about a Jira site
}

void CaseElsewhere(ImGuiTestContext* ctx, Sandbox& sb) {
    sb.Paste("https://github.com/acme/other/issues/7 https://linear.app/other/issue/ENG-7 "
             "https://app.plane.so/other/browse/WEB-7");
    CheckNothingOpened(ctx, sb);
    IM_CHECK_NO_RET(ToastHas(kTitle, "3 link(s) were not opened: they are for another server"));
    // The message names nothing of a link that was not opened.
    const ToastHistoryEntry* toast = LastToast(kTitle);
    IM_CHECK_NO_RET(toast != nullptr && toast->Message.find("other/") == std::string::npos);
}

void CaseNotSetUp(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.cfg.GitHubPat.clear();
    sb.Paste("https://github.com/acme/app/issues/7");
    CheckNothingOpened(ctx, sb);
    IM_CHECK_NO_RET(LastToast(kTitle) == nullptr); // an ordinary web link, as before
}

void CaseMissingSetting(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.cfg.LinearTeamKey.clear();
    sb.Paste("https://linear.app/acme/issue/ENG-7");
    CheckNothingOpened(ctx, sb);
    IM_CHECK_NO_RET(ToastHas(kTitle, "1 Linear link(s) were not opened: set the team key"));
}

void CaseJiraPaneOpensJira(ImGuiTestContext* /*ctx*/, Sandbox& sb) {
    sb.Paste("https://github.com/acme/app/issues/7 https://lg-first.atlassian.net/browse/LG-9");
    const std::string paneId = sb.WaitForPane();
    TRACKER_LINK_REQUIRE(!paneId.empty());
    IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, paneId)->backendKey.c_str(), "Jira");
    IM_CHECK_NO_RET(ToastHas("Jira links", "Opened 1 issue link(s) on lg-first.atlassian.net."));
    IM_CHECK_NO_RET(ToastHas("Jira links", "1 link(s) of another tracker were not opened."));
    IM_CHECK_EQ_NO_RET(AskedFor("github.com/acme/app"), 0L);
}

// The gesture waits while another new pane is being made, and the settings change meanwhile.
void CaseSettingsChangeBeforeView(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.paneAddRequest.sourceId = g_ui.focusedPaneId;
    g_ui.paneAddRequest.targetBackendKey = "Jira";
    smatchet::ui::PostLinkTextPaste("https://github.com/acme/app/issues/61", false);
    TRACKER_LINK_REQUIRE(YieldUntil(ctx, [] { return g_ui.linkGesture.stage == lg::Stage::Commit; }, 10));
    g_ui.cfg.GitHubRepo = "other";
    IM_CHECK_NO_RET(YieldUntil(ctx, GestureIdle));
    IM_CHECK_NO_RET(ToastHas(kTitle, "The tracker settings changed in the meantime"));
    ctx->Yield(10);
    const std::vector<std::string> opened = sb.NewPaneIds();
    IM_CHECK_EQ_NO_RET(opened.size(), static_cast<std::size_t>(1)); // the other one
    for (const std::string& id : opened) {
        IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, id)->backendKey.c_str(), "Jira");
    }
    IM_CHECK_EQ_NO_RET(AskedFor("github.com/acme/app"), 0L);
}

void CaseSettingsChangeBeforePane(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet::ui::PostLinkTextPaste("https://github.com/acme/app/issues/62", false);
    TRACKER_LINK_REQUIRE(YieldUntil(ctx, [] { return g_ui.linkGesture.stage == lg::Stage::AwaitPane; }, 10));
    g_ui.cfg.GitHubRepo = "other";
    IM_CHECK_NO_RET(YieldUntil(ctx, [&sb] { return GestureIdle() && sb.NewPaneIds().empty(); }));
    IM_CHECK_NO_RET(ToastHas(kTitle, "The tracker settings changed in the meantime"));
    IM_CHECK_NO_RET(!ToastHas(kTitle, "Opened"));
    IM_CHECK_EQ_NO_RET(AskedFor("github.com/acme/other"), 0L);
}

void CaseOffline(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::ScopedFakeNetworkReset networkReset; // up again before Sandbox::End syncs
    sb.Paste("https://github.com/acme/app/issues/51 https://github.com/acme/app/issues/52");
    CheckOpened(ctx, sb, "GitHub", "github.com/acme/app", {"acme/app#51", "acme/app#52"});
    IM_CHECK_NO_RET(YieldUntil(ctx, [&sb] { return !sb.App().IsSyncPendingOrActive(); }));
    IM_CHECK_NO_RET(sb.CloseNewPanes());
    TRACKER_LINK_REQUIRE(two_tracker::RetireClosedPanes(ctx, sb.App()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    TRACKER_LINK_REQUIRE(sb.FocusHome());
    // One of the two saved issues, in a view of its own: exactly that one shows.
    sb.Paste("https://github.com/acme/app/issues/52");
    const std::string paneId = sb.WaitForPane();
    TRACKER_LINK_REQUIRE(!paneId.empty());
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return RowIds(paneId) == std::set<std::string>{"acme/app#52"}; }, 900));
    ctx->Yield(60); // the failed read leaves the row, and no message says that the issue is missing
    IM_CHECK_NO_RET(RowIds(paneId) == std::set<std::string>{"acme/app#52"});
    const ToastHistoryEntry* toast = LastToast(kTitle);
    IM_CHECK_NO_RET(toast != nullptr && toast->Message == "Opened 1 issue link(s) on github.com/acme/app.");
    IM_CHECK_NO_RET(sb.App().GetTrackerConnectivityBannerForUi(nullptr).Kind !=
                    TrackerConnectivityBannerForUi::Level::None); // it says that the rows are the saved ones
}

struct TrackerLinkCase {
    const char* Name;
    void (*Body)(ImGuiTestContext*, Sandbox&);
};

const TrackerLinkCase kCases[] = {
    {"GitHub_IssueAndPull_OpenOneView_ReusedInAnotherOrder", CaseGitHub},
    {"Linear_LinkWithTitle_OpensView", CaseLinear},
    {"Plane_BrowseLink_OpensView", CasePlane},
    {"Drop_GitHubLink_OpensView", CaseDrop},
    {"MissingIssue_IsReported", CaseMissingIssue},
    {"AccountRefused_ToastNoJiraDialog", CaseAccountRefused},
    {"OtherPlaces_CountedNothingAsked", CaseElsewhere},
    {"TrackerNotSetUp_LinkIgnored", CaseNotSetUp},
    {"MissingTeamKey_NamesTheSetting", CaseMissingSetting},
    {"JiraPaneFocused_OpensJira_CountsTheOther", CaseJiraPaneOpensJira},
    {"SettingsChangedBeforeTheView_NothingOpens", CaseSettingsChangeBeforeView},
    {"SettingsChangedBeforeThePane_PaneCloses", CaseSettingsChangeBeforePane},
    {"Offline_SavedIssueShows", CaseOffline},
};

void RunTrackerLinkCase(ImGuiTestContext* ctx) {
    if (!FixtureActive(ctx)) {
        return;
    }
    Sandbox sb(ctx);
    const bool ready = sb.Begin();
    IM_CHECK_NO_RET(ready);
    if (ready) {
        static_cast<const TrackerLinkCase*>(ctx->Test->UserData)->Body(ctx, sb);
    }
    sb.End();
}

} // namespace

extern "C" void SmatchetRegisterTrackerLinkGestureTests(ImGuiTestEngine* engine) {
    for (const TrackerLinkCase& c : kCases) {
        ImGuiTest* t = IM_REGISTER_TEST(engine, kGroup, c.Name);
        t->UserData = const_cast<TrackerLinkCase*>(&c);
        t->TestFunc = RunTrackerLinkCase;
    }
}

#endif // SMATCHET_BUILD_UI_TESTS
