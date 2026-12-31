// jira_link_gesture.test.cpp — bucket E for the Jira link gesture (work item 02,
// docs/work/closed/02-jira-link-drop-paste-view.md § Shipped): a paste or a drop that carries Jira issue
// links opens them as a saved view in a new grid pane, asks before it adds an unknown Atlassian Cloud site, and never
// sends anything to a host the user did not approve.
//
// Every case runs on the deterministic Jira backend (SMATCHET_TEST_JIRA_BACKEND_FIXTURE) and skips under any fixture
// but its own: link-gesture-basic.json for most cases, link-gesture-auth-reject.json for the authentication dialog,
// link-gesture-hold.json for the case that keeps a grid edit in flight. scripts/dev/test-ui-jira-link-gesture.sh runs
// the group once per fixture and then scans the session log for the sentinel e-mail and token configured here.
//
// The OS paste is real: the clipboard is set, Ctrl+V or Shift+Insert is pressed, and the gesture reads the clipboard
// from its RenderPre hook. An OS drop cannot be synthesised, so drops go through the seams the hosts call
// (smatchet::ui::PostFileDrop, the GLFW drop callback's entry, and smatchet::ui::PostLinkTextDrop).
//
// Each case restores what it changed: the Jira sites, the panes it opened, the views it made, the active view, the
// clipboard, Preferences visibility and the live toasts (Sandbox::End).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "Config/JiraBackendInstancesPure.h"
#include "FakeNetworkSwitch.h"
#include "FieldEditPipelineService.h" // UnsentFieldEdits
#include "GridPane.h"
#include "ILookupCache.h"
#include "JiraFakeTrackerFixture.h"
#include "LookupPayloadsPure.h"
#include "Persistence/ISyncCache.h"
#include "RequestedDomainLog.h"
#include "SmatchetGridUiSupport.h" // SaveUnsentGridFieldEditsBeforeSuspend
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetHotkeyCapture.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/SmatchetToast.h"
#include "UiTestWriteScope.h"
#include "../../Source/Core/src/SmatchetGridBulkCommit.h" // FailCommitsAtForTest

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

// A check whose failure must stop the case: later lines depend on what it guards.
#define LINK_REQUIRE(cond)                                                                                             \
    do {                                                                                                               \
        const bool linkRequireOk_ = static_cast<bool>(cond);                                                           \
        IM_CHECK_NO_RET(linkRequireOk_);                                                                               \
        if (!linkRequireOk_) {                                                                                         \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

namespace {

namespace lg = smatchet::linkgesture;
namespace jl = smatchet::jira_links;

const char* const kGroup = "JiraLinkGesture";
const char* const kPrimary = "Smatchet - Active Project";
const char* const kPrimaryRef = "//Smatchet - Active Project";
const char* const kSiteDialog = "Open Jira links###LinkGestureSite";
const char* const kSiteDialogRef = "//Open Jira links###LinkGestureSite";
const char* const kAuthDialog = "Jira did not accept the account###LinkGestureAuth";
const char* const kAuthDialogRef = "//Jira did not accept the account###LinkGestureAuth";
const char* const kToastTitle = "Jira links";
const char* const kTextHostWindow = "LinkGestureTextHost";
const char* const kTextHostRef = "//LinkGestureTextHost";

const char* const kFirstHost = "lg-first.atlassian.net";
const char* const kSecondHost = "lg-second.atlassian.net";
const char* const kNewHost = "lg-new.atlassian.net";
const char* const kSelfHostedHost = "jira.selfhosted.example";

// The driver greps the session log for both after the run: neither may ever be logged.
const char* const kSentinelEmail = "link-gesture-sentinel@example.invalid";
const char* const kSentinelToken = "SENTINEL-TOKEN-7f3a";

const char* const kBasicFixture = "link-gesture-basic";
const char* const kAuthFixture = "link-gesture-auth-reject";
const char* const kHoldFixture = "link-gesture-hold";

/// The Jira sites a case starts from. The first site is always an Atlassian Cloud host with the sentinel account.
enum class Sites {
    FirstOnly,
    SecondWithOwnAccount, ///< plus lg-second.atlassian.net with its own (sentinel) account, not active
    SelfHostedInheriting, ///< plus jira.selfhosted.example with no account of its own
};

class Sandbox;
using CaseBody = void (*)(ImGuiTestContext*, Sandbox&);

struct LinkCase {
    const char* Name;
    const char* Fixture;
    Sites Layout;
    CaseBody Body;
};

// A window with a text field and a button, drawn by the test engine for the cases that paste into a field or from a
// window that is not a grid pane.
struct TextHost {
    bool Armed = false;
    char Text[1024] = {};
};

TextHost g_textHost;
bool g_captureArmed = false; // a shortcut capture listens: noted every frame, as a capture control does

// While alive, the primary pane's planted tick-box dropdown counts as drawn in every frame, as an open one is.
bool g_keepListOpen = false;
struct KeepListOpen {
    KeepListOpen() { g_keepListOpen = true; }
    ~KeepListOpen() { g_keepListOpen = false; }
};

void DrawTextHost(ImGuiTestContext* /*ctx*/) {
    if (g_keepListOpen && !g_ui.gridPanes.empty()) {
        g_ui.gridPanes.front().gridState.ListEdit.DrawnFrame = ImGui::GetFrameCount();
    }
    if (g_captureArmed) {
        smatchet::ui::NoteHotkeyCaptureArmed();
    }
    if (!g_textHost.Armed) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(60.0f, 80.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(460.0f, 140.0f), ImGuiCond_Always);
    ImGui::Begin(kTextHostWindow, nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::InputText("##linkfield", g_textHost.Text, sizeof(g_textHost.Text));
    ImGui::Button("Not a field");
    ImGui::End();
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

bool FixtureIs(ImGuiTestContext* ctx, const char* name) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (fixture != nullptr && std::strstr(fixture, name) != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: fixture %s not active", name);
    return false;
}

std::string Link(const char* host, const char* key) { return std::string("https://") + host + "/browse/" + key; }

// The view.* handlers hop to the UI thread and block on it, so they run on a worker while the test steps frames.
smatchet::cmd::CommandResult RunCommand(ImGuiTestContext* ctx, AppController* app, const std::string& name,
                                        const nlohmann::json& args) {
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app, name, args] {
        smatchet::cmd::CommandContext cmdCtx;
        cmdCtx.ConfirmedDestructive = true;
        cmdCtx.Threading = app; // a real caller always carries it; this worker thread is not the UI thread
        return app->Commands().Dispatch(name, args, cmdCtx);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return pending.get();
}

struct ViewRow {
    std::string Id;
    std::string Name;
    std::string Jql;
};

/// The Jira views list (the active bucket: the test app runs the Jira tracker).
std::vector<ViewRow> ListViews(ImGuiTestContext* ctx, AppController* app) {
    std::vector<ViewRow> rows;
    const smatchet::cmd::CommandResult res = RunCommand(ctx, app, "view.list", {{"limit", 500}});
    if (!res.Ok || !res.Data || !res.Data->contains("items")) {
        return rows;
    }
    for (const nlohmann::json& item : (*res.Data)["items"]) {
        ViewRow row;
        row.Id = item.value("id", std::string());
        row.Name = item.value("name", std::string());
        row.Jql = item.value("jql", std::string());
        rows.push_back(row);
    }
    return rows;
}

int CountViewsWithJql(const std::vector<ViewRow>& views, const std::string& jql) {
    int n = 0;
    for (const ViewRow& v : views) {
        n += v.Jql == jql ? 1 : 0;
    }
    return n;
}

std::string ViewIdWithJql(const std::vector<ViewRow>& views, const std::string& jql) {
    for (const ViewRow& v : views) {
        if (v.Jql == jql) {
            return v.Id;
        }
    }
    return std::string();
}

std::string KeyInJql(std::vector<std::string> keys) { return jl::BuildKeyInJql(keys); }

bool LinkToastContains(const char* text) {
    for (const ToastHistoryEntry& e : SmatchetToastManager::Instance().History()) {
        if (e.Title == kToastTitle && e.Message.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool AnyLinkToast() {
    for (const ToastHistoryEntry& e : SmatchetToastManager::Instance().History()) {
        if (e.Title == kToastTitle) {
            return true;
        }
    }
    return false;
}

const ToastHistoryEntry* LastLinkToast() {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (std::size_t i = history.size(); i > 0; --i) {
        if (history[i - 1].Title == kToastTitle) {
            return &history[i - 1];
        }
    }
    return nullptr;
}

/// True when no toast pushed since `start` is one a dropped non-Jira URL must not raise: a link-gesture
/// message, or the file drop's "not opened" messages. A sync status toast of a pane the case opened or closed can
/// land in the same frames and is not about the drop. By time, not by place: a full history drops its oldest entry for
/// each new one, so its size stops growing.
bool NoDropToastSince(std::chrono::system_clock::time_point start) {
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        const std::string& title = entry.Title;
        if (entry.CreatedAt < start) {
            continue;
        }
        if (title == kToastTitle || title == "File not opened" || title == "Some files not opened") {
            return false;
        }
    }
    return true;
}

bool NoToastHoldsASentinel() {
    for (const ToastHistoryEntry& e : SmatchetToastManager::Instance().History()) {
        const std::string all = e.Title + "\n" + e.Message;
        if (all.find(kSentinelEmail) != std::string::npos || all.find(kSentinelToken) != std::string::npos) {
            return false;
        }
    }
    return true;
}

/// Some tracker call was made with `host` as its domain (the deterministic backend records every call's domain).
bool DomainRequested(const char* host) {
    for (const std::string& domain : smatchet_tests::RequestedDomainLog::Snapshot()) {
        if (domain.find(host) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> SiteDomains() {
    std::vector<std::string> out;
    for (const JiraBackendInstance& inst : g_ui.cfg.JiraBackends) {
        out.push_back(inst.Domain + "|" + inst.Email + "|" + inst.ApiToken);
    }
    return out;
}

bool GestureIdle() { return g_ui.linkGesture.stage == lg::Stage::Idle && !smatchet::ui::LinkTextPending(); }

void ClearGridSelection(SpreadsheetState& gs) {
    gs.RectSel.ClearAll();
    gs.RectSel.KeepIssueIds.clear();
    gs.RectSel.KeepRows.clear();
    gs.ClearActiveCell();
    gs.ClearEditing();
}

/// The primary grid pane holds ImGui focus and has no active cell, range or selected rows.
bool FocusPrimaryNoSelection(ImGuiTestContext* ctx) {
    ctx->WindowFocus(kPrimaryRef, ImGuiTestOpFlags_NoError);
    return YieldUntil(
        ctx,
        [] {
            if (g_ui.gridPanes.empty()) {
                return false;
            }
            GridPane& primary = g_ui.gridPanes.front();
            ClearGridSelection(primary.gridState);
            return g_ui.paneWindowFocusedThisFrame == primary.id;
        },
        120);
}

void Paste(ImGuiTestContext* ctx, const std::string& text, ImGuiKeyChord chord = ImGuiMod_Ctrl | ImGuiKey_V) {
    ImGui::SetClipboardText(text.c_str());
    ctx->KeyPress(chord);
    ctx->Yield(2);
}

// The primary pane's live TicketGrid table, and the row helpers the active-cell cases click with.
const ImGuiTable* GridTable() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        const ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table != nullptr && table->InnerWindow != nullptr && table->LastFrameActive >= g.FrameCount - 1 &&
            std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr &&
            std::strncmp(table->InnerWindow->Name, kPrimary, std::strlen(kPrimary)) == 0) {
            return table;
        }
    }
    return nullptr;
}

std::string IdAtRow(int row) {
    const GridPane& pane = g_ui.gridPanes.front();
    if (!pane.ticketsSnapshot || row < 0 || static_cast<size_t>(row) >= pane.filteredIndices.size()) {
        return std::string();
    }
    const size_t idx = pane.filteredIndices[static_cast<size_t>(row)];
    return idx < pane.ticketsSnapshot->size() ? (*pane.ticketsSnapshot)[idx].id : std::string();
}

/// A click on the ID cell of `row` in the primary grid: the grid then has an active cell or a selected row.
bool ClickIdCell(ImGuiTestContext* ctx, int row) {
    const ImGuiTable* table = GridTable();
    const std::string id = IdAtRow(row);
    if (table == nullptr || id.empty() || table->ColumnsCount < 1) {
        return false;
    }
    ImGuiTestItemList items;
    ctx->GatherItems(&items, kPrimaryRef, 99);
    for (const ImGuiTestItemInfo& item : items) {
        if (id == item.DebugLabel) {
            const ImGuiTableColumn& column = table->Columns[0];
            ctx->MouseMoveToPos(ImVec2(0.5f * (column.MinX + column.MaxX), item.RectFull.GetCenter().y));
            ctx->Yield();
            ctx->MouseClick(0);
            ctx->Yield(2);
            return !lg::GridHasNoSelection(g_ui.gridPanes.front().gridState);
        }
    }
    return false;
}

/// Puts back what a case changed. Begin records the starting state; End restores it, stepping frames for the pane
/// sweep, the view commands and the resync. The destructor puts back the configuration alone when End did not run.
class Sandbox {
  public:
    Sandbox() = default;
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;
    ~Sandbox() {
        if (begun_ && !ended_) {
            RestoreConfig();
        }
    }

    bool Begin(ImGuiTestContext* ctx, const LinkCase& c);
    void End();

    AppController* App() const { return app_; }
    ImGuiTestContext* Ctx() const { return ctx_; }

    /// Panes opened since Begin (or since the last CloseNewPanes).
    std::vector<std::string> NewPaneIds() const {
        std::vector<std::string> ids;
        for (const GridPane& p : g_ui.gridPanes) {
            if (paneIds_.count(p.id) == 0) {
                ids.push_back(p.id);
            }
        }
        return ids;
    }
    /// The gesture ended with exactly one new pane.
    bool WaitOneNewPane(int maxFrames = 900) {
        return YieldUntil(ctx_, [this] { return GestureIdle() && NewPaneIds().size() == 1; }, maxFrames);
    }
    void CloseNewPanes();
    std::size_t ViewCountAtBegin() const { return viewIds_.size(); }
    const std::vector<std::string>& SitesAtBegin() const { return sitesAtBegin_; }

  private:
    void SeedSites(Sites layout);
    void RestoreConfig();
    void SettleGesture();
    void DeleteNewViews();

    ImGuiTestContext* ctx_ = nullptr;
    AppController* app_ = nullptr;
    bool begun_ = false;
    bool ended_ = false;
    TrackerConfig savedCfg_;
    std::set<std::string> paneIds_;
    std::set<std::string> viewIds_;
    std::string activeViewId_;
    std::string clipboard_;
    bool showPreferences_ = false;
    std::vector<std::string> sitesAtBegin_;
};

void Sandbox::SeedSites(Sites layout) {
    g_ui.cfg.JiraBackends.clear();
    g_ui.cfg.ActiveJiraDomain.clear();
    g_ui.cfg.Domain = kFirstHost;
    g_ui.cfg.Email = kSentinelEmail;
    g_ui.cfg.ApiToken = kSentinelToken;
    smatchet::jira_backends::EnsureHydrated(g_ui.cfg);
    JiraBackendInstance extra;
    if (layout == Sites::SecondWithOwnAccount) {
        extra.Domain = kSecondHost;
        extra.Email = kSentinelEmail;
        extra.ApiToken = kSentinelToken;
        IM_CHECK_NO_RET(smatchet::jira_backends::AddExtra(g_ui.cfg, extra));
    } else if (layout == Sites::SelfHostedInheriting) {
        extra.Domain = kSelfHostedHost;
        IM_CHECK_NO_RET(smatchet::jira_backends::AddExtra(g_ui.cfg, extra));
    }
}

bool Sandbox::Begin(ImGuiTestContext* ctx, const LinkCase& c) {
    ctx_ = ctx;
    if (!FixtureIs(ctx, c.Fixture)) {
        return false;
    }
    app_ = SmatchetActiveUiTestAppController();
    IM_CHECK_NO_RET(app_ != nullptr);
    if (app_ == nullptr) {
        return false;
    }
    savedCfg_ = g_ui.cfg;
    begun_ = true;
    // The first-run Whisper banner floats over the grid header; the sites are the case's own.
#if defined(SMATCHET_WITH_WHISPER)
    g_ui.cfg.WhisperSetupCompleted = true;
#endif
    SeedSites(c.Layout);
    sitesAtBegin_ = SiteDomains();
    app_->SyncWithBackend();
    IM_CHECK_NO_RET(YieldUntil(ctx, [this] { return !app_->IsSyncPendingOrActive(); }, 600));
    const bool live = YieldUntil(ctx, [] {
        g_ui.requestActiveProjectFocus = true;
        return WindowIsLive(kPrimary) && g_ui.gridPanesLoaded && !g_ui.gridPanes.empty();
    });
    IM_CHECK_NO_RET(live);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GestureIdle() && !g_ui.linkGesture.auth.Pending; }, 120));
    for (const GridPane& p : g_ui.gridPanes) {
        paneIds_.insert(p.id);
    }
    for (const ViewRow& v : ListViews(ctx, app_)) {
        viewIds_.insert(v.Id);
    }
    const smatchet::cmd::CommandResult current = RunCommand(ctx, app_, "view.current", nlohmann::json::object());
    if (current.Ok && current.Data) {
        activeViewId_ = current.Data->value("id", std::string());
    }
    const char* clip = ImGui::GetClipboardText();
    clipboard_ = clip != nullptr ? clip : "";
    showPreferences_ = g_ui.showPreferences;
    SmatchetToastManager::Instance().DismissAllLive();
    SmatchetToastManager::Instance().ClearHistory();
    return live;
}

void Sandbox::CloseNewPanes() {
    for (const std::string& id : NewPaneIds()) {
        if (GridPane* pane = FindGridPaneById(g_ui.gridPanes, id)) {
            pane->open = false;
        }
    }
    IM_CHECK_NO_RET(YieldUntil(ctx_, [this] { return NewPaneIds().empty(); }, 300));
}

// A dialog or a pending stage left by a failed case would hold every later case.
void Sandbox::SettleGesture() {
    g_textHost.Armed = false;
    if (g_ui.linkGesture.stage == lg::Stage::AwaitConsent) {
        g_ui.linkGesture.consent = lg::Consent::Cancel;
    }
    ImGui::ClosePopupsOverWindow(nullptr, false);
    if (!YieldUntil(ctx_, [] { return GestureIdle() && !g_ui.linkGesture.auth.Pending; }, 300)) {
        ctx_->LogError("the link gesture did not settle; its session state is reset");
        g_ui.linkGesture = lg::Session();
        ctx_->Yield(2);
    }
    g_ui.linkGesture.watches.clear();
}

void Sandbox::DeleteNewViews() {
    for (const ViewRow& v : ListViews(ctx_, app_)) {
        if (viewIds_.count(v.Id) == 0) {
            IM_CHECK_NO_RET(RunCommand(ctx_, app_, "view.delete", {{"id", v.Id}}).Ok);
        }
    }
    if (!activeViewId_.empty()) {
        IM_CHECK_NO_RET(RunCommand(ctx_, app_, "view.activate", {{"id", activeViewId_}}).Ok);
    }
}

void Sandbox::RestoreConfig() {
    g_ui.cfg.JiraBackends = savedCfg_.JiraBackends;
    g_ui.cfg.ActiveJiraDomain = savedCfg_.ActiveJiraDomain;
    g_ui.cfg.Domain = savedCfg_.Domain;
    g_ui.cfg.Email = savedCfg_.Email;
    g_ui.cfg.ApiToken = savedCfg_.ApiToken;
#if defined(SMATCHET_WITH_WHISPER)
    g_ui.cfg.WhisperSetupCompleted = savedCfg_.WhisperSetupCompleted;
#endif
    g_ui.cfg.UiMode = savedCfg_.UiMode;
}

void Sandbox::End() {
    if (!begun_ || ended_) {
        return;
    }
    SettleGesture();
    CloseNewPanes();
    DeleteNewViews();
    // A site switch or an added site saved the configuration: save the restored one and sync on it again.
    RestoreConfig();
    ConfigManager::Save(g_ui.cfg);
    app_->SyncWithBackend();
    IM_CHECK_NO_RET(YieldUntil(ctx_, [this] { return !app_->IsSyncPendingOrActive(); }, 600));
    g_ui.showPreferences = showPreferences_;
    ImGui::SetClipboardText(clipboard_.c_str());
    SmatchetToastManager::Instance().DismissAllLive();
    ctx_->Yield(2);
    ended_ = true;
}

/// Pastes `text` with the primary pane focused and no selection, and waits for the site dialog.
bool OpenSiteDialog(ImGuiTestContext* ctx, const std::string& text) {
    if (!FocusPrimaryNoSelection(ctx)) {
        return false;
    }
    Paste(ctx, text);
    return YieldUntil(
        ctx, [] { return g_ui.linkGesture.stage == lg::Stage::AwaitConsent && WindowIsLive(kSiteDialog); }, 120);
}

bool SiteDialogClosedAndIdle(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [] { return !WindowIsLive(kSiteDialog) && GestureIdle(); }, 120);
}

/// Add site is armed a quarter second after the dialog appeared.
bool WaitAddSiteArmed(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [] { return ImGui::GetTime() - g_ui.linkGesture.dialogOpenedAt > 0.3; }, 600);
}

// ---- Paste -----------------------------------------------------------------------------------------------------

void CasePasteTwoFirstSiteLinks(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "See " + Link(kFirstHost, "LG-2") + " and " + Link(kFirstHost, "LG-1") + " today.");
    LINK_REQUIRE(sb.WaitOneNewPane());
    const std::string paneId = sb.NewPaneIds().front();
    const std::vector<ViewRow> views = ListViews(ctx, sb.App());
    const std::string jql = KeyInJql({"LG-2", "LG-1"});
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(views, jql), 1);
    const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
    LINK_REQUIRE(pane != nullptr);
    IM_CHECK_STR_EQ_NO_RET(pane->backendKey.c_str(), "Jira");
    IM_CHECK_STR_EQ_NO_RET(pane->viewId.c_str(), ViewIdWithJql(views, jql).c_str());
    IM_CHECK_NO_RET(YieldUntil(ctx, [&paneId] { return g_ui.focusedPaneId == paneId; }, 120));
    IM_CHECK_NO_RET(LinkToastContains("Opened 2 issue link(s) on lg-first.atlassian.net."));
}

/// Runs `id` as a script's view.activate at the point where the links' pane is requested and not opened yet: the queue
/// is drained between the two, in one frame. Posts itself again until then, because a test host also drains the queue
/// before the frame. Shared with the posted calls, so one that runs late touches nothing that is gone.
struct ViewPickAtRequest {
    std::string Id;
    int CallsLeft = 4000;
    std::atomic<bool> Picked{false};
    std::atomic<bool> Ok{false};
};

void PostViewPick(AppController* app, const std::shared_ptr<ViewPickAtRequest>& pick) {
    app->PostToMainThread([app, pick] {
        if (g_ui.linkGesture.stage == lg::Stage::AwaitPane && !g_ui.paneAddRequest.sourceId.empty()) {
            smatchet::cmd::CommandContext cc;
            cc.Source = smatchet::cmd::CommandSource::Lua;
            pick->Ok = app->Commands().Dispatch("view.activate", nlohmann::json{{"id", pick->Id}}, cc).Ok;
            pick->Picked = true;
        } else if (--pick->CallsLeft > 0) {
            PostViewPick(app, pick);
        }
    });
}

// A script picks a view while the links' pane is requested: one pane opens, and it shows the links (#3525).
void CaseViewPickedWhilePaneIsRequested(ImGuiTestContext* ctx, Sandbox& sb) {
    const smatchet::cmd::CommandResult current = RunCommand(ctx, sb.App(), "view.current", nlohmann::json::object());
    const smatchet::cmd::CommandResult made =
        RunCommand(ctx, sb.App(), "view.create", {{"name", "zz picked meanwhile"}, {"jql", "summary ~ zqxpicked"}});
    LINK_REQUIRE(current.Ok && current.Data && made.Ok && made.Data);
    LINK_REQUIRE(RunCommand(ctx, sb.App(), "view.activate", {{"id", current.Data->value("id", std::string())}}).Ok);
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    const std::shared_ptr<ViewPickAtRequest> pick = std::make_shared<ViewPickAtRequest>();
    pick->Id = made.Data->value("id", std::string());
    PostViewPick(sb.App(), pick); // before the paste, which takes frames of its own
    Paste(ctx, "See " + Link(kFirstHost, "LG-2") + " today.");
    const bool picked = YieldUntil(ctx, [&pick] { return pick->Picked.load(); }, 900);
    LINK_REQUIRE(picked);
    IM_CHECK_NO_RET(pick->Ok.load());
    LINK_REQUIRE(YieldUntil(ctx, [&sb] { return GestureIdle() && !sb.NewPaneIds().empty(); }, 900));
    LINK_REQUIRE(sb.NewPaneIds().size() == 1);
    const GridPane* const pane = FindGridPaneById(g_ui.gridPanes, sb.NewPaneIds().front());
    LINK_REQUIRE(pane != nullptr);
    IM_CHECK_STR_EQ_NO_RET(pane->viewId.c_str(), ViewIdWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-2"})).c_str());
}

void CasePasteFromNonGridWindow(ImGuiTestContext* ctx, Sandbox& sb) {
    std::memset(g_textHost.Text, 0, sizeof(g_textHost.Text));
    g_textHost.Armed = true;
    LINK_REQUIRE(YieldUntil(ctx, [] { return WindowIsLive(kTextHostWindow); }, 60));
    ctx->SetRef(kTextHostRef);
    ctx->ItemClick("Not a field");
    LINK_REQUIRE(
        YieldUntil(ctx, [] { return !ImGui::GetIO().WantTextInput && g_ui.paneWindowFocusedThisFrame.empty(); }, 60));
    Paste(ctx, Link(kFirstHost, "LG-3"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-3"})), 1);
    g_textHost.Armed = false;
}

void CasePasteWithActiveCell(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    LINK_REQUIRE(YieldUntil(ctx, [] { return GridTable() != nullptr && !IdAtRow(0).empty(); }, 300));
    LINK_REQUIRE(ClickIdCell(ctx, 0));
    Paste(ctx, Link(kFirstHost, "LG-4") + " " + Link(kFirstHost, "LG-5"));
    ctx->Yield(10);
    // Ctrl+V belongs to the grid's cell paste; the link gesture never starts. The cell paste itself (what it writes)
    // is pinned by GridSpreadsheet/Bulk_CtrlVPastesACellABlockAndOverARange on a fixture with an editable catalog.
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-4", "LG-5"})), 0);
    IM_CHECK_NO_RET(!AnyLinkToast());
}

void CasePasteInTextField(ImGuiTestContext* ctx, Sandbox& sb) {
    std::memset(g_textHost.Text, 0, sizeof(g_textHost.Text));
    g_textHost.Armed = true;
    LINK_REQUIRE(YieldUntil(ctx, [] { return WindowIsLive(kTextHostWindow); }, 60));
    ctx->SetRef(kTextHostRef);
    ctx->ItemClick("##linkfield");
    LINK_REQUIRE(YieldUntil(ctx, [] { return ImGui::GetIO().WantTextInput; }, 30));
    const std::string link = Link(kFirstHost, "LG-6");
    Paste(ctx, link);
    ctx->Yield(6);
    IM_CHECK_NO_RET(std::strstr(g_textHost.Text, link.c_str()) != nullptr);
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-6"})), 0);
    ctx->KeyPress(ImGuiKey_Escape);
    g_textHost.Armed = false;
}

void CaseShiftInsertSameGating(ImGuiTestContext* ctx, Sandbox& sb) {
    // No selection: Shift+Insert opens the links like Ctrl+V.
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-7"), ImGuiMod_Shift | ImGuiKey_Insert);
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-7"})), 1);
    sb.CloseNewPanes();
    // An active cell: Shift+Insert stays with the grid.
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    LINK_REQUIRE(YieldUntil(ctx, [] { return GridTable() != nullptr && !IdAtRow(0).empty(); }, 300));
    LINK_REQUIRE(ClickIdCell(ctx, 0));
    Paste(ctx, Link(kFirstHost, "LG-8"), ImGuiMod_Shift | ImGuiKey_Insert);
    ctx->Yield(10);
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-8"})), 0);
}

// #2719: Ctrl+V pressed into an armed shortcut capture is the combo being bound. The same key opens the link again once
// nothing listens.
void CasePasteWhileCapturing(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    g_captureArmed = true;
    ctx->Yield(2);
    Paste(ctx, Link(kFirstHost, "LG-26"));
    ctx->Yield(10);
    g_captureArmed = false;
    ctx->Yield(3);
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-26"})), 0);
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-26"));
    LINK_REQUIRE(sb.WaitOneNewPane());
}

void CasePasteNoJiraLink(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "Plain words, https://example.com/a and https://github.com/owner/repo/issues/4");
    ctx->Yield(10);
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(static_cast<int>(ListViews(ctx, sb.App()).size()), static_cast<int>(sb.ViewCountAtBegin()));
    IM_CHECK_NO_RET(!AnyLinkToast());
    IM_CHECK_NO_RET(!WindowIsLive(kSiteDialog));
}

// ---- Drop ------------------------------------------------------------------------------------------------------

std::string WriteTempMarkdownFile() {
    std::error_code ec;
    const ghc::filesystem::path dir = ghc::filesystem::temp_directory_path(ec);
    if (ec) {
        return std::string();
    }
    std::random_device rd;
    const ghc::filesystem::path p = dir / ("smatchet_uitest_link_gesture_" + std::to_string(rd()) + ".md");
    std::ofstream out(p.generic_string().c_str(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return std::string();
    }
    out << "# Dropped doc\n\nA file drop still opens in Plan Docs.\n";
    return p.generic_string();
}

void CaseDropTextWithoutLink(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.showPlanDocViewer = false;
    const auto dropAt = std::chrono::system_clock::now();
    smatchet::ui::PostFileDrop({"https://example.com/page.html"}, -50.0f, -50.0f);
    ctx->Yield(6);
    IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
    IM_CHECK_NO_RET(NoDropToastSince(dropAt)); // ignored without a word
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
}

void CaseDropMdFile(ImGuiTestContext* ctx, Sandbox& sb) {
    const std::string mdPath = WriteTempMarkdownFile();
    if (mdPath.empty()) {
        ctx->LogInfo("SKIP: could not write a temp .md file for the drop probe");
        return;
    }
    g_ui.showPlanDocViewer = false;
    smatchet::ui::PostFileDrop({mdPath}, -50.0f, -50.0f);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.showPlanDocViewer; }, 30));
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    // The file stays: the viewer keeps the path selected for the rest of the process (see the Plan Docs drop tests).
    g_ui.showPlanDocViewer = false;
}

void CaseX11UrlDrop(ImGuiTestContext* ctx, Sandbox& sb) {
    // GLFW on X11 hands a dragged browser link to the file-drop callback as a "path".
    g_ui.showPlanDocViewer = false;
    smatchet::ui::PostFileDrop({Link(kFirstHost, "LG-9")}, -50.0f, -50.0f);
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-9"})), 1);
    IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
    sb.CloseNewPanes();
    // A URL that ends in .md is a URL, never a relative file path.
    const auto dropAt = std::chrono::system_clock::now();
    smatchet::ui::PostFileDrop({"https://evil.example/x.md"}, -50.0f, -50.0f);
    ctx->Yield(6);
    IM_CHECK_NO_RET(!g_ui.showPlanDocViewer);
    IM_CHECK_NO_RET(GestureIdle());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_NO_RET(NoDropToastSince(dropAt));
}

void CaseTextDropThroughSeam(ImGuiTestContext* ctx, Sandbox& sb) {
    // Between frames, with the last frame idle and no modal, the seam takes dropped text.
    LINK_REQUIRE(smatchet::ui::LinkTextDropAcceptable());
    smatchet::ui::PostLinkTextDrop("Dropped: " + Link(kFirstHost, "LG-10"), false);
    IM_CHECK_NO_RET(smatchet::ui::LinkTextPending());
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-10"})), 1);
}

// ---- Sites and consent -----------------------------------------------------------------------------------------

void CaseUnknownCloudHostConsent(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::RequestedDomainLog::Reset();
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-11")));
    ctx->SetRef(kSiteDialogRef);
    IM_CHECK_NO_RET(ctx->ItemExists("**/Add site"));
    ctx->Yield(30);
    IM_CHECK_NO_RET(!DomainRequested(kNewHost)); // nothing is sent before the user agrees
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    ctx->Yield(10);
    IM_CHECK_NO_RET(!DomainRequested(kNewHost));
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());

    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-11")));
    LINK_REQUIRE(WaitAddSiteArmed(ctx));
    ctx->SetRef(kSiteDialogRef);
    ctx->ItemClick("**/Add site");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.cfg.JiraBackends.size()), static_cast<int>(sb.SitesAtBegin().size()) + 1);
    const JiraBackendInstance* added = smatchet::jira_backends::FindByHost(g_ui.cfg, kNewHost);
    LINK_REQUIRE(added != nullptr);
    IM_CHECK_NO_RET(added->Email.empty() && added->ApiToken.empty()); // it inherits the first site's account
    IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.ActiveJiraDomain, kNewHost));
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return DomainRequested(kNewHost); }, 900));
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [] { return smatchet::jira_backends::FindByHost(ConfigManager::Load(), kNewHost) != nullptr; }, 300));
    IM_CHECK_NO_RET(LinkToastContains("Added lg-new.atlassian.net as an additional Jira site"));
}

void CaseUnknownNonCloudHosts(ImGuiTestContext* ctx, Sandbox& sb) {
    const char* const hosts[] = {"acme.atlassian.net.evil.example", "atlassian.net", "192.0.2.10",
                                 "lg-port.atlassian.net:8443", "xn--acm-dma.atlassian.net"};
    for (const char* host : hosts) {
        ctx->LogInfo("host: %s", host);
        LINK_REQUIRE(OpenSiteDialog(ctx, Link(host, "LG-12")));
        ctx->SetRef(kSiteDialogRef);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/Add site"));
        IM_CHECK_NO_RET(ctx->ItemExists("**/Open Preferences"));
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
        IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    }
    // Not Jira links at all: a user-info authority, plain http, a trailing dot. No dialog, nothing written.
    const std::string malformed[] = {"https://acme.atlassian.net@evil.example/browse/LG-12",
                                     "http://lg-new.atlassian.net/browse/LG-12",
                                     "https://lg-new.atlassian.net./browse/LG-12"};
    for (const std::string& text : malformed) {
        LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
        Paste(ctx, text);
        ctx->Yield(8);
        IM_CHECK_NO_RET(GestureIdle());
        IM_CHECK_NO_RET(!WindowIsLive(kSiteDialog));
        IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    }
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
}

void CaseOpenPreferencesNoPrefill(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.showPreferences = false;
    const std::size_t rowsBefore = g_ui.extraJiraRows.size();
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-13")));
    ctx->SetRef(kSiteDialogRef);
    ctx->ItemClick("**/Open Preferences");
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.showPreferences; }, 60));
    IM_CHECK_NO_RET(g_ui.preferencesCategory == PreferencesCategory::Tracker);
    ctx->Yield(10);
    IM_CHECK_NO_RET(g_ui.extraJiraAddDomainBuf[0] == '\0');
    IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.extraJiraRows.size()), static_cast<int>(rowsBefore));
    for (const auto& row : g_ui.extraJiraRows) {
        IM_CHECK_NO_RET(std::strstr(row.domain, kNewHost) == nullptr);
    }
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    g_ui.showPreferences = false;
}

void CaseKnownSelfHostedInheriting(ImGuiTestContext* ctx, Sandbox& sb) {
    const std::string activeBefore = g_ui.cfg.ActiveJiraDomain;
    const std::string domainBefore = g_ui.cfg.Domain;
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kSelfHostedHost, "LG-14")));
    ctx->SetRef(kSiteDialogRef);
    IM_CHECK_NO_RET(!ctx->ItemExists("**/Add site"));
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    ctx->Yield(6);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.ActiveJiraDomain.c_str(), activeBefore.c_str());
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.Domain.c_str(), domainBefore.c_str());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
}

void CaseTwoSitesActiveWins(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kSecondHost, "LG-15") + "\n" + Link(kFirstHost, "LG-16"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.Domain, kFirstHost)); // the active site stays
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-16"})), 1);
    const ToastHistoryEntry* toast = LastLinkToast();
    LINK_REQUIRE(toast != nullptr);
    IM_CHECK_NO_RET(toast->Type == ToastType::Warning);
    IM_CHECK_NO_RET(toast->Message.find("1 link(s) on other sites were not opened: lg-second.atlassian.net.") !=
                    std::string::npos);
}

void CaseOverCaps(ImGuiTestContext* ctx, Sandbox& sb) {
    // 40 long keys do not fit a 511-byte query; 70,000 more bytes pass the 64 KiB cap.
    std::string text;
    for (int i = 1; i <= 40; ++i) {
        const std::string key = "CAPKEYPROJECTNAME-" + std::to_string(i);
        text += Link(kFirstHost, key.c_str()) + " ";
    }
    text += "https://example.com/not-a-jira-link ";
    text.append(70000, 'a');
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, text);
    LINK_REQUIRE(sb.WaitOneNewPane());
    std::vector<ViewRow> made;
    for (const ViewRow& v : ListViews(ctx, sb.App())) {
        if (v.Jql.find("CAPKEYPROJECTNAME-1\"") != std::string::npos) {
            made.push_back(v);
        }
    }
    LINK_REQUIRE(made.size() == 1);
    IM_CHECK_NO_RET(made.front().Jql.size() <= jl::kMaxJqlBytes);
    IM_CHECK_NO_RET(made.front().Name.find("Links: CAPKEYPROJECTNAME-1, CAPKEYPROJECTNAME-2 +") == 0);
    IM_CHECK_NO_RET(LinkToastContains("more issue key(s) did not fit in one view."));
    IM_CHECK_NO_RET(LinkToastContains("1 link(s) were not Jira issue links."));
    IM_CHECK_NO_RET(LinkToastContains("Only the first 64 KiB of the text was read."));
}

void CaseSameKeysOtherOrder(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-17") + " " + Link(kFirstHost, "LG-18"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    const std::size_t viewsAfterFirst = ListViews(ctx, sb.App()).size();
    sb.CloseNewPanes();
    SmatchetToastManager::Instance().ClearHistory();
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-18") + " " + Link(kFirstHost, "LG-17"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    const std::vector<ViewRow> views = ListViews(ctx, sb.App());
    IM_CHECK_EQ_NO_RET(static_cast<int>(views.size()), static_cast<int>(viewsAfterFirst));
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(views, KeyInJql({"LG-17", "LG-18"})), 1);
    IM_CHECK_NO_RET(LinkToastContains("Reused the saved view for these links."));
}

// ---- First answer ------------------------------------------------------------------------------------------------

void CaseAuthRejectOnFirstFetch(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-1"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive(kAuthDialog); }, 1500));
    IM_CHECK_STR_EQ_NO_RET(g_ui.linkGesture.auth.Authority.c_str(), kFirstHost);
    IM_CHECK_NO_RET(NoToastHoldsASentinel());
    ctx->SetRef(kAuthDialogRef);
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive(kAuthDialog) && !g_ui.linkGesture.auth.Pending; }, 60));
}

void CaseFirstAnswerFewerKeys(ImGuiTestContext* ctx, Sandbox& sb) {
    // The fixture answers every query with its LG-* issues, so ZZQ-404 is never found.
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-19") + " " + Link(kFirstHost, "ZZQ-404"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [] { return LinkToastContains("Jira returned 1 of the 2 issues asked for on lg-first.atlassian.net."); },
        1500));
}

void CaseFirstAnswerNone(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "ZZQ-1") + " " + Link(kFirstHost, "ZZQ-2"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(YieldUntil(
        ctx,
        [] { return LinkToastContains("Jira returned none of the 2 issues asked for on lg-first.atlassian.net."); },
        1500));
    IM_CHECK_NO_RET(LinkToastContains("Check the site's e-mail and API token in Preferences > Tracker."));
}

// ---- Offline ---------------------------------------------------------------------------------------------------

/// Waits until the first-fetch watches are done, or `seconds` of UI time have passed: a report a watch would make
/// has then been made.
void WaitFirstFetchWatches(ImGuiTestContext* ctx, double seconds) {
    const double until = ImGui::GetTime() + seconds;
    YieldUntil(ctx, [until] { return g_ui.linkGesture.watches.empty() || ImGui::GetTime() > until; }, 3600);
    ctx->Yield(4);
}

/// A failed first fetch on a dead network is the grid's to report: no account dialog, no "returned N of M".
void CheckNoFirstFetchReport() {
    IM_CHECK_NO_RET(!g_ui.linkGesture.auth.Pending);
    IM_CHECK_NO_RET(!WindowIsLive(kAuthDialog));
    IM_CHECK_NO_RET(!LinkToastContains("Jira returned"));
    IM_CHECK_NO_RET(!LinkToastContains("rejected the query"));
}

void CaseOfflinePasteOpensViewAndPane(ImGuiTestContext* ctx, Sandbox& sb) {
    // Up again before Sandbox::End syncs on the restored configuration.
    smatchet_tests::ScopedFakeNetworkReset networkReset;
    // While still online, sync the primary pane on the case's first site, so the site's cache holds LG-1..LG-40
    // whatever ran before (Sandbox::Begin syncs on the saved configuration, which names no site).
    sb.App()->SyncWithBackend(&g_ui.cfg);
    LINK_REQUIRE(YieldUntil(ctx, [&sb] { return !sb.App()->IsSyncPendingOrActive(); }, 600));
    ctx->Yield(4);
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-7"));
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-7"})), 1);
    IM_CHECK_NO_RET(LinkToastContains("Opened 1 issue link(s) on lg-first.atlassian.net."));
    // The pane shows the cached row of the pasted key and nothing else of the site's cache.
    const std::string paneId = sb.NewPaneIds().front();
    const bool onlyThePastedKey = YieldUntil(
        ctx,
        [&paneId] {
            const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
            return pane != nullptr && pane->ticketsSnapshot && pane->ticketsSnapshot->size() == 1 &&
                   pane->ticketsSnapshot->front().id == "LG-7";
        },
        900);
    if (!onlyThePastedKey) {
        // Say what the pane holds: an empty pane and a pane with another view's rows are different defects.
        const GridPane* held = FindGridPaneById(g_ui.gridPanes, paneId);
        std::string rows = "no snapshot";
        if (held != nullptr && held->ticketsSnapshot) {
            rows = std::to_string(held->ticketsSnapshot->size()) + " row(s):";
            for (std::size_t i = 0; i < held->ticketsSnapshot->size() && i < 5; ++i) {
                rows += " " + (*held->ticketsSnapshot)[i].id;
            }
        }
        ctx->LogError("the offline pane %s holds %s", paneId.c_str(), rows.c_str());
    }
    IM_CHECK_NO_RET(onlyThePastedKey);
    WaitFirstFetchWatches(ctx, 3.0);
    CheckNoFirstFetchReport();
    const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
    IM_CHECK_NO_RET(pane != nullptr && pane->ticketsSnapshot && pane->ticketsSnapshot->size() == 1);
}

void CaseOfflineAddSiteWritesConfigOnly(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::ScopedFakeNetworkReset networkReset;
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-12")));
    LINK_REQUIRE(WaitAddSiteArmed(ctx));
    ctx->SetRef(kSiteDialogRef);
    ctx->ItemClick("**/Add site");
    LINK_REQUIRE(sb.WaitOneNewPane());
    const JiraBackendInstance* added = smatchet::jira_backends::FindByHost(g_ui.cfg, kNewHost);
    LINK_REQUIRE(added != nullptr);
    IM_CHECK_NO_RET(added->Email.empty() && added->ApiToken.empty());
    IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.ActiveJiraDomain, kNewHost));
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [] { return smatchet::jira_backends::FindByHost(ConfigManager::Load(), kNewHost) != nullptr; }, 300));
    IM_CHECK_NO_RET(LinkToastContains("Added lg-new.atlassian.net as an additional Jira site"));
    WaitFirstFetchWatches(ctx, 3.0);
    CheckNoFirstFetchReport();
}

// ---- Dialog keys -------------------------------------------------------------------------------------------------

void CaseConsentDialogKeys(ImGuiTestContext* ctx, Sandbox& sb) {
    const ImGuiKey keys[] = {ImGuiKey_Enter, ImGuiKey_Escape};
    for (const ImGuiKey key : keys) {
        LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-20")));
        LINK_REQUIRE(WaitAddSiteArmed(ctx)); // armed or not, the keyboard stays on Cancel
        ctx->KeyPress(key);
        IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
        IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
        IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    }
    // A click inside the first quarter second does nothing. The case holds the dialog inside that window by moving
    // its opening time forward: the mouse travel of a test-engine click takes longer than a quarter second.
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-20")));
    g_ui.linkGesture.dialogOpenedAt = ImGui::GetTime() + 3600.0;
    ctx->SetRef(kSiteDialogRef);
    ctx->ItemClick("**/Add site", 0, ImGuiTestOpFlags_NoError);
    ctx->Yield(3);
    IM_CHECK_NO_RET(WindowIsLive(kSiteDialog));
    IM_CHECK_NO_RET(g_ui.linkGesture.stage == lg::Stage::AwaitConsent);
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
}

void CasePreferencesOnlyDialogKeys(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.showPreferences = false;
    const ImGuiKey keys[] = {ImGuiKey_Enter, ImGuiKey_Escape};
    for (const ImGuiKey key : keys) {
        LINK_REQUIRE(OpenSiteDialog(ctx, Link("jira.unknown-company.example", "LG-21")));
        ctx->KeyPress(key);
        IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
        IM_CHECK_NO_RET(!g_ui.showPreferences); // Enter cancels; Open Preferences is a click or Tab away
        IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
        IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    }
}

void CaseConsentClosedFromOutside(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-22")));
    // Focusing another window closes every popup above it, with no Cancel and no draw of the dialog.
    ctx->WindowFocus(kPrimaryRef, ImGuiTestOpFlags_NoError);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    ctx->Yield(6);
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
}

void CaseConsentCopyHost(ImGuiTestContext* ctx, Sandbox& sb) {
    (void)sb;
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-23")));
    ctx->SetRef(kSiteDialogRef);
    ctx->ItemClick("**/Copy host##LinkGestureCopyHost");
    ctx->Yield(2);
    const char* clip = ImGui::GetClipboardText();
    IM_CHECK_STR_EQ_NO_RET(clip != nullptr ? clip : "", kNewHost);
    IM_CHECK_NO_RET(WindowIsLive(kSiteDialog)); // Copy host does not close the dialog
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
}

void CaseDropWhileDialogOpen(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(OpenSiteDialog(ctx, Link(kNewHost, "LG-24")));
    IM_CHECK_NO_RET(!smatchet::ui::LinkTextDropAcceptable());
    smatchet::ui::PostFileDrop({Link(kFirstHost, "LG-25")}, -50.0f, -50.0f);
    IM_CHECK_NO_RET(!smatchet::ui::LinkTextPending()); // refused at the slot
    ctx->SetRef(kSiteDialogRef);
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(SiteDialogClosedAndIdle(ctx));
    ctx->Yield(10);
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-25"})), 0);
}

// ---- Messages, mobile, unsent edits ------------------------------------------------------------------------------

void CaseResultToast(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-26") + " " + Link(kFirstHost, "LG-27") + " https://example.com/not-jira");
    LINK_REQUIRE(sb.WaitOneNewPane());
    const ToastHistoryEntry* toast = LastLinkToast();
    LINK_REQUIRE(toast != nullptr);
    IM_CHECK_NO_RET(toast->Type == ToastType::Warning); // something was left out
    IM_CHECK_NO_RET(toast->Message.find("Opened 2 issue link(s) on lg-first.atlassian.net.") != std::string::npos);
    IM_CHECK_NO_RET(toast->Message.find("1 link(s) were not Jira issue links.") != std::string::npos);
    IM_CHECK_NO_RET(NoToastHoldsASentinel());
}

// ---- Bare issue keys (spec B6, design C10) ---------------------------------------------------------------------

/// Waits for a gesture that is not expected to open anything to finish: the bare-key lookup is asynchronous, so
/// "idle two frames after the paste" is not yet "nothing happened".
bool SettleQuietGesture(ImGuiTestContext* ctx) {
    ctx->Yield(30);
    const bool idle = YieldUntil(ctx, [] { return GestureIdle(); }, 600);
    ctx->Yield(6);
    return idle;
}

/// Puts one ticket of `project` into the ticket cache of `host`'s account, and takes it out again.
class ScopedCachedTicket {
  public:
    ScopedCachedTicket(AppController* app, const char* host, const std::string& id)
        : cache_(app->SyncCacheShared()), key_(smatchet::cache_keys::JiraSiteCacheKey(g_ui.cfg, host)), id_(id) {
        if (cache_) {
            CachedTicket t;
            t.id = id_;
            cache_->SaveTicket(key_, t);
        }
    }
    ~ScopedCachedTicket() {
        if (cache_) {
            cache_->DeleteTicket(key_, id_);
        }
    }
    bool Ok() const { return cache_ != nullptr; }
    ScopedCachedTicket(const ScopedCachedTicket&) = delete;
    ScopedCachedTicket& operator=(const ScopedCachedTicket&) = delete;

  private:
    std::shared_ptr<ISyncCache> cache_;
    std::string key_;
    std::string id_;
};

/// The picker's saved project list for `host`'s account, replaced by one project and removed again.
class ScopedSavedProjectList {
  public:
    ScopedSavedProjectList(AppController* app, const char* host, const std::string& projectKey)
        : lookups_(app->LookupCacheShared()), key_(smatchet::cache_keys::JiraSiteCacheKey(g_ui.cfg, host)) {
        if (lookups_) {
            RemoteProject p;
            p.id = "9001";
            p.key = projectKey;
            p.displayName = "Saved project";
            lookups_->UpsertLookup(key_, smatchet::lookup::kProjectsKind, smatchet::lookup::kProjectsKey,
                                   smatchet::lookup::SerializeProjects({p}));
        }
    }
    ~ScopedSavedProjectList() {
        if (lookups_) {
            lookups_->DeleteLookup(key_, smatchet::lookup::kProjectsKind, smatchet::lookup::kProjectsKey);
        }
    }
    bool Ok() const { return lookups_ != nullptr; }
    ScopedSavedProjectList(const ScopedSavedProjectList&) = delete;
    ScopedSavedProjectList& operator=(const ScopedSavedProjectList&) = delete;

  private:
    std::shared_ptr<ILookupCache> lookups_;
    std::string key_;
};

void CaseBareKeyKnownFromCache(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::RequestedDomainLog::Reset(); // the log is process-wide: earlier cases requested other hosts
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "LG-2");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-2"})), 1);
    IM_CHECK_NO_RET(LinkToastContains("Opened 1 issue link(s) on lg-first.atlassian.net."));
    IM_CHECK_NO_RET(!DomainRequested(kNewHost));
    IM_CHECK_NO_RET(NoToastHoldsASentinel());
}

void CaseBareKeyOfflineKnownFromSavedList(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::ScopedFakeNetworkReset networkReset;
    // Online first, so the site's cache is whole whatever ran before (as the offline link case does).
    sb.App()->SyncWithBackend(&g_ui.cfg);
    LINK_REQUIRE(YieldUntil(ctx, [&sb] { return !sb.App()->IsSyncPendingOrActive(); }, 600));
    ctx->Yield(4);
    // OFFP has no cached ticket on the site: only the project list the picker saved can make it known.
    ScopedSavedProjectList saved(sb.App(), kFirstHost, "OFFP");
    LINK_REQUIRE(saved.Ok());
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "OFFP-1");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"OFFP-1"})), 1);
    IM_CHECK_NO_RET(LinkToastContains("Opened 1 issue link(s) on lg-first.atlassian.net."));
    WaitFirstFetchWatches(ctx, 3.0);
    CheckNoFirstFetchReport();
}

void CaseTextDropBareKey(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(smatchet::ui::LinkTextDropAcceptable());
    smatchet::ui::PostLinkTextDrop("LG-11", false);
    IM_CHECK_NO_RET(smatchet::ui::LinkTextPending());
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-11"})), 1);
}

void CaseBareKeysUnknownInSentence(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "Fixed UTF-8 handling, see SHA-256 and COVID-19.");
    IM_CHECK_NO_RET(SettleQuietGesture(ctx));
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(static_cast<int>(ListViews(ctx, sb.App()).size()), static_cast<int>(sb.ViewCountAtBegin()));
    IM_CHECK_NO_RET(!AnyLinkToast()); // no message, and no "looking up" cue either
    IM_CHECK_NO_RET(!WindowIsLive(kSiteDialog));
}

void CaseBareKeyOnlyUnknownProjectWarns(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "NOPE-1");
    IM_CHECK_NO_RET(SettleQuietGesture(ctx));
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(static_cast<int>(ListViews(ctx, sb.App()).size()), static_cast<int>(sb.ViewCountAtBegin()));
    const ToastHistoryEntry* toast = LastLinkToast();
    LINK_REQUIRE(toast != nullptr);
    IM_CHECK_NO_RET(toast->Type == ToastType::Warning);
    IM_CHECK_NO_RET(toast->Message.find("No Jira site you use is known to have the project NOPE.") !=
                    std::string::npos);
    // Once: a second look at the toast history finds exactly one warning.
    int warnings = 0;
    for (const ToastHistoryEntry& e : SmatchetToastManager::Instance().History()) {
        warnings += (e.Title == kToastTitle && e.Message.find("NOPE") != std::string::npos) ? 1 : 0;
    }
    IM_CHECK_EQ_NO_RET(warnings, 1);
}

void CaseBareKeyNeverCallsOrWritesUnknownHost(ImGuiTestContext* ctx, Sandbox& sb) {
    smatchet_tests::RequestedDomainLog::Reset(); // the log is process-wide: earlier cases requested other hosts
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "NOPE-1 LG-3");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin()); // no site added, none edited
    IM_CHECK_NO_RET(!DomainRequested(kNewHost));
    IM_CHECK_NO_RET(!DomainRequested(kSecondHost));
    IM_CHECK_NO_RET(!WindowIsLive(kSiteDialog));
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-3"})), 1);
}

void CaseBareKeyMixedWithLink(ImGuiTestContext* ctx, Sandbox& sb) {
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, Link(kFirstHost, "LG-1") + " and LG-2, also NOPE-9");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-1", "LG-2"})), 1);
    const ToastHistoryEntry* toast = LastLinkToast();
    LINK_REQUIRE(toast != nullptr);
    IM_CHECK_NO_RET(toast->Type == ToastType::Warning);
    IM_CHECK_NO_RET(toast->Message.find("Opened 2 issue link(s) on lg-first.atlassian.net.") != std::string::npos);
    IM_CHECK_NO_RET(toast->Message.find("1 issue key(s) were not opened: no project known on this site.") !=
                    std::string::npos);
    IM_CHECK_NO_RET(SiteDomains() == sb.SitesAtBegin());
}

void CaseBareKeyKnownOnlyOnOtherSite(ImGuiTestContext* ctx, Sandbox& sb) {
    // LGSEC is a project only the second site's cache holds a ticket of.
    ScopedCachedTicket cached(sb.App(), kSecondHost, "LGSEC-1");
    LINK_REQUIRE(cached.Ok());
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    Paste(ctx, "LGSEC-1");
    LINK_REQUIRE(sb.WaitOneNewPane());
    IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.Domain, kSecondHost)); // switched, as a link would
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LGSEC-1"})), 1);
    IM_CHECK_NO_RET(LinkToastContains("Opened 1 issue link(s) on lg-second.atlassian.net."));
    IM_CHECK_NO_RET(LinkToastContains("The active Jira site is now lg-second.atlassian.net"));
}

void CaseMobileDiscards(ImGuiTestContext* ctx, Sandbox& sb) {
    g_ui.cfg.UiMode = UiMode::Mobile;
    const bool mobile = YieldUntil(ctx, [] { return g_ui.effectiveUiMode == EffectiveUiMode::Mobile; }, 300);
    IM_CHECK_NO_RET(mobile);
    if (mobile) {
        ctx->Yield(2);
        IM_CHECK_NO_RET(!smatchet::ui::LinkTextDropAcceptable());
        smatchet::ui::PostLinkTextPaste(Link(kFirstHost, "LG-28"), false);
        IM_CHECK_NO_RET(smatchet::ui::LinkTextPending());
        ctx->Yield(3);
        IM_CHECK_NO_RET(GestureIdle()); // taken and discarded
    }
    g_ui.cfg.UiMode = UiMode::Desktop;
    IM_CHECK_NO_RET(YieldUntil(ctx, [] {
        g_ui.requestActiveProjectFocus = true;
        return g_ui.effectiveUiMode == EffectiveUiMode::Desktop && !g_ui.mobileDockSeeded && WindowIsLive(kPrimary);
    }));
    ctx->Yield(6);
    IM_CHECK_NO_RET(sb.NewPaneIds().empty());
    IM_CHECK_EQ_NO_RET(CountViewsWithJql(ListViews(ctx, sb.App()), KeyInJql({"LG-28"})), 0);
}

// Releases the fixture's hold on updateIssueFields however the case ends, so the held commit can finish.
struct HoldRelease {
    ~HoldRelease() { smatchet_tests::JiraFakeTrackerFixture::ReleaseUpdateIssueFieldsHold(); }
};

// Ticks in an open tick-box dropdown are a write too, though none is queued yet.
void CaseKnownSiteSwitchWaitsForOpenTicks(ImGuiTestContext* ctx, Sandbox& sb) {
    BucketE::UiTestWriteScope writeScope;
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    LINK_REQUIRE(YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 600));
    PendingFieldEdit edit;
    edit.IssueId = "LG-1";
    TrackerField labels;
    labels.Id = "labels";
    edit.Field = labels;
    edit.Values = {"ticked"};
    edit.Target = sb.App()->LatchPendingActionTarget();
    GridListEdit planted;
    planted.Key = "LG-1::labels";
    planted.Edit = std::make_shared<PendingFieldEdit>(edit);
    planted.DrawnFrame = ImGui::GetFrameCount();
    g_ui.gridPanes.front().gridState.ListEdit = planted;
    const KeepListOpen keepOpen;
    const std::string domainBefore = g_ui.cfg.Domain;
    Paste(ctx, Link(kSecondHost, "LG-2"));
    const bool waits = YieldUntil(ctx, [] { return g_ui.linkGesture.stage == lg::Stage::AwaitEditsDrain; }, 60);
    bool switched = false;
    const bool gaveUp = YieldUntil(
        ctx,
        [&] {
            switched = switched || g_ui.cfg.Domain != domainBefore || !sb.NewPaneIds().empty();
            return GestureIdle();
        },
        1200);
    const bool stillOpen = g_ui.gridPanes.front().gridState.ListEdit.Edit != nullptr;
    g_ui.gridPanes.front().gridState.ListEdit = GridListEdit(); // nothing is sent
    IM_CHECK_NO_RET(waits);
    IM_CHECK_NO_RET(gaveUp);
    IM_CHECK_NO_RET(stillOpen);
    IM_CHECK_NO_RET(!switched);
}

// Edits a save before suspend handed to its worker are a write still on its way, though the grid's own queue is empty.
void CaseKnownSiteSwitchWaitsForSuspendSave(ImGuiTestContext* ctx, Sandbox& sb) {
    BucketE::UiTestWriteScope writeScope;
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    LINK_REQUIRE(YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 600));
    PendingFieldEdit edit;
    edit.IssueId = "LG-1";
    TrackerField field;
    field.Id = "summary";
    field.Name = "Summary";
    field.Type = "string";
    edit.Field = field;
    edit.Values = {"Held by a save before suspend"};
    edit.Target = sb.App()->LatchPendingActionTarget();
    g_ui.queuedFieldEdits.push_back(edit);
    // The worker is made and never runs, as when a quit follows: the rows stay with the save.
    smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::RunSuspendSave);
    SaveUnsentGridFieldEditsBeforeSuspend(*sb.App(), g_ui, std::chrono::milliseconds(100));
    const bool held = g_ui.suspendSave != nullptr && g_ui.queuedFieldEdits.empty();
    const std::string domainBefore = g_ui.cfg.Domain;
    bool waits = false;
    bool gaveUp = false;
    bool switched = false;
    if (held) {
        Paste(ctx, Link(kSecondHost, "LG-2"));
        waits = YieldUntil(ctx, [] { return g_ui.linkGesture.stage == lg::Stage::AwaitEditsDrain; }, 60);
        gaveUp = YieldUntil(
            ctx,
            [&] {
                switched = switched || g_ui.cfg.Domain != domainBefore || !sb.NewPaneIds().empty();
                return GestureIdle();
            },
            1200);
    }
    const bool stillHeld = g_ui.suspendSave != nullptr;
    smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::None);
    StashUnsentGridFieldEditsForShutdown(*sb.App(), g_ui); // nothing is sent or queued: the rows are taken back
    sb.App()->StashUnsentFieldEdits(UnsentFieldEdits());
    LINK_REQUIRE(held);
    IM_CHECK_NO_RET(waits);
    IM_CHECK_NO_RET(gaveUp);
    IM_CHECK_NO_RET(stillHeld);
    IM_CHECK_NO_RET(!switched);
}

void CaseKnownSiteSwitchWaitsForEdits(ImGuiTestContext* ctx, Sandbox& sb) {
    BucketE::UiTestWriteScope writeScope;
    HoldRelease release;
    LINK_REQUIRE(FocusPrimaryNoSelection(ctx));
    LINK_REQUIRE(YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 600));
    // A tracker Error banner (a fixture with no field catalog raises one) makes the edit pump hold every edit as
    // read-only, so nothing could go in flight: fail on that cause, not on a missing hold.
    const bool pumpWritable = YieldUntil(
        ctx,
        [&sb] {
            return sb.App()->GetTrackerConnectivityBannerForUi(nullptr).Kind !=
                   TrackerConnectivityBannerForUi::Level::Error;
        },
        300);
    if (!pumpWritable) {
        ctx->LogError("the tracker shows an Error banner, so the grid edit pump is read-only");
    }
    LINK_REQUIRE(pumpWritable);
    // A summary edit for the focused Jira pane; the fixture holds its UpdateIssueFields, so it stays in flight.
    PendingFieldEdit edit;
    edit.IssueId = "LG-1";
    TrackerField field;
    field.Id = "summary";
    field.Name = "Summary";
    field.Type = "string";
    edit.Field = field;
    edit.Values = {"Held by the link gesture test"};
    edit.Target = sb.App()->LatchPendingActionTarget();
    g_ui.queuedFieldEdits.push_back(edit);
    const bool held = YieldUntil(ctx, [] { return g_ui.hasInFlightEdit; }, 120);
    if (!held) {
        ctx->LogError("the held grid edit never went in flight: the pump did not send it, or the hold was not reached");
    }
    LINK_REQUIRE(held);
    const std::string domainBefore = g_ui.cfg.Domain;
    const double start = ImGui::GetTime();
    Paste(ctx, Link(kSecondHost, "LG-2"));
    LINK_REQUIRE(YieldUntil(ctx, [] { return g_ui.linkGesture.stage == lg::Stage::AwaitEditsDrain; }, 60));
    bool switched = false;
    const bool gaveUp = YieldUntil(
        ctx,
        [&] {
            switched = switched || g_ui.cfg.Domain != domainBefore || !sb.NewPaneIds().empty();
            return GestureIdle();
        },
        1200);
    IM_CHECK_NO_RET(gaveUp);
    IM_CHECK_NO_RET(!switched);
    IM_CHECK_NO_RET(g_ui.hasInFlightEdit); // the hold was still on when the gesture gave up
    IM_CHECK_NO_RET(ImGui::GetTime() - start >= 2.0);
    IM_CHECK_NO_RET(LinkToastContains("still being sent to the tracker"));
    smatchet_tests::JiraFakeTrackerFixture::ReleaseUpdateIssueFieldsHold();
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 900));
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.Domain.c_str(), domainBefore.c_str());
}

const LinkCase kCases[] = {
    {"Paste_TwoFirstSiteLinks_CreatesViewAndFocusedPane", kBasicFixture, Sites::FirstOnly, CasePasteTwoFirstSiteLinks},
    {"ViewPickedWhilePaneIsRequested_PaneKeepsTheLinks", kBasicFixture, Sites::FirstOnly,
     CaseViewPickedWhilePaneIsRequested},
    {"Paste_FromNonGridWindow_OpensView", kBasicFixture, Sites::FirstOnly, CasePasteFromNonGridWindow},
    {"Paste_WithActiveCell_DoesCellPaste_NoView", kBasicFixture, Sites::FirstOnly, CasePasteWithActiveCell},
    {"Paste_InTextField_InsertsText_NoView", kBasicFixture, Sites::FirstOnly, CasePasteInTextField},
    {"ShiftInsert_SameGating", kBasicFixture, Sites::FirstOnly, CaseShiftInsertSameGating},
    {"Paste_IntoAnArmedShortcutCapture_NoView", kBasicFixture, Sites::FirstOnly, CasePasteWhileCapturing},
    {"Paste_NoJiraLink_NoChange", kBasicFixture, Sites::FirstOnly, CasePasteNoJiraLink},
    {"Drop_TextWithoutLink_Silent", kBasicFixture, Sites::FirstOnly, CaseDropTextWithoutLink},
    {"Drop_MdFile_OpensPlanDocs", kBasicFixture, Sites::FirstOnly, CaseDropMdFile},
    {"X11UrlDrop_OpensView_UrlEndingMd_NotOpenedAsFile", kBasicFixture, Sites::FirstOnly, CaseX11UrlDrop},
    {"TextDropThroughSeam_OpensView", kBasicFixture, Sites::FirstOnly, CaseTextDropThroughSeam},
    {"UnknownCloudHost_Consent_NoCallBeforeAdd_ThenAddSiteSavesExtra", kBasicFixture, Sites::FirstOnly,
     CaseUnknownCloudHostConsent},
    {"UnknownNonCloudHosts_NoAddSite_NoConfigWrite", kBasicFixture, Sites::FirstOnly, CaseUnknownNonCloudHosts},
    {"OpenPreferences_FromUnknownHost_NoPrefill", kBasicFixture, Sites::FirstOnly, CaseOpenPreferencesNoPrefill},
    {"KnownSelfHostedInheritingRow_SwitchRefused", kBasicFixture, Sites::SelfHostedInheriting,
     CaseKnownSelfHostedInheriting},
    {"TwoSites_ActiveWins_OthersReported", kBasicFixture, Sites::SecondWithOwnAccount, CaseTwoSitesActiveWins},
    {"OverCaps_CutAndReported", kBasicFixture, Sites::FirstOnly, CaseOverCaps},
    {"SameKeysOtherOrder_ReusesView", kBasicFixture, Sites::FirstOnly, CaseSameKeysOtherOrder},
    {"AuthRejectOnFirstFetch_ShowsDialog", kAuthFixture, Sites::FirstOnly, CaseAuthRejectOnFirstFetch},
    {"FirstAnswerFewerKeys_ToastsFoundNofM", kBasicFixture, Sites::FirstOnly, CaseFirstAnswerFewerKeys},
    {"FirstAnswerNone_ToastPointsAtPreferences", kBasicFixture, Sites::FirstOnly, CaseFirstAnswerNone},
    {"ConsentDialog_EnterEsc_Cancel_EarlyClickIgnored", kBasicFixture, Sites::FirstOnly, CaseConsentDialogKeys},
    {"PreferencesOnlyDialog_EnterEsc_Cancel", kBasicFixture, Sites::FirstOnly, CasePreferencesOnlyDialogKeys},
    {"ConsentDialog_ClosedFromOutside_IsCancel", kBasicFixture, Sites::FirstOnly, CaseConsentClosedFromOutside},
    {"ConsentDialog_CopyHost_PutsAuthorityOnClipboard", kBasicFixture, Sites::FirstOnly, CaseConsentCopyHost},
    {"DropWhileDialogOpen_Refused", kBasicFixture, Sites::FirstOnly, CaseDropWhileDialogOpen},
    {"ResultToast_NamesCountHostAndLeftOuts", kBasicFixture, Sites::FirstOnly, CaseResultToast},
    {"BareKey_KnownFromCache_OpensView", kBasicFixture, Sites::FirstOnly, CaseBareKeyKnownFromCache},
    {"BareKey_Offline_KnownFromSavedList_OpensView", kBasicFixture, Sites::FirstOnly,
     CaseBareKeyOfflineKnownFromSavedList},
    {"TextDropThroughSeam_BareKey_OpensView", kBasicFixture, Sites::FirstOnly, CaseTextDropBareKey},
    {"BareKeys_UnknownProjectInSentence_NoViewNoToast", kBasicFixture, Sites::FirstOnly, CaseBareKeysUnknownInSentence},
    {"BareKeyOnly_UnknownProject_WarnsOnce", kBasicFixture, Sites::FirstOnly, CaseBareKeyOnlyUnknownProjectWarns},
    {"BareKey_NeverCallsOrWritesUnknownHost", kBasicFixture, Sites::SecondWithOwnAccount,
     CaseBareKeyNeverCallsOrWritesUnknownHost},
    {"BareKeys_MixedWithLink_JoinChosenSite_NotOpenedCounted", kBasicFixture, Sites::FirstOnly,
     CaseBareKeyMixedWithLink},
    {"BareKey_KnownOnlyOnOtherSite_SwitchesLikeALink", kBasicFixture, Sites::SecondWithOwnAccount,
     CaseBareKeyKnownOnlyOnOtherSite},
    {"MobileMode_DiscardsGesture", kBasicFixture, Sites::FirstOnly, CaseMobileDiscards},
    {"Offline_PasteOpensViewAndPane_NoFirstFetchReport", kBasicFixture, Sites::FirstOnly,
     CaseOfflinePasteOpensViewAndPane},
    {"Offline_AddSite_WritesConfigOnly_NoFirstFetchReport", kBasicFixture, Sites::FirstOnly,
     CaseOfflineAddSiteWritesConfigOnly},
    {"KnownSiteSwitch_WithPendingGridEdits_WaitsThenGivesUp", kHoldFixture, Sites::SecondWithOwnAccount,
     CaseKnownSiteSwitchWaitsForEdits},
    {"KnownSiteSwitch_WithOpenTicks_WaitsThenGivesUp", kBasicFixture, Sites::SecondWithOwnAccount,
     CaseKnownSiteSwitchWaitsForOpenTicks},
    {"KnownSiteSwitch_WithASaveBeforeSuspendUnfinished_WaitsThenGivesUp", kBasicFixture, Sites::SecondWithOwnAccount,
     CaseKnownSiteSwitchWaitsForSuspendSave},
};

void RunLinkCase(ImGuiTestContext* ctx) {
    const LinkCase& c = *static_cast<const LinkCase*>(ctx->Test->UserData);
    Sandbox sb;
    if (!sb.Begin(ctx, c)) {
        sb.End();
        return;
    }
    c.Body(ctx, sb);
    sb.End();
}

} // namespace

extern "C" void SmatchetRegisterJiraLinkGestureTests(ImGuiTestEngine* engine) {
    for (const LinkCase& c : kCases) {
        ImGuiTest* t = IM_REGISTER_TEST(engine, kGroup, c.Name);
        t->UserData = const_cast<LinkCase*>(&c);
        t->GuiFunc = DrawTextHost;
        t->TestFunc = RunLinkCase;
    }
}

#endif // SMATCHET_BUILD_UI_TESTS
