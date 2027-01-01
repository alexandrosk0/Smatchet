// grid_pane_windows.test.cpp — bucket-E smoke for multi-grid-tabs Slice 2
// (docs/plans/multi-grid-tabs.md plan items 14-16, ADR-0018).
//
// Boot-open-assert coverage for the dockable grid-pane windows:
//   1. new   — click the "+" pane button in the primary grid window; assert a
//              second GridPane materialises and its window goes live.
//   2. split — DockInto the new pane window to the RIGHT of the primary window;
//              assert BOTH windows are Active the same frame (side-by-side, two
//              visible re-entrant grid renders per frame).
//   3. focus — the new pane window holds focus; assert focusedPaneId follows
//              (the Slice-2 single-live-context hand-over trigger).
//   4. close — WindowClose the new pane; assert the pane is removed and focus
//              falls back to the surviving pane (min-1 invariant).
//   5. caret — with a second Jira site configured, the "+" split button shows its
//              backend-picker caret and lists one row per Jira site (#2444).
//   6. site  — clicking the other site's row switches the active Jira site and
//              opens a pane that does not inherit the source pane's rows.
//   7. keys  — the tab keys (INPUT_UX_AUDIT.md #143-#146): Ctrl+T opens a tab, Ctrl+1..9 and
//              Ctrl+Tab move between tabs, Ctrl+W closes the focused one (never the only one,
//              never while typing) and pane.reopen brings it back.
//   8. create — the new-issue row of a pane on a second tracker files the issue there, without
//              asking for an issue type that tracker does not have (#2882).
//
// Follows the funcsize_grid_render.test.cpp fixture-coupled recipe: fixture-gate,
// boot-check, sync, data-check, focus latch, bare-ref widget probes. Registered
// behind the spawn-warmup gate like every other bucket-E test.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "Config/JiraBackendInstancesPure.h"
#include "FakeNetworkSwitch.h"       // the offline two-site case
#include "SmatchetGridPaneWindows.h" // MarkPanesDirty, FlushPanesSave
#include "SmatchetGridUiSupport.h"   // CancelUnfinishedNewIssueForGridChange
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/PaneBackendTargetsPure.h"
#include "Ui/SmatchetDialogScope.h" // AnyModalDialogOpen
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Logger.h"
#include "RecentSelections.h" // a test scope for the recent queries
#include "TicketGridModel.h"  // GridCatalogCue
#include "UiTestWriteScope.h"
#include "prefs_test_fixture.h"
#include "two_tracker_panes.h"
#include "views_on_disk.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — docked-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <nlohmann/json.hpp>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// Like YieldUntil, but pred() must hold on holdFrames consecutive frames — for focus state, where a
// one-frame sighting can still be reverted by the host's two-frame focus debounce.
template <typename Pred>
bool YieldUntilHeld(ImGuiTestContext* ctx, Pred pred, int holdFrames = 5, int maxFrames = 300) {
    int held = 0;
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        held = pred() ? held + 1 : 0;
        if (held >= holdFrames) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

bool FixtureEnvSet() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const bool set = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") != nullptr;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return set;
}

// Dispatches from a worker thread, as an MCP or Lua call arrives, and keeps frames running while the command
// hops to the UI thread. Joining first would hang: the worker would wait on this thread.
smatchet::cmd::CommandResult DispatchFromWorker(ImGuiTestContext* ctx, AppController* app, const char* name,
                                                const nlohmann::json& args) {
    std::atomic<bool> done{false};
    smatchet::cmd::CommandResult result;
    std::thread caller([&] {
        smatchet::cmd::CommandContext cc;
        cc.Source = smatchet::cmd::CommandSource::Mcp;
        cc.ConfirmedDestructive = true; // view.delete
        result = app->Commands().Dispatch(name, args, cc);
        done.store(true);
    });
    while (!done.load()) {
        ctx->Yield(); // the join below must never run while the worker still waits on this thread
    }
    caller.join();
    return result;
}

// Primary grid-pane window title (the app's active-project window).
const char* kPrimary = "Smatchet - Active Project";

// Shared boot preamble for the multi-grid tests: fixture gate + backend sync + primary pane
// live/focused + panes-loaded check. Returns the booted app, or nullptr after a logged skip/check
// (the caller returns on nullptr).
AppController* BootSyncPrimaryLive(ImGuiTestContext* ctx) {
    if (!FixtureEnvSet()) {
        ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
        return nullptr;
    }
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
        return nullptr;
    }
    // Suppress the first-run Whisper setup banner (##WhisperSetupBanner), which otherwise floats over
    // the grid header row and swallows the "+##PaneAdd" click on a clean profile. Makes the panes
    // tests self-contained instead of relying on the driver pre-seeding whisper_setup_completed.
    g_ui.cfg.WhisperSetupCompleted = true;
    app->SyncWithBackend();
    const bool syncDone = YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); });
    IM_CHECK_NO_RET(syncDone);
    IM_CHECK_NO_RET(!app->GetActiveTickets().empty());

    ctx->SetRef(kPrimary);
    const bool primaryLive = YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        return WindowIsLive(kPrimary);
    });
    IM_CHECK_NO_RET(primaryLive);
    if (!primaryLive) {
        return nullptr;
    }
    IM_CHECK_NO_RET(g_ui.gridPanesLoaded);
    IM_CHECK_NO_RET(g_ui.gridPanes.size() == 1); // IM_CHECK_EQ_NO_RET returns void — invalid in this helper
    return app;
}

} // namespace

// ---------------------------------------------------------------------------
// GridPanes / PaneNewSplitFocusClose
// ---------------------------------------------------------------------------
static void RegisterGridPaneNewSplitFocusClose(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "PaneNewSplitFocusClose");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }

        // 1. NEW — click the "+" pane button (submitted right after the window Begin). The
        // ##WhisperSetupBanner that would otherwise float over this header row is suppressed in
        // BootSyncPrimaryLive (cfg.WhisperSetupCompleted), so the click lands on any profile.
        ctx->ItemClick("+##PaneAdd");
        const bool paneAdded = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
        IM_CHECK_NO_RET(paneAdded);
        if (!paneAdded) {
            return;
        }

        // The new pane's window name is cached during its first draw.
        const bool nameReady = YieldUntil(ctx, [&] { return !g_ui.gridPanes[1].cachedWindowName.empty(); });
        IM_CHECK_NO_RET(nameReady);
        if (!nameReady) {
            return;
        }
        const std::string paneTwoName = g_ui.gridPanes[1].cachedWindowName; // "<title>###GridPane:pane-2"
        const std::string paneTwoId = g_ui.gridPanes[1].id;
        const bool paneTwoLive = YieldUntil(ctx, [&] { return WindowIsLive(paneTwoName.c_str()); });
        IM_CHECK_NO_RET(paneTwoLive);

        // 3. FOCUS — the freshly opened pane window takes ImGui focus; the host must
        // flip focusedPaneId (the Slice-2 live-context hand-over trigger).
        const bool focusFollowed = YieldUntil(ctx, [&] { return g_ui.focusedPaneId == paneTwoId; });
        IM_CHECK_NO_RET(focusFollowed);

        // 2. SPLIT — drag pane 2 to the RIGHT of the primary window; both grids must
        // then be visible (Active) in the same frame: two re-entrant renders/frame.
        bool splitDone = false;
        if (paneTwoLive) {
            // Absolute "//" refs — the test is under SetRef(kPrimary), and DockInto
            // resolves bare names relative to that (which dangles for window names).
            const std::string paneTwoAbsRef = std::string("//") + paneTwoName;
            const std::string primaryAbsRef = std::string("//") + kPrimary;
            ctx->DockInto(paneTwoAbsRef.c_str(), primaryAbsRef.c_str(), ImGuiDir_Right);
            const bool bothVisible =
                YieldUntil(ctx, [&] { return WindowIsLive(kPrimary) && WindowIsLive(paneTwoName.c_str()); });
            IM_CHECK_NO_RET(bothVisible);
            splitDone = bothVisible;
        }

        // 3b. SORT-CLICK INTO A NOT-YET-FOCUSED PANE — a
        // header sort click lands on the SAME frame ImGui moves window focus; the
        // view mirror must run off the live focus report, not last frame's
        // pane.focused. Focus the PRIMARY pane first, then click pane 2's "ID"
        // header and require the session view-sort dirty flags to flip (the mirror
        // marks dirty only when the view's sort rules actually changed).
        if (splitDone) {
            // Programmatic window focus — the requestActiveProjectFocus latch only
            // applies to the session-FOCUSED pane, which is pane 2 right now.
            ctx->WindowFocus("//Smatchet - Active Project");
            const bool primaryRefocused = YieldUntil(ctx, [&] { return g_ui.focusedPaneId == "main"; });
            IM_CHECK_NO_RET(primaryRefocused);
            if (primaryRefocused) {
                // column-view-save-simplification: sort autosaves straight onto the live view
                // (no more viewSortDirty/viewsDirty flags) — the mirror having run is now
                // observed via the debounced layout-autosave arm going from disarmed
                // (time_point::max()) to a concrete due time.
                g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
                const std::string paneTwoTableRef = std::string("//") + paneTwoName + "/TicketGrid";
                ctx->TableClickHeader(paneTwoTableRef.c_str(), "ID");
                const bool sortMirrored = YieldUntil(
                    ctx, [&] { return g_ui.viewLayoutSaveAt != std::chrono::steady_clock::time_point::max(); });
                IM_CHECK_NO_RET(sortMirrored); // HIGH-3: mirror survives the focus-click frame
                const bool focusFollowedClick = YieldUntil(ctx, [&] { return g_ui.focusedPaneId == paneTwoId; });
                IM_CHECK_NO_RET(focusFollowedClick);
            }
        }

        // Record the survivor's saved view BEFORE the close so we can assert the
        // focused-close hand-over never rebinds it.
        const std::string survivorViewIdBeforeClose = g_ui.gridPanes.front().viewId;

        // 4. CLOSE — flip the pane's open flag exactly as the tab X writes it (the X
        // is stock ImGui; ImGuiTestContext::WindowClose can't reach a docked tab's
        // close button by window ref). The host sweep must remove the pane, keep the
        // min-1 invariant, and fall focus back to the survivor.
        if (GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId)) {
            paneTwo->open = false;
        }
        const bool paneClosed = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; });
        IM_CHECK_NO_RET(paneClosed);
        if (paneClosed) {
            IM_CHECK_EQ_NO_RET(g_ui.gridPanes.front().open, true);
            const bool focusFellBack = YieldUntil(ctx, [&] { return g_ui.focusedPaneId == g_ui.gridPanes.front().id; });
            IM_CHECK_NO_RET(focusFellBack);
            // HIGH-2: the survivor keeps ITS OWN saved view across the host focus
            // reassignment + the following frames' steady-state sync (the bug rebound
            // it to the closed pane's still-active view and persisted the loss).
            ctx->Yield();
            ctx->Yield();
            ctx->Yield();
            IM_CHECK_STR_EQ_NO_RET(g_ui.gridPanes.front().viewId.c_str(), survivorViewIdBeforeClose.c_str());
        }
    };
}

namespace {

struct PaneTwo {
    std::string Id;
    std::string Name; ///< its window name
};

// Closes pane 2 to restore the one-pane start every test boots into.
void ClosePaneTwo(ImGuiTestContext* ctx, const std::string& paneTwoId) {
    if (GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId)) {
        paneTwo->open = false;
    }
    const bool closed = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; });
    IM_CHECK_NO_RET(closed);
}

// Opens a second pane with the "+" button and docks it to the right of the primary, so both are on screen. On true the
// caller ends with ClosePaneTwo; on false (checked) nothing is left open.
bool OpenPaneTwoBesidePrimary(ImGuiTestContext* ctx, PaneTwo& out) {
    ctx->SetRef(kPrimary);
    ctx->ItemClick("+##PaneAdd");
    const bool paneAdded = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
    IM_CHECK_NO_RET(paneAdded);
    if (!paneAdded) {
        return false;
    }
    out.Id = g_ui.gridPanes[1].id;
    // Let the "+" hand-off settle before moving focus anywhere. The new pane docks as a TAB in the primary's node and
    // re-selects its own tab for selectTabFrames frames, pulling ImGui focus back with it; a focus move issued inside
    // that window is undone a frame later.
    const bool settled = YieldUntil(ctx, [&] {
        const GridPane* pane = FindGridPaneById(g_ui.gridPanes, out.Id);
        return pane != nullptr && !pane->cachedWindowName.empty() && pane->selectTabFrames == 0 &&
               g_ui.focusedPaneId == out.Id && WindowIsLive(pane->cachedWindowName.c_str());
    });
    IM_CHECK_NO_RET(settled);
    if (!settled) {
        ClosePaneTwo(ctx, out.Id);
        return false;
    }
    out.Name = FindGridPaneById(g_ui.gridPanes, out.Id)->cachedWindowName;
    // A tab behind the primary is not visible (its Begin returns false), so split.
    ctx->DockInto((std::string("//") + out.Name).c_str(), (std::string("//") + kPrimary).c_str(), ImGuiDir_Right);
    const bool bothVisible = YieldUntil(ctx, [&] { return WindowIsLive(kPrimary) && WindowIsLive(out.Name.c_str()); });
    IM_CHECK_NO_RET(bothVisible);
    if (!bothVisible) {
        ClosePaneTwo(ctx, out.Id);
    }
    return bothVisible;
}

} // namespace

// ---------------------------------------------------------------------------
// GridPanes / NonFocusedVisiblePaneReceivesTickets (multi-grid Slice 3)
//
// Behaviour (1): a non-focused but VISIBLE pane goes live and receives its own ticket rows
// (EnsurePaneLiveSyncStarted one-shot kick). Open a 2nd pane, split it to the right of the primary
// so both windows are on screen, refocus the primary so pane 2 is non-focused-but-visible, and
// assert pane 2's own AppController context is live with a non-empty snapshot that the pane draws —
// a regression that stopped a visible pane syncing would be silent. The rows may come from the
// cache seed, so this proves the kick, not TickAllContexts streaming.
// ---------------------------------------------------------------------------
static void RegisterNonFocusedVisiblePaneSyncs(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "NonFocusedVisiblePaneReceivesTickets");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        PaneTwo paneTwo;
        if (!OpenPaneTwoBesidePrimary(ctx, paneTwo)) {
            return;
        }
        const std::string& paneTwoId = paneTwo.Id;
        const std::string& paneTwoName = paneTwo.Name;
        const auto closePaneTwo = [&] { ClosePaneTwo(ctx, paneTwoId); };
        const std::string primaryAbsRef = std::string("//") + kPrimary;

        // Refocus the PRIMARY so pane 2 is non-focused BUT still visible. The host adopts a focus
        // report only after two consecutive frames, so require the state to HOLD rather than
        // accepting a single-frame sighting. Pane 2's context must stay live and keep receiving rows.
        ctx->WindowFocus(primaryAbsRef.c_str());
        const bool nonFocusedVisible = YieldUntilHeld(ctx, [&] {
            return g_ui.focusedPaneId == "main" && WindowIsLive(kPrimary) && WindowIsLive(paneTwoName.c_str());
        });
        IM_CHECK_NO_RET(nonFocusedVisible);
        if (!nonFocusedVisible) {
            closePaneTwo();
            return;
        }

        // The non-focused visible pane's rows come from its OWN live context (Slice-3 per-context
        // sync), not from the snapshot "+" copied off the primary at creation: that copy would fill
        // GridPane::ticketsSnapshot even if pane 2 never synced. So assert on the AppController
        // context — sync kicked, a non-empty published snapshot — and that the pane draws exactly it.
        // That snapshot may be the cache seed, so this pins the kick, not later streamed applies.
        const bool paneTwoGotRows = YieldUntil(ctx, [&] {
            const std::shared_ptr<const std::vector<CachedTicket>> live = app->GetPaneTicketsSnapshot(paneTwoId);
            const GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId);
            return app->IsPaneSyncLive(paneTwoId) && live != nullptr && !live->empty() && paneTwo != nullptr &&
                   paneTwo->ticketsSnapshot == live;
        });
        if (!paneTwoGotRows) {
            ctx->LogError("non-focused visible pane 2 never got ticket rows from its own context — "
                          "the Slice-3 per-context live-sync kick (EnsurePaneLiveSyncStarted) did not run "
                          "for it, or the pane is not drawing that context's snapshot");
            IM_CHECK_NO_RET(false);
        }

        closePaneTwo();
    };
}

// ---------------------------------------------------------------------------
// GridPanes / QueryChangedInOtherPane (#3149)
//
// Two panes on one view: a query applied in the primary changes the shared view, and pane 2 fetches with it once it
// takes the focus. The primary, which ran the query itself, is not synced again when the focus returns. The focus
// change also ages the Lua windows' cached content, which lists the focused pane's tickets (#3144).
// ---------------------------------------------------------------------------
static void RegisterQueryChangedInOtherPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "QueryChangedInOtherPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        // The queries applied here stay out of the recent ones: an empty search box lists those, and Esc closes the
        // list first, which would change what the later tests' keys do.
        struct RecentsScope {
            RecentsScope() { smatchet::recents::BeginSharedTestScope(); }
            ~RecentsScope() { smatchet::recents::EndSharedTestScope(); }
        } recentsScope;
        const std::string queryBefore = g_ui.cfg.JqlQuery;
        PaneTwo paneTwo;
        if (!OpenPaneTwoBesidePrimary(ctx, paneTwo)) {
            return;
        }
        const auto focusHeld = [&](const char* window, const std::string& paneId) {
            ctx->WindowFocus((std::string("//") + window).c_str());
            return YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == paneId; });
        };
        const auto applyInPrimary = [&](const std::string& query) {
            const bool focused = focusHeld(kPrimary, "main");
            IM_CHECK_NO_RET(focused);
            ctx->SetRef(kPrimary);
            ctx->ItemInputValue("##GridFilter", query.c_str()); // ends with Enter
            const bool applied = YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == query; });
            IM_CHECK_NO_RET(applied);
            g_ui.focusedPane().gridSearchBuf[0] = '\0';
            const bool idle = YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); });
            IM_CHECK_NO_RET(idle);
        };
        const bool paneTwoSynced =
            YieldUntil(ctx, [&] { return app->IsPaneSyncLive(paneTwo.Id) && !app->IsSyncPendingOrActive(); });
        IM_CHECK_NO_RET(paneTwoSynced);

        const std::string query = "summary ~ paneprobe";
        applyInPrimary(query);
        IM_CHECK_STR_EQ_NO_RET(app->GetPaneLastSyncedJql("main").c_str(), query.c_str());
        IM_CHECK_NO_RET(app->GetPaneLastSyncedJql(paneTwo.Id) != query);

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        // Within one frame, so nothing but the focus change itself can age them.
        const std::uint64_t luaGeneration = app->LuaTicketDataGenerationForTest();
        app->SetFocusedPane(paneTwo.Id);
        IM_CHECK_NO_RET(app->LuaTicketDataGenerationForTest() != luaGeneration);
        app->SetFocusedPane("main");
#endif
        const bool paneTwoFocused = focusHeld(paneTwo.Name.c_str(), paneTwo.Id);
        IM_CHECK_NO_RET(paneTwoFocused);
        const bool paneTwoRefetched = YieldUntil(ctx, [&] { return app->GetPaneLastSyncedJql(paneTwo.Id) == query; });
        IM_CHECK_NO_RET(paneTwoRefetched);

        applyInPrimary(queryBefore); // the later tests start from the view's own query
        ClosePaneTwo(ctx, paneTwo.Id);
    };
}

// ---------------------------------------------------------------------------
// GridPanes / TwoJiraSites* (#2444)
//
// With two Jira sites and no other tracker the "+" caret used to stay hidden: the picker
// counted credentialed tracker KINDS. Both tests add a second Jira site to the session config
// (the fixture serves the grid without Jira credentials, so test values are seeded for the first
// site) and restore it on every exit path through TwoJiraSitesGuard. The driver runs under an
// isolated profile (ui_test_isolate_home) with the scripted fixture backend, so the site switch's
// ConfigManager::Save and the sync on the fake second host stay inside the test.
// ---------------------------------------------------------------------------
namespace {

const char* const kPickerCaret = "\xe2\x96\xbe##PaneBackendPicker";
const char* const kSecondHost = "second-site.example.invalid";

std::string JiraSiteRowLabel(const std::string& host) { return "New Jira \xC2\xB7 " + host + " pane"; }

// The topmost open popup window (the caret popup, or a row's view submenu), else null.
ImGuiWindow* TopPopupWindow() {
    ImGuiContext& g = *GImGui;
    return g.OpenPopupStack.Size == 0 ? nullptr : g.OpenPopupStack.back().Window;
}

// Seeds a two-site Jira config into g_ui.cfg; the destructor puts back the original fields and,
// when the test switched site (`resyncApp` set), saves the restored config so ConfigManager::Load
// serves it again and re-syncs the focused pane on the original site.
struct TwoJiraSitesGuard {
    std::vector<JiraBackendInstance> sites = g_ui.cfg.JiraBackends;
    std::string active = g_ui.cfg.ActiveJiraDomain;
    std::string domain = g_ui.cfg.Domain;
    std::string email = g_ui.cfg.Email;
    std::string token = g_ui.cfg.ApiToken;
    AppController* resyncApp = nullptr;
    bool seeded = false;

    TwoJiraSitesGuard() {
        if (!ConfigManager::BackendCredentialsPresent(g_ui.cfg, "Jira")) {
            g_ui.cfg.JiraBackends.clear(); // re-hydrated below from the seeded live fields
            g_ui.cfg.ActiveJiraDomain.clear();
            g_ui.cfg.Domain = "first-site.example.invalid";
            g_ui.cfg.ApiToken = "ui-test-token";
        }
        smatchet::jira_backends::EnsureHydrated(g_ui.cfg);
        JiraBackendInstance second;
        second.Domain = kSecondHost; // token inherited from the first site
        seeded = smatchet::jira_backends::AddExtra(g_ui.cfg, second);
    }
    ~TwoJiraSitesGuard() {
        g_ui.cfg.JiraBackends = sites;
        g_ui.cfg.ActiveJiraDomain = active;
        g_ui.cfg.Domain = domain;
        g_ui.cfg.Email = email;
        g_ui.cfg.ApiToken = token;
        if (resyncApp != nullptr) {
            ConfigManager::Save(g_ui.cfg);
            resyncApp->SyncWithBackend();
        }
    }
    std::string FirstHost() const {
        return smatchet::jira_backends::NormalizeJiraHost(g_ui.cfg.JiraBackends[0].Domain);
    }
    TwoJiraSitesGuard(const TwoJiraSitesGuard&) = delete;
    TwoJiraSitesGuard& operator=(const TwoJiraSitesGuard&) = delete;
};

// Opens the caret popup of the primary pane and returns it, or null after a logged failure.
ImGuiWindow* OpenPickerPopup(ImGuiTestContext* ctx) {
    ctx->SetRef(kPrimary);
    if (TopPopupWindow() != nullptr) {
        ctx->LogError("a popup was already open before the picker probe");
        return nullptr;
    }
    if (!YieldUntil(ctx, [&] { return ctx->ItemExists(kPickerCaret); }, 30)) {
        ctx->LogError("two Jira sites configured but the \"+\" backend-picker caret is missing (#2444)");
        return nullptr;
    }
    ctx->ItemClick(kPickerCaret);
    ImGuiWindow* popup = nullptr;
    YieldUntil(
        ctx,
        [&] {
            popup = TopPopupWindow();
            return popup != nullptr;
        },
        30);
    if (popup == nullptr) {
        ctx->LogError("the backend-picker caret did not open its popup");
    }
    return popup;
}

// Clicks the picker's row for a Jira site and returns on the first frame the new pane exists. False, after a logged
// failure, when it does not open. With saved Jira views the row is a submenu: `viewName` is the view to pick there.
bool OpenPaneOnSite(ImGuiTestContext* ctx, const std::string& host, const std::string& viewName) {
    ImGuiWindow* popup = OpenPickerPopup(ctx);
    if (popup == nullptr) {
        return false;
    }
    const std::size_t before = g_ui.gridPanes.size();
    ctx->SetRef(popup->ID);
    ctx->ItemClick(JiraSiteRowLabel(host).c_str());
    ctx->Yield();
    ImGuiWindow* submenu = TopPopupWindow();
    if (g_ui.gridPanes.size() == before && submenu != nullptr && submenu != popup) {
        ctx->SetRef(submenu->ID);
        ctx->ItemClick(viewName.c_str());
    }
    return YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == before + 1; });
}

// Closes the second pane and lets the sync it started settle.
bool ClosePaneTwo(ImGuiTestContext* ctx, AppController* app) {
    if (g_ui.gridPanes.size() == 2) {
        g_ui.gridPanes[1].open = false;
    }
    return YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1 && !app->IsSyncPendingOrActive(); }, 600);
}

} // namespace

static void RegisterTwoJiraSitesShowPickerCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "TwoJiraSitesShowPickerCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        ctx->SetRef(kPrimary);
        const bool baselineCaret =
            smatchet::pane_targets::ShowNewPaneCaret(smatchet::pane_targets::BuildNewPaneTargets(g_ui.cfg));
        {
            TwoJiraSitesGuard guard;
            IM_CHECK_NO_RET(guard.seeded);
            ImGuiWindow* popup = OpenPickerPopup(ctx);
            IM_CHECK_NO_RET(popup != nullptr);
            if (popup == nullptr) {
                return;
            }
            // Rows are queried in the caret popup itself, never via $FOCUSED: a row under the mouse
            // can open its view submenu, which would then own focus.
            ctx->SetRef(popup->ID);
            IM_CHECK_NO_RET(ctx->ItemExists(JiraSiteRowLabel(guard.FirstHost()).c_str()));
            IM_CHECK_NO_RET(ctx->ItemExists(JiraSiteRowLabel(kSecondHost).c_str()));
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield();
        }
        ctx->SetRef(kPrimary);
        const bool backToBaseline = YieldUntil(ctx, [&] { return ctx->ItemExists(kPickerCaret) == baselineCaret; }, 30);
        IM_CHECK_NO_RET(backToBaseline);
        IM_CHECK_NO_RET(g_ui.gridPanes.size() == 1); // the caret probe never opened a pane
    };
}

// Clicking the other site's row switches the global active site and opens a pane that starts
// without the source pane's rows (those belong to the previous site).
static void RegisterTwoJiraSitesRowOpensPaneOnSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "TwoJiraSitesRowOpensPaneOnSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        const std::shared_ptr<const std::vector<CachedTicket>> sourceRows = g_ui.gridPanes.front().ticketsSnapshot;
        const std::string sourceViewName = g_ui.gridPanes.front().title;
        TwoJiraSitesGuard guard;
        IM_CHECK_NO_RET(guard.seeded);
        guard.resyncApp = app; // from the click on, the switch may have saved the config
        const bool paneAdded = OpenPaneOnSite(ctx, kSecondHost, sourceViewName);
        IM_CHECK_NO_RET(paneAdded);
        if (!paneAdded) {
            return;
        }
        // The new pane's rows on the first frame it exists, before its own sync can publish.
        const std::shared_ptr<const std::vector<CachedTicket>> rowsAtCreation = g_ui.gridPanes[1].ticketsSnapshot;
        const std::string paneTwoId = g_ui.gridPanes[1].id;
        IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.ActiveJiraDomain, kSecondHost));
        IM_CHECK_NO_RET(smatchet::jira_backends::HostsMatch(g_ui.cfg.Domain, kSecondHost));
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridPanes[1].backendKey.c_str(), "Jira");
        // Never the source pane's rows: they were fetched from the first site.
        IM_CHECK_NO_RET(sourceRows != nullptr); // the booted primary pane has rows, so the check below bites
        IM_CHECK_NO_RET(rowsAtCreation != sourceRows);

        // Teardown: close the new pane, let the switch's sync settle, then the guard restores.
        if (GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId)) {
            paneTwo->open = false;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; }));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
    };
}

// With the tracker unreachable, a pane opened on the other Jira site shows the rows saved for that site, and the app
// says it is offline: never an empty or loading-only grid (Quality Pillar 6).
static void RegisterTwoJiraSitesRowOpensPaneOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "TwoJiraSitesRowOpensPaneOffline");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        const std::string viewName = g_ui.gridPanes.front().title;
        TwoJiraSitesGuard guard;
        IM_CHECK_NO_RET(guard.seeded);
        guard.resyncApp = app;
        struct NetworkUpOnExit {
            ~NetworkUpOnExit() { smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up); }
        } networkUp; // after `guard`: the network is back before the guard syncs again
        const auto paneTwoHasRows = [] {
            return g_ui.gridPanes.size() == 2 && g_ui.gridPanes[1].ticketsSnapshot != nullptr &&
                   !g_ui.gridPanes[1].ticketsSnapshot->empty();
        };

        // Online: a visit to the second site saves its rows, then back to the first site.
        IM_CHECK(OpenPaneOnSite(ctx, kSecondHost, viewName));
        IM_CHECK(YieldUntil(ctx, [&] { return paneTwoHasRows() && !app->IsSyncPendingOrActive(); }, 600));
        IM_CHECK(ClosePaneTwo(ctx, app));
        IM_CHECK(OpenPaneOnSite(ctx, guard.FirstHost(), viewName));
        IM_CHECK(ClosePaneTwo(ctx, app));

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK(OpenPaneOnSite(ctx, kSecondHost, viewName));
        IM_CHECK(smatchet::jira_backends::HostsMatch(g_ui.cfg.ActiveJiraDomain, kSecondHost));
        IM_CHECK(YieldUntil(ctx, [&] { return app->IsTrackerOffline() && !app->IsSyncPendingOrActive(); }, 600));
        IM_CHECK(YieldUntil(ctx, paneTwoHasRows)); // the saved rows, kept after the failed sync
        ctx->Yield(10);
        IM_CHECK(paneTwoHasRows());

        IM_CHECK_NO_RET(ClosePaneTwo(ctx, app));
    };
}

// ---------------------------------------------------------------------------
// GridPanes / TabKeys (INPUT_UX_AUDIT.md #143-#146)
//
// Drives the default keys through the real dispatch path (SmatchetUI::dispatchKeybindings), so the
// binding rows, the typing and focus gates and the commands are exercised together.
// ---------------------------------------------------------------------------
static void RegisterTabKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "TabKeys");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }

        // Earlier tests in this group close panes in the same app session, so the reopen stack starts
        // with their entries; this test counts its own.
        g_ui.closedPaneStack.clear();

        // Ctrl+W on the only tab does nothing (a notice is shown instead).
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_W);
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.gridPanes.size() == 1);
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().HasLive(
            SmatchetLocalization::T("tabs.only_one.title", "Tab not closed"),
            SmatchetLocalization::T("tabs.only_one.body", "This is the only tab.")));

        // Ctrl+T opens a tab and focus follows it.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
        const bool tabAdded = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
        IM_CHECK_NO_RET(tabAdded);
        if (!tabAdded) {
            return;
        }
        const std::string secondId = g_ui.gridPanes[1].id;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));

        // Ctrl+1 goes to the first tab, Ctrl+9 to the last, Ctrl+3 (no third tab) does nothing.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_1);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main"; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_9);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_1);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main"; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_3);
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.focusedPaneId == "main");

        // Ctrl+Tab steps through the tabs in order and wraps; Ctrl+Shift+Tab goes back.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Tab);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Tab);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main"; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Tab);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));

        // Ctrl+W with a text field active does nothing: the grid search box takes the caret.
        // The same latch grid.search.focus arms. Dispatching the command here would block on its own
        // UI-thread hop, since this test body already runs on the UI thread.
        g_ui.focusedPane().gridSearchFocusFramesLeft = 3;
        const bool typing = YieldUntil(ctx, [&] { return ImGui::GetIO().WantTextInput; }, 40);
        IM_CHECK_NO_RET(typing);
        if (!typing) {
            return;
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_W);
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.gridPanes.size() == 2);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(
            YieldUntilHeld(ctx, [&] { return !ImGui::GetIO().WantTextInput && g_ui.focusedPaneId == secondId; }));

        // Ctrl+W closes the focused tab and remembers it.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_W);
        const bool tabClosed = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; });
        IM_CHECK_NO_RET(tabClosed);
        IM_CHECK_NO_RET(g_ui.closedPaneStack.size() == 1);
        IM_CHECK_NO_RET(g_ui.gridPanes.front().id == "main");

        // pane.reopen brings it back.
        IM_CHECK_NO_RET(DispatchFromWorker(ctx, app, "pane.reopen", nlohmann::json::object()).Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; }));
        IM_CHECK_NO_RET(g_ui.closedPaneStack.empty());

        // Teardown: back to one pane for the tests that follow.
        g_ui.gridPanes.back().open = false;
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; }));
        g_ui.closedPaneStack.clear();
    };
}

// ---------------------------------------------------------------------------
// GridPanes / PaneFocusById — the pane.focus contract as a caller sees it.
// ---------------------------------------------------------------------------
static void RegisterPaneFocusById(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "PaneFocusById");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        ctx->ItemClick("+##PaneAdd");
        const bool added = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
        IM_CHECK_NO_RET(added);
        if (!added) {
            return;
        }
        const std::string secondId = g_ui.gridPanes[1].id;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));

        const smatchet::cmd::CommandResult byId = DispatchFromWorker(ctx, app, "pane.focus", {{"id", "main"}});
        IM_CHECK_NO_RET(byId.Ok);
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main"; }));

        const smatchet::cmd::CommandResult unknown = DispatchFromWorker(ctx, app, "pane.focus", {{"id", "nope"}});
        IM_CHECK_NO_RET(!unknown.Ok);
        IM_CHECK_NO_RET(unknown.Error.Code == smatchet::cmd::ErrorCode::NotFound);

        const smatchet::cmd::CommandResult noArgs =
            DispatchFromWorker(ctx, app, "pane.focus", nlohmann::json::object());
        IM_CHECK_NO_RET(!noArgs.Ok);
        IM_CHECK_NO_RET(noArgs.Error.Code == smatchet::cmd::ErrorCode::ValidationError);
        IM_CHECK_NO_RET(g_ui.focusedPaneId == "main");

        g_ui.gridPanes.back().open = false; // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; }));
    };
}

// ---------------------------------------------------------------------------
// GridPanes / CtrlTabHeld — what Ctrl+Tab does to ImGui's window switcher. Checked while Ctrl is still
// down: releasing it clears the switcher's target either way.
// ---------------------------------------------------------------------------
static void RegisterCtrlTabHeld(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "CtrlTabHeld");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        ctx->ItemClick("+##PaneAdd");
        const bool added = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
        IM_CHECK_NO_RET(added);
        if (!added) {
            return;
        }
        const std::string secondId = g_ui.gridPanes[1].id;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == secondId; }));

        ctx->KeyDown(ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(5);
        IM_CHECK_NO_RET(GImGui->NavWindowingTarget == nullptr);
        ctx->KeyUp(ImGuiMod_Ctrl);
        // The chord reached the app: it stepped to the next tab (wrapping to the first).
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main"; }));

        g_ui.gridPanes.back().open = false; // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; }));
    };
}

// ---------------------------------------------------------------------------
// GridPanes / CloseAgain — Ctrl+W repeatedly: after each close the focused pane is the tab on screen and
// holds the keyboard, so the next Ctrl+W closes what the user sees.
// ---------------------------------------------------------------------------
static bool PaneTabShown(const std::string& paneId) {
    const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
    if (pane == nullptr) {
        return false;
    }
    const ImGuiWindow* window = ImGui::FindWindowByName(pane->cachedWindowName.c_str());
    return window != nullptr && window->Active && (!window->DockIsActive || window->DockTabIsVisible);
}

static std::string DescribePanes() {
    std::string out = "focused=" + g_ui.focusedPaneId + " keyboard=" + g_ui.lastPaneFocusReport;
    out += std::string(" nav=") + (GImGui->NavWindow != nullptr ? GImGui->NavWindow->Name : "-") + " panes:";
    for (const GridPane& pane : g_ui.gridPanes) {
        out += " " + pane.id + (PaneTabShown(pane.id) ? "(shown)" : "");
    }
    return out;
}

// Presses Ctrl+W and checks that one pane went, and that the pane now focused is on screen with the keyboard.
static bool CloseFocusedTabByKey(ImGuiTestContext* ctx) {
    const std::size_t before = g_ui.gridPanes.size();
    const std::string closing = g_ui.focusedPaneId;
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_W);
    const bool closed = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == before - 1; }, 30);
    ctx->Yield(10);
    ctx->LogInfo("after Ctrl+W on %s: %s", closing.c_str(), DescribePanes().c_str());
    IM_CHECK_NO_RET(closed);
    IM_CHECK_NO_RET(FindGridPaneById(g_ui.gridPanes, closing) == nullptr);
    IM_CHECK_NO_RET(g_ui.lastPaneFocusReport == g_ui.focusedPaneId);
    IM_CHECK_NO_RET(PaneTabShown(g_ui.focusedPaneId));
    return closed;
}

// Opens tabs until there are `count`, waiting for focus to follow each new one.
static bool OpenTabsByKey(ImGuiTestContext* ctx, std::size_t count) {
    while (g_ui.gridPanes.size() < count) {
        const std::size_t before = g_ui.gridPanes.size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_T);
        if (!YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == before + 1; })) {
            return false;
        }
        const std::string added = g_ui.gridPanes.back().id;
        if (!YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == added; })) {
            return false;
        }
        ctx->Yield(10);
    }
    return true;
}

// The Log was used before the tab: ImGui's own restore would hand the keyboard back to it.
static void RegisterCloseAfterLog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "CloseAfterLog");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        IM_CHECK_NO_RET(OpenTabsByKey(ctx, 3));
        const bool logWasOpen = g_ui.showLogWindow;
        g_ui.showLogWindow = true;
        g_ui.requestLogFocus = true;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.lastPaneFocusReport.empty(); }));
        const ImGuiWindow* last = ImGui::FindWindowByName(g_ui.gridPanes.back().cachedWindowName.c_str());
        IM_CHECK_NO_RET(last != nullptr);
        if (last != nullptr) {
            ctx->WindowFocus(last->ID);
            IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.lastPaneFocusReport == g_ui.gridPanes.back().id; }));
            CloseFocusedTabByKey(ctx);
            CloseFocusedTabByKey(ctx);
        }
        g_ui.showLogWindow = logWasOpen;
        while (g_ui.gridPanes.size() > 1) { // teardown
            g_ui.gridPanes.back().open = false;
            ctx->Yield(3);
        }
        g_ui.closedPaneStack.clear();
    };
}

// GridPanes / CloseKeepsLog — while the Log has the keyboard, Ctrl+W does nothing, and a tab closed some other way
// (pane.close from a script or the CLI) takes nothing away from the Log.
static void RegisterCloseKeepsLog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "CloseKeepsLog");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        IM_CHECK_NO_RET(OpenTabsByKey(ctx, 3));
        const bool logWasOpen = g_ui.showLogWindow;
        g_ui.showLogWindow = true;
        g_ui.requestLogFocus = true;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.lastPaneFocusReport.empty(); }));
        const ImGuiWindow* log = GImGui->NavWindow;

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_W);
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.gridPanes.size() == 3);

        // A background tab, then the focused one.
        const std::string background = g_ui.gridPanes[1].id;
        for (const std::string& closing : {background, std::string()}) {
            GridPane* pane = FindGridPaneById(g_ui.gridPanes, closing.empty() ? g_ui.focusedPaneId : closing);
            IM_CHECK_NO_RET(pane != nullptr);
            if (pane == nullptr) {
                break;
            }
            const std::size_t before = g_ui.gridPanes.size();
            pane->open = false;
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == before - 1; }));
            ctx->Yield(10);
            ctx->LogInfo("after closing: %s", DescribePanes().c_str());
            IM_CHECK_NO_RET(GImGui->NavWindow == log);
            IM_CHECK_NO_RET(g_ui.lastPaneFocusReport.empty());
        }
        g_ui.showLogWindow = logWasOpen;
        while (g_ui.gridPanes.size() > 1) { // teardown, also after a failed close above
            g_ui.gridPanes.back().open = false;
            ctx->Yield(3);
        }
        g_ui.closedPaneStack.clear();
    };
}

static void RegisterCloseAgain(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "CloseAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }

        // The last tab, then the one that takes its place.
        IM_CHECK_NO_RET(OpenTabsByKey(ctx, 4));
        CloseFocusedTabByKey(ctx);
        CloseFocusedTabByKey(ctx);

        // A tab in the middle.
        IM_CHECK_NO_RET(OpenTabsByKey(ctx, 4));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_2);
        const std::string second = g_ui.gridPanes[1].id;
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == second; }));
        ctx->Yield(10);
        CloseFocusedTabByKey(ctx);
        CloseFocusedTabByKey(ctx);

        while (g_ui.gridPanes.size() > 1) { // teardown
            g_ui.gridPanes.back().open = false;
            ctx->Yield(3);
        }
        g_ui.closedPaneStack.clear();
    };
}

// ---------------------------------------------------------------------------
// GridPanes / AddReplacesLatch — a click on "+" does not inherit the label of a pane.reopen armed in the same frame.
// ---------------------------------------------------------------------------
static void RegisterAddReplacesLatch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "AddReplacesLatch");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        ctx->SetRef(kPrimary);
        // What a reopen leaves behind until the host applies it. No sourceId, so the host does not consume it.
        g_ui.paneAddRequest.targetTitle = "Reopened label";
        ctx->ItemClick("+##PaneAdd");
        const bool added = YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 2; });
        IM_CHECK_NO_RET(added);
        if (!added) {
            g_ui.paneAddRequest = PaneAddRequest(); // a label left armed would reach the next test's pane
            return;
        }
        IM_CHECK_NO_RET(g_ui.gridPanes[1].title != "Reopened label");
        IM_CHECK_NO_RET(!g_ui.gridPanes[1].titleOverridden);

        g_ui.gridPanes.back().open = false; // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.size() == 1; }));
    };
}

namespace {

// The height of the tooltip on screen; 0 when there is none.
float OpenTooltipHeight() {
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strncmp(window->Name, "##Tooltip_", 10) == 0) {
            return window->Size.y;
        }
    }
    return 0.0f;
}

} // namespace

// ---------------------------------------------------------------------------
// GridPanes / AddTooltipNamesItsKeys — the hover text of "+" has a line with the keys of `pane.new`, read live: without
// a binding the line is gone.
// ---------------------------------------------------------------------------
static void RegisterAddTooltipNamesItsKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "AddTooltipNamesItsKeys");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        std::vector<Keybinding>& bindings = g_ui.cfg.Keybindings.Bindings;
        const std::vector<Keybinding> before = bindings;
        ctx->SetRef(kPrimary);
        ctx->MouseMove("+##PaneAdd");
        ctx->Yield(3);
        const float withKeys = OpenTooltipHeight();
        bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                      [](const Keybinding& row) { return row.CommandId == "pane.new"; }),
                       bindings.end());
        ctx->Yield(3);
        const float withoutKeys = OpenTooltipHeight();
        bindings = before;
        IM_CHECK_NO_RET(withoutKeys > 0.0f);
        IM_CHECK_NO_RET(withKeys > withoutKeys);
    };
}

namespace {

// How many log lines hold `text`. The log keeps its last lines only, so a case that counts clears it first: an old
// match dropping out would hide a new one.
int LogLines(const std::string& text) {
    int count = 0;
    for (const LogEntry& entry : Logger::Instance().GetEntriesSnapshot()) {
        count += entry.message.find(text) != std::string::npos ? 1 : 0;
    }
    return count;
}

// The cue's Retry button in `window`; ID 0 when it is not drawn.
ImGuiTestItemInfo CatalogRetry(ImGuiTestContext* ctx, const std::string& window) {
    return ctx->ItemInfo(("//" + window + "/catalogCue/Retry").c_str(), ImGuiTestOpFlags_NoError);
}

bool TooltipShown() {
    for (const ImGuiWindow* window : GImGui->Windows) {
        if ((window->Flags & ImGuiWindowFlags_Tooltip) != 0 && window->Active && !window->Hidden) {
            return true;
        }
    }
    return false;
}

// The window is docked behind another tab: it exists, but its contents are not drawn.
bool TabHidden(const std::string& name) {
    const ImGuiWindow* window = ImGui::FindWindowByName(name.c_str());
    return window != nullptr && window->Hidden;
}

} // namespace

// GridPanes / HiddenPaneRetiresAndComesBackFresh: a pane hidden behind another tab for the grace window loses its live
// context (its catalog and sync worker with it), and showing it again builds a new context that syncs from scratch.
static void RegisterHiddenPaneRetires(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "HiddenPaneRetiresAndComesBackFresh");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        Logger::Instance().Clear(); // LogLines counts from here
        g_ui.paneAddRequest.sourceId = g_ui.focusedPaneId;
        const bool added =
            YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2 && g_ui.gridPanes[1].ticketsSnapshot; });
        IM_CHECK_NO_RET(added);
        if (!added) {
            if (g_ui.gridPanes.size() == 2) {
                g_ui.gridPanes[1].open = false; // the next case starts from one pane
            }
            YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; });
            return;
        }
        const std::string id = g_ui.gridPanes[1].id;
        // Only a live context holds the pane's catalog request.
        const auto contextLive = [&] { return app->GetPaneCatalogFetchStatus(id).CanRetry; };
        const auto synced = [&] {
            return g_ui.gridPanes.size() == 2 && g_ui.gridPanes[1].ticketsSnapshot &&
                   !g_ui.gridPanes[1].ticketsSnapshot->empty() && !app->IsSyncPendingOrActive() && contextLive();
        };
        IM_CHECK_NO_RET(YieldUntil(ctx, synced, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes[1].selectTabFrames == 0; })); // done claiming focus
        const std::string retired = "retiring hidden GridLiveContext for pane '" + id + "'";
        const std::string spunUp = "spun up GridLiveContext for pane '" + id + "'";
        const int retiredBefore = LogLines(retired);
        const int spunUpBefore = LogLines(spunUp);

        // Hidden, but inside the 30 s window: nothing is retired.
        const std::string window = g_ui.gridPanes[1].cachedWindowName;
        ctx->DockInto(("//" + window).c_str(), "//Smatchet - Active Project"); // one tab bar, wherever it opened
        ctx->WindowFocus("//Smatchet - Active Project");
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == "main" && TabHidden(window); }, 20));
        IM_CHECK_NO_RET(LogLines(retired) == retiredBefore && contextLive());

        const std::shared_ptr<const std::vector<CachedTicket>> oldRows = g_ui.gridPanes[1].ticketsSnapshot;
        {
            two_tracker::ScopedHiddenPaneGrace grace(1);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return LogLines(retired) == retiredBefore + 1; }));
            IM_CHECK_NO_RET(!contextLive());
        }

        ctx->WindowFocus(("//" + window).c_str());
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return synced() && g_ui.gridPanes[1].ticketsSnapshot != oldRows; }, 600));
        IM_CHECK_NO_RET(LogLines(spunUp) == spunUpBefore + 1);

        g_ui.gridPanes[1].open = false;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1 && g_ui.focusedPaneId == "main"; }));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600));
    };
}

// Gives the Jira fixture a catalog of one field no view shows, and reloads it: its tracker is then healthy, and no pane
// finds its columns in it. The fixture keeps that catalog, so the case using this is registered last.
static bool LoadJiraCatalogNoViewUses(ImGuiTestContext* ctx, AppController* app) {
    const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
    auto* jira = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
    const auto idle = [app] {
        return !g_ui.fieldCatalogLoading && !g_ui.triggerCatalogRefetch &&
               !app->GetPaneCatalogFetchStatus("main").InFlight;
    };
    if (jira == nullptr || !YieldUntil(ctx, idle)) {
        return false; // a worker may be reading the scripted answer
    }
    TrackerFieldCatalogResult catalog;
    TrackerField field;
    field.Id = field.Name = "customfield_uitest";
    catalog.Fields.push_back(field);
    jira->SetFieldCatalogResult(catalog);
    g_ui.triggerCatalogRefetch = true;
    return YieldUntil(ctx, [app] { return app->IsPaneFieldCatalogPopulated("main"); }, 600);
}

// GridPanes / CatalogCueSaysWhyAndRetryRecovers: a pane whose field catalog could not be loaded says so above its
// table, explains itself on hover, and Retry fetches the catalog again. The cue follows the state of the fetch, writes
// one log line per change, and offers Retry only when a fetch could run. The pane is on GitHub beside a focused,
// healthy Jira pane: an error of the focused tracker makes every pane read-only and says so itself, instead of the cue.
static void RegisterCatalogCue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "CatalogCueSaysWhyAndRetryRecovers");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        Logger::Instance().Clear(); // LogLines counts from here
        IM_CHECK(LoadJiraCatalogNoViewUses(ctx, app));
        const auto cueOf = [](const std::string& id) {
            const GridPane* pane = FindGridPaneById(g_ui.gridPanes, id);
            return pane != nullptr ? pane->catalogCue : GridCatalogCue::None;
        };
        // Unresolved: the pane has its catalog, which knows none of the view's fields. A Retry would change nothing.
        app->RetryPaneFieldCatalog("main"); // the boot's own fetch failed, and that is on record until the next one
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return cueOf("main") == GridCatalogCue::Unresolved; }));
        IM_CHECK_NO_RET(CatalogRetry(ctx, kPrimary).ID == 0);

        two_tracker::GitHubPane gitHub; // its client refuses the field catalog until the test scripts one
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            // Tracker fields only: comments and history are the app's own and in every catalog.
            const nlohmann::json fields = {{"fields", {"status", "assignee"}}};
            IM_CHECK_NO_RET(DispatchFromWorker(ctx, app, "view.update", fields).Ok);
            const std::string window = gitHub.WindowName();
            const std::string ref = "//" + window;
            const std::string logPrefix = "Grid pane='" + gitHub.Id() + "' ";
            const auto cueIs = [&](GridCatalogCue want) {
                return YieldUntil(ctx, [&] { return cueOf(gitHub.Id()) == want; });
            };
            const auto retryShown = [&] { return CatalogRetry(ctx, window).ID != 0; };
            const auto drawnUnfocused = [&] { return g_ui.focusedPaneId == "main" && WindowIsLive(window.c_str()); };
            ctx->UndockWindow(ref.c_str());
            ctx->WindowResize(ref.c_str(), ImVec2(700.0f, 320.0f));
            ctx->WindowFocus("//Smatchet - Active Project");
            IM_CHECK_NO_RET(YieldUntilHeld(ctx, drawnUnfocused));
            ImGui::BringWindowToDisplayFront(ImGui::FindWindowByName(window.c_str())); // in view, without the focus

            // Unavailable: Retry sits after the text, above the table; hovering the text says why.
            IM_CHECK_NO_RET(cueIs(GridCatalogCue::Unavailable));
            ctx->Yield(2);
            const ImGuiTestItemInfo wide = CatalogRetry(ctx, window);
            IM_CHECK_NO_RET(wide.ID != 0);
            const ImGuiTable* table = ImGui::TableFindByID(ctx->GetID((ref + "/TicketGrid").c_str()));
            IM_CHECK_NO_RET(table != nullptr && wide.RectFull.Max.y <= table->OuterRect.Min.y);
            ctx->MouseMoveToPos(ImVec2(wide.RectFull.Min.x - 60.0f, wide.RectFull.GetCenter().y));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return TooltipShown(); }, 60));

            // Narrow: Retry moves to its own line instead of being clipped. 420 is the smallest width the app lets a
            // grid pane keep, and whether the text and Retry fit beside each other there depends on the platform's
            // font, so this window's text is enlarged until they cannot.
            ImGuiWindow* paneWindow = ImGui::FindWindowByName(window.c_str());
            IM_CHECK(paneWindow != nullptr);
            const float savedFontScale = paneWindow->FontWindowScale;
            paneWindow->FontWindowScale = 1.5f;
            ImGui::SetWindowSize(window.c_str(), ImVec2(420.0f, 320.0f));
            ctx->Yield(3);
            const ImGuiTestItemInfo narrow = CatalogRetry(ctx, window);
            const ImGuiWindow* win = ImGui::FindWindowByName(window.c_str());
            IM_CHECK_NO_RET(win != nullptr && narrow.ID != 0 && win->InnerRect.Contains(narrow.RectFull));
            IM_CHECK_NO_RET(win != nullptr && narrow.RectFull.Min.x < win->InnerRect.Min.x + 40.0f);
            paneWindow->FontWindowScale = savedFontScale;
            ImGui::SetWindowSize(window.c_str(), ImVec2(700.0f, 320.0f));

            // AwaitingBackend: the catalog wanted is another site's, whose backend is not installed yet.
            const int lines = LogLines(logPrefix);
            const GridPane* pane = FindGridPaneById(g_ui.gridPanes, gitHub.Id());
            TrackerConfig site = g_ui.cfg;
            site.TrackerType = pane != nullptr ? pane->backendKey : std::string();
            TrackerConfig otherSite = site;
            otherSite.GitHubRepo = "ui-test-other-repo";
            app->KickPaneCatalogFetchForTest(gitHub.Id(), otherSite, std::string());
            IM_CHECK_NO_RET(cueIs(GridCatalogCue::AwaitingBackend));
            ctx->Yield(10);
            IM_CHECK_NO_RET(!retryShown());
            IM_CHECK_NO_RET(LogLines(logPrefix) == lines + 1);
            app->KickPaneCatalogFetchForTest(gitHub.Id(), site, std::string());
            IM_CHECK_NO_RET(cueIs(GridCatalogCue::Unavailable));

            // Retry fetches again, and the client answers now. The log line is Retry's own: the click also focuses the
            // pane, which fetches the catalog too.
            const auto fetchDone = [&] { return !app->GetPaneCatalogFetchStatus(gitHub.Id()).InFlight; };
            IM_CHECK_NO_RET(YieldUntilHeld(ctx, fetchDone));
            gitHub.Client()->SetFieldCatalogResult(two_tracker::GitHubPane::StatusAndSummary());
            const std::string retried = "RetryPaneFieldCatalog pane='" + gitHub.Id() + "': fetching";
            const int retriesBefore = LogLines(retried);
            const int recoveredBefore = LogLines(logPrefix + "field catalog resolves");
            ctx->ItemClick((ref + "/catalogCue/Retry").c_str());
            IM_CHECK_NO_RET(cueIs(GridCatalogCue::None));
            ctx->Yield(2);
            IM_CHECK_NO_RET(!retryShown());
            IM_CHECK_NO_RET(LogLines(retried) == retriesBefore + 1);
            IM_CHECK_NO_RET(LogLines(logPrefix + "field catalog resolves") == recoveredBefore + 1);
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

// GridPanes / SortReachesTheOtherPaneOnTheSameView (#3246): a header sort in one pane is applied by the other pane that
// shows the same view, so that pane's next header click does not write its older rules over it.
static void RegisterSortReachesOtherPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "SortReachesTheOtherPaneOnTheSameView");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        ctx->ItemClick("+##PaneAdd");
        IM_CHECK(
            YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2 && !g_ui.gridPanes[1].cachedWindowName.empty(); }));
        const std::string twoId = g_ui.gridPanes[1].id;
        const std::string twoName = g_ui.gridPanes[1].cachedWindowName;
        ctx->DockInto(("//" + twoName).c_str(), (std::string("//") + kPrimary).c_str(), ImGuiDir_Right);
        const bool both = YieldUntil(ctx, [&] { return WindowIsLive(kPrimary) && WindowIsLive(twoName.c_str()); });
        IM_CHECK_NO_RET(both);
        const auto fingerprint = [](const std::string& id) {
            const GridPane* pane = FindGridPaneById(g_ui.gridPanes, id);
            return pane != nullptr ? pane->cachedSortFingerprint : std::string();
        };
        if (both) {
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return fingerprint("main") == fingerprint(twoId); }));
            const std::string before = fingerprint(twoId);
            const std::string table = std::string("//") + kPrimary + "/TicketGrid";
            ctx->TableClickHeader(table.c_str(), "ID");
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return fingerprint("main") != before; }));
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return fingerprint(twoId) == fingerprint("main"); }, 60));
        }
        if (GridPane* two = FindGridPaneById(g_ui.gridPanes, twoId)) {
            two->open = false;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; }));
    };
}

// GridPanes / PaneSaveWaitingAtExitIsWritten (#3244): a change younger than the save delay reaches the file.
static void RegisterPaneSaveAtExit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "PaneSaveWaitingAtExitIsWritten");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootSyncPrimaryLive(ctx) == nullptr) {
            return;
        }
        GridPane& pane = g_ui.gridPanes.front();
        const std::string title = pane.title;
        const bool overridden = pane.titleOverridden;
        pane.titleOverridden = true;
        pane.title = "Closed right after the rename";
        g_ui.gridPanesDirty = false;
        SmatchetGridPaneWindows::MarkPanesDirty(g_ui);
        // What ~SmatchetUI does; no frame ran since the change.
        SmatchetGridPaneWindows::FlushPanesSave(g_ui, /*viewsFromUnreadableFile=*/false);
        IM_CHECK_NO_RET(!g_ui.gridPanesDirty);
        // The save worker writes it (at exit it is stopped, and the write is made at once).
        IM_CHECK_NO_RET(YieldUntil(ctx, [] {
            const PersistentPanesFile disk = ConfigManager::LoadPanesFromDisk();
            return !disk.Panes.empty() && disk.Panes.front().Title == "Closed right after the rename";
        }));
        pane.title = title;
        pane.titleOverridden = overridden;
        SmatchetGridPaneWindows::MarkPanesDirty(g_ui);
        SmatchetGridPaneWindows::FlushPanesSave(g_ui, /*viewsFromUnreadableFile=*/false);
    };
}

// GridPanes / MovingAColumnKeepsTheNewIssueRow (#3248): only another view or another query closes the row.
static void RegisterColumnChangeKeepsDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "MovingAColumnKeepsTheNewIssueRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        ctx->Yield(3);
        std::vector<std::string> keys = g_ui.gridPanes.front().lastDrawnColumnKeys;
        IM_CHECK(keys.size() > 2);
        const nlohmann::json original = {{"columns", keys}};
        std::swap(keys[1], keys[2]);
        const nlohmann::json moved = {{"columns", keys}};
        g_ui.newIssueDraft = IssueDraft{};
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(DispatchFromWorker(ctx, app, "view.update", moved).Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.gridPanes.front().lastDrawnColumnKeys == keys; }));
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        g_ui.newIssueDraftActive = false;
        g_ui.newIssueDraft = IssueDraft{};
        IM_CHECK_NO_RET(DispatchFromWorker(ctx, app, "view.update", original).Ok);
        ctx->Yield(3);
    };
}

// ---------------------------------------------------------------------------
// GridPanes / UnsavedQuery* — whose rows a grid shows once an applied, unsaved query ends.
// ---------------------------------------------------------------------------
namespace {

// What a pane's latest sync was asked for, and how many of its syncs have run.
struct PaneSyncMark {
    std::string query;
    std::uint64_t request = 0;
};

PaneSyncMark MarkOf(AppController* app, const std::string& paneId) {
    PaneSyncMark mark;
    mark.query = app->GetPaneLastSyncedJql(paneId);
    mark.request = app->GetPaneLastSyncSessionStats(paneId).RequestId;
    return mark;
}

// A sync newer than `before` finished on the pane, and it asked for `query`.
bool WaitForPaneQuery(ImGuiTestContext* ctx, AppController* app, const std::string& paneId, const PaneSyncMark& before,
                      const std::string& query) {
    const bool synced = YieldUntil(
        ctx,
        [&] {
            const PaneSyncMark now = MarkOf(app, paneId);
            return now.request > before.request && now.query == query && !app->IsSyncPendingOrActive();
        },
        600);
    if (!synced) {
        const PaneSyncMark now = MarkOf(app, paneId);
        ctx->LogError("pane '%s' asked for '%s' (request %llu, was %llu), wanted '%s'", paneId.c_str(),
                      now.query.c_str(), static_cast<unsigned long long>(now.request),
                      static_cast<unsigned long long>(before.request), query.c_str());
    }
    return synced;
}

// Types a query in a pane's search box and presses Enter; true once it is the view's unsaved query.
bool ApplyUnsavedQuery(ImGuiTestContext* ctx, const std::string& query, const std::string& window = kPrimary) {
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->SetRef(("//" + window).c_str());
    ctx->ItemInput("##GridFilter");
    ctx->KeyCharsReplaceEnter(query.c_str());
    return YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == query; });
}

// The same, and waits for the rows; returns the pane's mark once they are there.
PaneSyncMark RunUnsavedQuery(ImGuiTestContext* ctx, AppController* app, const std::string& query) {
    const PaneSyncMark before = MarkOf(app, "main");
    IM_CHECK_RETV(ApplyUnsavedQuery(ctx, query), before);
    IM_CHECK_RETV(WaitForPaneQuery(ctx, app, "main", before, query), before);
    return MarkOf(app, "main");
}

// A new view with `query`, active in the focused pane. The caller deletes it.
std::string CreateView(ImGuiTestContext* ctx, AppController* app, const char* name, const char* query) {
    const smatchet::cmd::CommandResult r =
        DispatchFromWorker(ctx, app, "view.create", {{"name", name}, {"jql", query}, {"triggerSync", true}});
    IM_CHECK_RETV(r.Ok && r.Data, std::string());
    ctx->Yield(3);
    return r.Data->value("id", std::string());
}

// Puts the start state back: one pane, the first view, none of the test's own views.
struct OwnViewsGuard {
    ImGuiTestContext* ctx;
    AppController* app;
    std::string startView;
    std::vector<std::string> created;
    ~OwnViewsGuard() {
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        ClosePaneTwo(ctx, app);
        DispatchFromWorker(ctx, app, "view.activate", {{"id", startView}});
        for (const std::string& id : created) {
            DispatchFromWorker(ctx, app, "view.delete", {{"id", id}});
        }
        YieldUntil(ctx, [this] { return !app->IsSyncPendingOrActive(); }, 600);
    }
};

// Opens a second pane beside the main one (or as its tab), on `view` of its own when a name is given. Empty id on a
// failure.
std::string OpenPaneBeside(ImGuiTestContext* ctx, AppController* app, OwnViewsGuard& guard, const char* viewName,
                           bool asTab = false) {
    ctx->SetRef(kPrimary);
    ctx->ItemClick("+##PaneAdd");
    IM_CHECK_RETV(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2; }), std::string());
    const std::string id = g_ui.gridPanes[1].id;
    IM_CHECK_RETV(
        YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == id && g_ui.gridPanes[1].selectTabFrames == 0; }),
        std::string());
    if (viewName != nullptr) {
        guard.created.push_back(CreateView(ctx, app, viewName, "summary ~ zqxright"));
        IM_CHECK_RETV(YieldUntil(ctx, [&] { return g_ui.gridPanes[1].viewId == guard.created.back(); }), std::string());
    }
    if (!asTab) {
        ctx->DockInto(("//" + g_ui.gridPanes[1].cachedWindowName).c_str(), (std::string("//") + kPrimary).c_str(),
                      ImGuiDir_Right);
    }
    return id;
}

bool FocusPane(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    return DispatchFromWorker(ctx, app, "pane.focus", {{"id", id}}).Ok &&
           YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == id; });
}

} // namespace

// Going to another pane drops the unsaved query of the one left. That pane stays on screen, so it goes back to its
// view's saved query instead of showing the dropped one's rows under the saved view's name.
static void RegisterUnsavedQueryPaneSwitch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_LeftPaneGoesBackToItsSavedQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        const std::string left = CreateView(ctx, app, "zz pane left", saved.c_str());
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz pane right");
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK_STR_EQ(g_ui.cfg.JqlQuery.c_str(), saved.c_str());

        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxdropped");
        // A new-issue row opened over the unsaved query waits in its pane, also when that query is gone.
        const BucketE::UiTestWriteScope writable;
        g_ui.newIssueDraftActive = true;
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK(FocusPane(ctx, app, second));
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
        IM_CHECK_NO_RET(WindowIsLive(kPrimary));
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, saved));

        // Back on it: the rows are the saved query's already, so nothing is asked again.
        const PaneSyncMark settled = MarkOf(app, "main");
        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), saved.c_str());
        ctx->Yield(10);
        IM_CHECK_NO_RET(MarkOf(app, "main").request == settled.request);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        CancelUnfinishedNewIssueForGridChange(g_ui);
    };
}

// The same with the two panes as tabs: the one left is hidden at once, and a key brings it back already focused.
static void RegisterUnsavedQueryHiddenPaneKeepsRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_HiddenPaneKeepsItsNewIssueRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        guard.created.push_back(CreateView(ctx, app, "zz tab left", "summary ~ zqxsaved"));
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz tab right", /*asTab=*/true);
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK(ApplyUnsavedQuery(ctx, "summary ~ zqxdropped"));
        const BucketE::UiTestWriteScope writable;
        g_ui.newIssueDraftActive = true;
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        ctx->WindowFocus(("//" + g_ui.gridPanes[1].cachedWindowName).c_str());
        IM_CHECK(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == second; }));
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
        const ImGuiWindow* left = ImGui::FindWindowByName(kPrimary);
        IM_CHECK_NO_RET(left != nullptr && !left->DockTabIsVisible);
        IM_CHECK(FocusPane(ctx, app, "main"));
        ctx->Yield(10);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        CancelUnfinishedNewIssueForGridChange(g_ui);
    };
}

// Enter in a pane's search box in the very frame the pane gets the keyboard, before it is the focused one: the query
// runs in that pane, and the pane being left goes back to its saved one.
static void RegisterUnsavedQueryEarlySearch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_EarlySearchRunsInItsOwnPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        guard.created.push_back(CreateView(ctx, app, "zz pane left", saved.c_str()));
        IM_CHECK(!guard.created.back().empty());
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz pane right");
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxdropped");
        const PaneSyncMark other = MarkOf(app, second);

        g_ui.paneDeferredSearchText = "summary ~ zqxearly"; // what Enter in the second pane's box leaves
        g_ui.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridSearchCommit;
        g_ui.paneDeferredActionPaneId = second;
        ImGui::FocusWindow(ImGui::FindWindowByName(g_ui.gridPanes[1].cachedWindowName.c_str()));
        ctx->Yield();
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), "main"); // else the search was not early
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, saved));
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, second, other, "summary ~ zqxearly"));
        IM_CHECK_NO_RET(YieldUntilHeld(ctx, [&] { return g_ui.focusedPaneId == second; }));
        IM_CHECK_NO_RET(g_ui.viewsDirty && g_ui.cfg.JqlQuery == "summary ~ zqxearly");
        IM_CHECK_EQ_NO_RET(MarkOf(app, "main").request, typed.request + 1); // asked for its saved query only
    };
}

// Two panes on one view: a query that ends in one of them reaches the other as it takes the focus.
static void RegisterUnsavedQuerySameView(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_OtherPaneOfTheViewCatchesUp");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        guard.created.push_back(CreateView(ctx, app, "zz pane shared", "summary ~ zqxsaved"));
        IM_CHECK(!guard.created.back().empty());
        const std::string second = OpenPaneBeside(ctx, app, guard, nullptr);
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        const PaneSyncMark other = MarkOf(app, second);
        IM_CHECK(FocusPane(ctx, app, second));
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, second, other, "summary ~ zqxtyped"));
        IM_CHECK(DispatchFromWorker(ctx, app, "view.update", {{"jql", "summary ~ zqxnamed"}}).Ok);
        // The pane beside it follows at once, and asks for the new query only, not for the saved one in between.
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), second.c_str());
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, "summary ~ zqxnamed"));
        IM_CHECK_EQ_NO_RET(MarkOf(app, "main").request, typed.request + 1);
        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxnamed");
    };
}

// The app keeps a closed pane's data for a while, and a pane opened meanwhile takes its id and that data over. Drops it
// now, so the next "+" opens a truly new pane.
static bool ForgetPaneTwo(ImGuiTestContext* ctx, AppController* app) {
    const two_tracker::ScopedHiddenPaneGrace grace(1);
    return YieldUntil(ctx, [app] { return app->GetPaneLastSyncedJql("pane-2").empty(); }, 600);
}

// A pane opened with "+" shows the same view: one sync loads it, and with an unsaved query up it ends on that query.
static void RegisterUnsavedQueryNewPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_NewPaneShowsIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        guard.created.push_back(CreateView(ctx, app, "zz pane opened", "summary ~ zqxsaved"));
        IM_CHECK(!guard.created.back().empty());
        IM_CHECK(ForgetPaneTwo(ctx, app));
        const std::string clean = OpenPaneBeside(ctx, app, guard, nullptr);
        IM_CHECK(!clean.empty());
        IM_CHECK(WaitForPaneQuery(ctx, app, clean, PaneSyncMark(), "summary ~ zqxsaved"));
        ctx->Yield(30);
        IM_CHECK_EQ_NO_RET(MarkOf(app, clean).request, static_cast<std::uint64_t>(1));
        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK(DispatchFromWorker(ctx, app, "pane.close", {{"id", clean}}).Ok);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; }));
        IM_CHECK(ForgetPaneTwo(ctx, app));

        RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        const std::string second = OpenPaneBeside(ctx, app, guard, nullptr);
        IM_CHECK(!second.empty());
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, second, PaneSyncMark(), "summary ~ zqxtyped"));
        ctx->Yield(30);
        IM_CHECK_STR_EQ_NO_RET(MarkOf(app, second).query.c_str(), "summary ~ zqxtyped");
        IM_CHECK_EQ_NO_RET(MarkOf(app, second).request,
                           static_cast<std::uint64_t>(2)); // the saved query, then this one
        // What the timed retry of a refused query leaves behind: the saved query asked for. The refused one is not sent
        // again by itself.
        app->RecordPaneSyncKick(second, "summary ~ zqxsaved");
        ctx->Yield(30);
        IM_CHECK_EQ_NO_RET(MarkOf(app, second).request, static_cast<std::uint64_t>(2));
        IM_CHECK_NO_RET(g_ui.viewsDirty);
    };
}

// With the tracker unreachable the pane left keeps its rows (Quality Pillar 6). After a failed query, the next one the
// user runs is the pane's: no timed retry puts the saved query's rows over it.
static void RegisterUnsavedQueryOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_OfflineKeepsRowsAndTheNextQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        guard.created.push_back(CreateView(ctx, app, "zz pane left", "summary ~ zqxsaved"));
        IM_CHECK(!guard.created.back().empty());
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz pane right");
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        const auto mainRows = [&] {
            const std::shared_ptr<const std::vector<CachedTicket>> rows = app->GetPaneTicketsSnapshot("main");
            return rows ? rows->size() : 0;
        };
        const std::size_t rows = mainRows();
        IM_CHECK_GT(rows, static_cast<std::size_t>(0));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK(FocusPane(ctx, app, second));
        IM_CHECK(YieldUntil(
            ctx, [&] { return MarkOf(app, "main").request > typed.request && !app->IsPaneSyncLive("main"); }, 600));
        IM_CHECK_EQ_NO_RET(mainRows(), rows);

        IM_CHECK(FocusPane(ctx, app, "main"));
        IM_CHECK(ApplyUnsavedQuery(ctx, "summary ~ zqxfailed"));
        IM_CHECK(YieldUntil(ctx, [&] { return !app->IsPaneSyncLive("main") && !app->IsSyncPendingOrActive(); }, 600));
        IM_CHECK_EQ_NO_RET(mainRows(), rows);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        RunUnsavedQuery(ctx, app, "summary ~ zqxcorrected");
        IM_CHECK_NO_RET(app->IsPaneSyncLive("main")); // so the retry has nothing to start
    };
}

// The view commands end an unsaved query too, and the grid then asks for the query of the view it shows.
static void RegisterUnsavedQueryViewCommands(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_ViewCommandsRunTheShownViewsQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string first = CreateView(ctx, app, "zz query first", "summary ~ zqxfirst");
        IM_CHECK(!first.empty());
        guard.created.push_back(first);

        PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        IM_CHECK(DispatchFromWorker(ctx, app, "view.update", {{"jql", "summary ~ zqxnamed"}}).Ok);
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, "summary ~ zqxnamed"));

        // Without a sync asked for: the dropped query's rows would stay under the new view's name.
        typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        const smatchet::cmd::CommandResult made =
            DispatchFromWorker(ctx, app, "view.create", {{"name", "zz query second"}, {"jql", "summary ~ zqxsecond"}});
        IM_CHECK(made.Ok && made.Data);
        const std::string second = made.Data->value("id", std::string());
        guard.created.push_back(second);
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, "summary ~ zqxsecond"));

        // What Duplicate and New View in the Views editor post.
        typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        ViewDefinition copy;
        copy.Name = "zz query copy";
        copy.Jql = "summary ~ zqxcopy";
        copy.Fields = {"summary"};
        g_ui.viewsPendingCreatePayload = copy;
        g_ui.viewsPendingCreateToastTitle = "View duplicated";
        g_ui.viewsPendingCreate = true;
        IM_CHECK(YieldUntil(ctx, [&] { return !g_ui.viewsPendingCreate && g_ui.focusedPane().viewId != second; }));
        guard.created.push_back(g_ui.focusedPane().viewId);
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, copy.Jql));

        typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        IM_CHECK(DispatchFromWorker(ctx, app, "view.activate", {{"id", first}}).Ok);
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, "summary ~ zqxnamed"));

        IM_CHECK(DispatchFromWorker(ctx, app, "view.activate", {{"id", second}}).Ok);
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.focusedPane().viewId == second; }));
        typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        IM_CHECK(DispatchFromWorker(ctx, app, "view.delete", {{"id", second}}).Ok);
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.focusedPane().viewId != second; }));
        IM_CHECK_STR_NE(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxtyped");
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, g_ui.cfg.JqlQuery));
    };
}

// Discard in one of two panes on the same view: both go back to the saved query's rows.
static void RegisterUnsavedQueryDiscard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_DiscardReachesEveryPaneOfTheView");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        guard.created.push_back(CreateView(ctx, app, "zz pane shared", saved.c_str()));
        IM_CHECK(!guard.created.back().empty());
        const std::string second = OpenPaneBeside(ctx, app, guard, nullptr);
        IM_CHECK(!second.empty());
        IM_CHECK(FocusPane(ctx, app, "main"));
        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        const PaneSyncMark before = MarkOf(app, second);
        IM_CHECK(FocusPane(ctx, app, second));
        IM_CHECK(WaitForPaneQuery(ctx, app, second, before, "summary ~ zqxtyped"));

        const PaneSyncMark other = MarkOf(app, second);
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        const ImGuiTestItemInfo strip =
            ctx->WindowInfo(("//" + g_ui.gridPanes[1].cachedWindowName + "/##UnsavedQueryStrip").c_str());
        IM_CHECK(strip.Window != nullptr);
        ctx->SetRef(strip.Window->ID);
        ctx->ItemClick("Discard");
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }));
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), second.c_str());
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, second, other, saved));
        IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, saved));
    };
}

// The unsaved query ends with the pane that is closed, when a pane of another view takes over. Neither view saves it.
static void RegisterUnsavedQueryPaneClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_EndsWithItsClosedPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string left = CreateView(ctx, app, "zz pane left", "summary ~ zqxsaved");
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz pane right");
        IM_CHECK(!second.empty());
        const std::string right = guard.created.back();
        IM_CHECK(ApplyUnsavedQuery(ctx, "summary ~ zqxtyped", g_ui.gridPanes[1].cachedWindowName));

        IM_CHECK(DispatchFromWorker(ctx, app, "pane.close", {{"id", second}}).Ok);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1 && g_ui.focusedPaneId == "main"; }));
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }));
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxsaved");
        // A later save writes every view: this one's own must not bring the closed pane's query along.
        IM_CHECK(DispatchFromWorker(ctx, app, "view.update", {{"name", "zz pane left again"}}).Ok);
        IM_CHECK(
            views_test::WaitWallClock(ctx, [&] { return views_test::ViewOnDisk(left).Name == "zz pane left again"; }));
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(right).Jql.c_str(), "summary ~ zqxright");
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(left).Jql.c_str(), "summary ~ zqxsaved");
    };
}

// Ctrl+S gives the typed query to the view it was typed in, in the views file too, and to no other view.
static void RegisterUnsavedQuerySave(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_SaveWritesTheTypedQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string other = CreateView(ctx, app, "zz query other", "summary ~ zqxother");
        const std::string view = CreateView(ctx, app, "zz query view", "summary ~ zqxsaved");
        guard.created = {other, view};
        IM_CHECK(!other.empty() && !view.empty());
        RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(view).Jql.c_str(), "summary ~ zqxsaved");
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }));
        IM_CHECK(
            views_test::WaitWallClock(ctx, [&] { return views_test::ViewOnDisk(view).Jql == "summary ~ zqxtyped"; }));
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(view).Name.c_str(), "zz query view");
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(other).Jql.c_str(), "summary ~ zqxother");
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxtyped");
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().viewId.c_str(), view.c_str());
    };
}

// Save as new gives the unsaved query to the new view; the view it was typed in keeps its saved one.
static void RegisterUnsavedQuerySaveAsNew(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_SaveAsNewLeavesTheOldViewAsSaved");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string old = CreateView(ctx, app, "zz query old", "summary ~ zqxsaved");
        IM_CHECK(!old.empty());
        guard.created.push_back(old);
        RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S);
        IM_CHECK(YieldUntil(ctx, [] { return smatchet::ui::AnyModalDialogOpen(); }));
        ctx->Yield(2);
        ctx->KeyCharsReplaceEnter("zz query new"); // the suggested name is selected
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.focusedPane().viewId != old; }));
        const std::string made = g_ui.focusedPane().viewId;
        guard.created.push_back(made);
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
        IM_CHECK(views_test::WaitWallClock(ctx, [&] { return views_test::ViewOnDisk(made).Id == made; }));
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(made).Jql.c_str(), "summary ~ zqxtyped");
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(old).Jql.c_str(), "summary ~ zqxsaved");
        IM_CHECK(DispatchFromWorker(ctx, app, "view.activate", {{"id", old}}).Ok);
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxsaved");
    };
}

// A pane of another tracker takes the focus: the strip does not follow it there, and the pane left asks for its saved
// query again.
static void RegisterUnsavedQueryTrackerPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_EndsWhenAPaneOfAnotherTrackerTakesOver");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        const std::string left = CreateView(ctx, app, "zz tracker left", saved.c_str());
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        const PaneSyncMark typed = RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            IM_CHECK_NO_RET(!g_ui.viewsDirty);
            IM_CHECK_STR_NE_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxtyped");
            IM_CHECK_NO_RET(WaitForPaneQuery(ctx, app, "main", typed, saved));
            IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(left).Jql.c_str(), saved.c_str());
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        // Adopted on one of the next frames: a finished field list of the other tracker is thrown away first.
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == saved; }, 30));
    };
}

namespace {

// Chooses `tracker` in Preferences and saves with Ctrl+S. The window must be closed; it is closed again afterwards.
bool SaveTrackerInPreferences(ImGuiTestContext* ctx, AppController* app, const char* tracker) {
    prefs_test::DescribeLiveMcpServerInConfig(app); // or the save would stop the server that drives this run
    g_ui.preferencesCategory = PreferencesCategory::Connections;
    g_ui.prefsSearch.clear();
    if (!prefs_test::OpenPreferences(ctx) || !YieldUntil(ctx, [] {
            g_ui.requestPreferencesFocus = true;
            return g_ui.preferencesBuffersLoaded;
        })) {
        return false;
    }
    ctx->Yield(3);
    std::snprintf(g_ui.trackerTypeBuf, sizeof(g_ui.trackerTypeBuf), "%s", tracker);
    ctx->Yield();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
    const bool saved = YieldUntil(ctx, [&] { return g_ui.cfg.TrackerType == tracker; }, 60);
    g_ui.requestPreferencesFocus = false;
    g_ui.showPreferences = false;
    return YieldUntil(ctx, [] { return !g_ui.showPreferences && !g_ui.preferencesBuffersLoaded; }) &&
           YieldUntil(ctx, [app] { return !app->IsSyncPendingOrActive(); }, 600) && saved;
}

} // namespace

// The same through Preferences, where the save itself moves the views to the other tracker.
static void RegisterUnsavedQueryTrackerSaved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "UnsavedQuery_EndsWhenPreferencesChangeTheTracker");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        const std::string left = CreateView(ctx, app, "zz tracker saved", saved.c_str());
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        const std::string home = g_ui.cfg.TrackerType;
        RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");

        IM_CHECK_NO_RET(SaveTrackerInPreferences(ctx, app, "GitHub"));
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
        IM_CHECK_STR_NE_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxtyped");
        IM_CHECK_STR_EQ_NO_RET(views_test::ViewOnDisk(left).Jql.c_str(), saved.c_str());
        IM_CHECK(SaveTrackerInPreferences(ctx, app, home.c_str()));
        IM_CHECK(DispatchFromWorker(ctx, app, "view.activate", {{"id", left}}).Ok);
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), saved.c_str());
    };
}

// A name or a query longer than the editor's fields hold is refused, and nothing changes.
static void RegisterViewCommandsLengths(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewCommands_RefuseTextLongerThanTheEditorHolds");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string view = CreateView(ctx, app, "zz lengths", "summary ~ zqxsaved");
        IM_CHECK(!view.empty());
        guard.created.push_back(view);
        const std::string longName(1025, 'n');
        const std::string longQuery(32768, 'q');
        for (const char* command : {"view.create", "view.update"}) {
            IM_CHECK_NO_RET(!DispatchFromWorker(ctx, app, command, {{"name", longName}}).Ok);
            IM_CHECK_NO_RET(!DispatchFromWorker(ctx, app, command, {{"name", "zz too long"}, {"jql", longQuery}}).Ok);
        }
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().viewId.c_str(), view.c_str());
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxsaved");
        const smatchet::cmd::CommandResult fits = DispatchFromWorker(
            ctx, app, "view.update", {{"name", std::string(1024, 'n')}, {"jql", std::string(32767, 'q')}});
        IM_CHECK_NO_RET(fits.Ok);
    };
}

// Types a title into the new-issue row of `gitHub`'s own grid, leaves the issue type empty and presses Create.
static void CreateOnGitHubPane(ImGuiTestContext* ctx, AppController* app, const two_tracker::GitHubPane& gitHub,
                               const smatchet_tests::FakeTrackerClient& jira) {
    const char* const kKey = "ui-test-owner/ui-test-repo#41";
    const char* const kTitle = "Filed on the second tracker";
    IM_CHECK(DispatchFromWorker(ctx, app, "view.update", {{"fields", {"status", "summary"}}}).Ok);
    gitHub.Client()->SetRequiresIssueType(false); // as GitHub answers; the fake's own default is Jira's
    gitHub.Client()->EnqueueCreateIssueSuccess(kKey);
    const std::size_t jiraCreates = jira.CreateIssueCallCount();

    const std::string window = gitHub.WindowName();
    ctx->SetRef(window.c_str());
    IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/+ New Issue"); }));
    ctx->ItemClick("**/+ New Issue");
    IM_CHECK(YieldUntil(ctx, [] {
        return g_ui.newIssueDraftActive && !g_ui.newIssueFocusSummaryPending && ImGui::GetIO().WantTextInput;
    }));
    g_ui.newIssueDraft.ProjectKey = "ui-test-owner/ui-test-repo";
    ctx->Yield(2);
    ctx->KeyChars(kTitle);
    ctx->Yield(2);
    IM_CHECK(g_ui.newIssueDraft.IssueTypeId.empty() && g_ui.newIssueDraft.IssueTypeName.empty());

    ctx->ItemClick("**/Create");
    IM_CHECK(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight && !g_ui.newIssueDraftActive; }));
    IM_CHECK_STR_EQ(g_ui.gridEditError.c_str(), "");
    IM_CHECK_EQ(gitHub.Client()->CreateIssueCallCount(), static_cast<std::size_t>(1));
    IM_CHECK_EQ(jira.CreateIssueCallCount(), jiraCreates); // the other pane's tracker was not asked
    IM_CHECK(YieldUntil(ctx, [&] {
        const auto rows = app->GetPaneTicketsSnapshot(gitHub.Id());
        return rows != nullptr && std::any_of(rows->begin(), rows->end(), [&](const CachedTicket& row) {
                   return row.id == kKey && row.GetFieldValue("summary") == kTitle;
               });
    }));
}

// GridPanes / SecondTracker_CreatesWithoutAnIssueType: GitHub and Linear have no issue types, and creating there was
// refused for the lack of one (#2882). The row of a GitHub pane beside a Jira one must file the issue on GitHub.
static void RegisterSecondTrackerCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "SecondTracker_CreatesWithoutAnIssueType");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        const std::shared_ptr<ITrackerBackend> home = app->BackendShared();
        const auto* const jira = dynamic_cast<const smatchet_tests::FakeTrackerClient*>(home.get());
        IM_CHECK(jira != nullptr);
        const BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        two_tracker::GitHubPane gitHub;
        const bool ready = gitHub.Open(ctx, *app) && gitHub.LoadCatalog(ctx, *app);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            CreateOnGitHubPane(ctx, app, gitHub, *jira);
        }
        // Only a failed case leaves the row open; the next one must not find it.
        g_ui.newIssueDraftActive = false;
        g_ui.gridEditSuccess.clear();
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

namespace {

// One command of a run without a frame in between, and its answer.
struct ScriptedCall {
    const char* name;
    nlohmann::json args;
    bool ok = false;
    nlohmann::json data;
    bool focusOnItsWay = false; // when the call ran, the host had a focus switch to replay
    ScriptedCall(const char* n, nlohmann::json a) : name(n), args(std::move(a)) {}
};

// Runs `calls` one after the other at the start of the next frame, as a Lua script does.
bool RunInNextFrame(ImGuiTestContext* ctx, AppController* app, std::vector<ScriptedCall>& calls) {
    std::atomic<bool> done{false};
    app->PostToMainThread([&] {
        for (ScriptedCall& call : calls) {
            smatchet::cmd::CommandContext cc;
            cc.Source = smatchet::cmd::CommandSource::Lua;
            call.focusOnItsWay = g_ui.gridPaneFocusReassigned;
            const smatchet::cmd::CommandResult r = app->Commands().Dispatch(call.name, call.args, cc);
            call.ok = r.Ok;
            if (r.Data) {
                call.data = *r.Data;
            }
        }
        done.store(true);
    });
    while (!done.load()) {
        ctx->Yield(); // the posted calls use this function's locals: never leave before they ran
    }
    return std::all_of(calls.begin(), calls.end(), [](const ScriptedCall& call) { return call.ok; });
}

// `paneId` has the focus and shows `viewId` with the rows of its query; `otherId` keeps `otherView`.
void CheckPaneTookView(ImGuiTestContext* ctx, AppController* app, const std::string& paneId, const std::string& viewId,
                       const std::string& query, const std::string& otherId, const std::string& otherView,
                       const std::string& otherQuery) {
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [&] { return app->GetPaneLastSyncedJql(paneId) == query && !app->IsSyncPendingOrActive(); }, 600));
    ctx->Yield(10); // a late replay would put the old view back
    const GridPane* const pane = FindGridPaneById(g_ui.gridPanes, paneId);
    const GridPane* const other = FindGridPaneById(g_ui.gridPanes, otherId);
    IM_CHECK(pane != nullptr && other != nullptr);
    IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), paneId.c_str());
    IM_CHECK_STR_EQ_NO_RET(pane->viewId.c_str(), viewId.c_str());
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), query.c_str());
    IM_CHECK_STR_EQ_NO_RET(app->GetPaneLastSyncedJql(paneId).c_str(), query.c_str());
    IM_CHECK_STR_EQ_NO_RET(other->viewId.c_str(), otherView.c_str());
    IM_CHECK_STR_EQ_NO_RET(app->GetPaneLastSyncedJql(otherId).c_str(), otherQuery.c_str());
}

} // namespace

// A script opens a pane, or moves the focus to one, and picks a view right after: the pane that gets the focus shows
// that view, and the pane it left keeps its own (#3525). The view command comes in the frame of the pane command, or in
// the one after it, before the host has replayed the focus switch.
static void RegisterViewPickedBeforePaneHasFocus(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedBeforeThePaneHasTheFocus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string left = CreateView(ctx, app, "zz pick left", "summary ~ zqxleft");
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        const PaneSyncMark none;
        IM_CHECK(WaitForPaneQuery(ctx, app, "main", none, "summary ~ zqxleft"));

        for (const bool paneExists : {true, false}) {
            ctx->LogInfo("pane.new, then view.create %s", paneExists ? "once the pane is there" : "in the same frame");
            const std::string query = paneExists ? "summary ~ zqxsecond" : "summary ~ zqxfirst";
            std::vector<ScriptedCall> calls;
            calls.emplace_back("pane.new", nlohmann::json::object());
            if (paneExists) {
                IM_CHECK(RunInNextFrame(ctx, app, calls));
                // No frame more than needed: the host replays the switch in the one after it made the pane.
                for (int i = 0; i < 5 && g_ui.gridPanes.size() < 2; ++i) {
                    ctx->Yield();
                }
                calls.clear();
            }
            nlohmann::json view;
            view["name"] = "zz pick " + query;
            view["jql"] = query;
            view["triggerSync"] = true;
            calls.emplace_back("view.create", view);
            IM_CHECK(RunInNextFrame(ctx, app, calls));
            IM_CHECK_EQ(calls.back().focusOnItsWay, paneExists); // the moment under test
            const std::string id = calls.back().data.value("id", std::string());
            guard.created.push_back(id);
            IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2; }));
            const std::string second = g_ui.gridPanes[1].id;
            CheckPaneTookView(ctx, app, second, id, query, "main", left, "summary ~ zqxleft");
            IM_CHECK(ClosePaneTwo(ctx, app));
            IM_CHECK(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == "summary ~ zqxleft"; }));
        }
    };
}

// The same for pane.focus and view.activate.
static void RegisterViewActivatedBeforePaneHasFocus(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedRightAfterPaneFocus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string first = CreateView(ctx, app, "zz pick first", "summary ~ zqxfirst");
        const std::string left = CreateView(ctx, app, "zz pick left", "summary ~ zqxleft");
        guard.created = {first, left};
        IM_CHECK(!first.empty() && !left.empty());
        const PaneSyncMark none;
        IM_CHECK(WaitForPaneQuery(ctx, app, "main", none, "summary ~ zqxleft"));
        const std::string second = OpenPaneBeside(ctx, app, guard, "zz pick right");
        IM_CHECK(!second.empty());
        const std::string right = guard.created.back();
        IM_CHECK(FocusPane(ctx, app, "main"));
        std::vector<ScriptedCall> calls;
        calls.emplace_back("pane.focus", nlohmann::json{{"id", second}});
        calls.emplace_back("view.activate", nlohmann::json{{"id", first}});
        IM_CHECK(RunInNextFrame(ctx, app, calls));
        CheckPaneTookView(ctx, app, second, first, "summary ~ zqxfirst", "main", left, "summary ~ zqxleft");

        ctx->LogInfo("the view that is active already, picked for a pane that shows another one");
        IM_CHECK(DispatchFromWorker(ctx, app, "view.activate", {{"id", right}}).Ok);
        IM_CHECK(FocusPane(ctx, app, "main"));
        calls.clear();
        calls.emplace_back("pane.focus", nlohmann::json{{"id", second}});
        calls.emplace_back("view.activate", nlohmann::json{{"id", left}});
        IM_CHECK(RunInNextFrame(ctx, app, calls));
        CheckPaneTookView(ctx, app, second, left, "summary ~ zqxleft", "main", left, "summary ~ zqxleft");
    };
}

// The same with an unsaved query up: it ends, and the pane that was left goes back to its view's saved query.
static void RegisterViewPickedDropsUnsavedQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedBeforeThePaneExists_UnsavedQueryEnds");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string saved = "summary ~ zqxsaved";
        const std::string left = CreateView(ctx, app, "zz pick saved", saved.c_str());
        IM_CHECK(!left.empty());
        guard.created.push_back(left);
        RunUnsavedQuery(ctx, app, "summary ~ zqxtyped");
        std::vector<ScriptedCall> calls;
        calls.emplace_back("pane.new", nlohmann::json::object());
        calls.emplace_back("view.create", nlohmann::json{{"name", "zz pick new"}, {"jql", "summary ~ zqxnew"}});
        IM_CHECK(RunInNextFrame(ctx, app, calls));
        const std::string id = calls.back().data.value("id", std::string());
        guard.created.push_back(id);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2; }));
        CheckPaneTookView(ctx, app, g_ui.gridPanes[1].id, id, "summary ~ zqxnew", "main", left, saved);
        IM_CHECK_NO_RET(!g_ui.viewsDirty);
    };
}

namespace {

// Two panes side by side: "main" on `Left`, with the focus, and `Second` on `Right`.
struct TwoPanesOnViews {
    std::string First; // on no pane
    std::string Left;
    std::string Right;
    std::string Second;
};

bool OpenTwoPanesOnViews(ImGuiTestContext* ctx, AppController* app, OwnViewsGuard& guard, TwoPanesOnViews& out) {
    out.First = CreateView(ctx, app, "zz pick first", "summary ~ zqxfirst");
    guard.created.push_back(out.First);
    out.Left = CreateView(ctx, app, "zz pick left", "summary ~ zqxleft");
    guard.created.push_back(out.Left);
    IM_CHECK_RETV(!out.First.empty() && !out.Left.empty(), false);
    IM_CHECK_RETV(WaitForPaneQuery(ctx, app, "main", PaneSyncMark(), "summary ~ zqxleft"), false);
    out.Second = OpenPaneBeside(ctx, app, guard, "zz pick right");
    IM_CHECK_RETV(!out.Second.empty(), false);
    out.Right = guard.created.back();
    IM_CHECK_RETV(FocusPane(ctx, app, "main"), false);
    IM_CHECK_RETV(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600), false);
    return true;
}

} // namespace

// The script moves on to another pane before the first one had the focus: the first one still shows the view it was
// given, with that view's rows and name.
static void RegisterViewPickedThenFocusMovesOn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedThenFocusMovesOn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        TwoPanesOnViews panes;
        IM_CHECK(OpenTwoPanesOnViews(ctx, app, guard, panes));
        const PaneSyncMark before = MarkOf(app, panes.Second);
        std::vector<ScriptedCall> calls;
        calls.emplace_back("pane.focus", nlohmann::json{{"id", panes.Second}});
        calls.emplace_back("view.activate", nlohmann::json{{"id", panes.First}});
        calls.emplace_back("pane.focus", nlohmann::json{{"id", "main"}});
        IM_CHECK(RunInNextFrame(ctx, app, calls));
        IM_CHECK(WaitForPaneQuery(ctx, app, panes.Second, before, "summary ~ zqxfirst"));
        CheckPaneTookView(ctx, app, "main", panes.Left, "summary ~ zqxleft", panes.Second, panes.First,
                          "summary ~ zqxfirst");
        IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, panes.Second)->title.c_str(), "zz pick first");
    };
}

// A refresh, or a second pane.new, right after the pick: both are about the pane that is about to open.
static void RegisterViewPickedThenRefreshOrSecondRequest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedThenRefreshedOrPaneRequestedAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string first = CreateView(ctx, app, "zz pick first", "summary ~ zqxfirst");
        guard.created.push_back(first);
        const std::string left = CreateView(ctx, app, "zz pick left", "summary ~ zqxleft");
        guard.created.push_back(left);
        IM_CHECK(!first.empty() && !left.empty());
        IM_CHECK(WaitForPaneQuery(ctx, app, "main", PaneSyncMark(), "summary ~ zqxleft"));
        for (const char* const last : {"view.refresh_active", "pane.new"}) {
            ctx->LogInfo("pane.new, view.activate, then %s", last);
            const std::uint64_t mainRequest = MarkOf(app, "main").request;
            std::vector<ScriptedCall> calls;
            calls.emplace_back("pane.new", nlohmann::json::object());
            calls.emplace_back("view.activate", nlohmann::json{{"id", first}});
            calls.emplace_back(last, nlohmann::json::object());
            IM_CHECK(RunInNextFrame(ctx, app, calls));
            IM_CHECK(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2; }));
            CheckPaneTookView(ctx, app, g_ui.gridPanes[1].id, first, "summary ~ zqxfirst", "main", left,
                              "summary ~ zqxleft");
            IM_CHECK_EQ_NO_RET(MarkOf(app, "main").request, mainRequest); // the pane that was left asked for nothing
            IM_CHECK(ClosePaneTwo(ctx, app));
            IM_CHECK(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == "summary ~ zqxleft"; }));
        }
    };
}

// With the tracker unreachable the pane still takes the view, both panes keep their rows, and the query of the picked
// view is the one asked for once the tracker answers again (Quality Pillar 6).
static void RegisterViewPickedOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedRightAfterPaneFocus_Offline");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        TwoPanesOnViews panes;
        IM_CHECK(OpenTwoPanesOnViews(ctx, app, guard, panes));
        const auto hasRows = [&](const std::string& id) {
            const auto rows = app->GetPaneTicketsSnapshot(id);
            return rows != nullptr && !rows->empty();
        };
        IM_CHECK(hasRows("main") && hasRows(panes.Second));
        const PaneSyncMark before = MarkOf(app, panes.Second);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        std::vector<ScriptedCall> calls;
        calls.emplace_back("pane.focus", nlohmann::json{{"id", panes.Second}});
        calls.emplace_back("view.activate", nlohmann::json{{"id", panes.First}});
        IM_CHECK(RunInNextFrame(ctx, app, calls));
        IM_CHECK(YieldUntil(ctx, [&] { return app->IsTrackerOffline() && !app->IsSyncPendingOrActive(); }, 600));
        ctx->Yield(10);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), panes.Second.c_str());
        IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, panes.Second)->viewId.c_str(), panes.First.c_str());
        IM_CHECK_STR_EQ_NO_RET(FindGridPaneById(g_ui.gridPanes, "main")->viewId.c_str(), panes.Left.c_str());
        IM_CHECK_NO_RET(hasRows("main"));
        IM_CHECK_NO_RET(hasRows(panes.Second));

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK(DispatchFromWorker(ctx, app, "view.refresh_active", nlohmann::json::object()).Ok);
        IM_CHECK(WaitForPaneQuery(ctx, app, panes.Second, before, "summary ~ zqxfirst"));
    };
}

// view.refresh_active says that nothing runs when no pane shows the view it would refresh: the focus is on its way to
// another pane, and the pane being left no longer shows the active view.
static void RegisterRefreshThatNoPaneShows(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "RefreshOfAViewNoPaneShowsIsNotTriggered");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        TwoPanesOnViews panes;
        IM_CHECK(OpenTwoPanesOnViews(ctx, app, guard, panes));
        IM_CHECK(FocusPane(ctx, app, "main"));
        std::atomic<bool> ran{false};
        nlohmann::json answer;
        // One posted call: no frame draws, and so no focus moves, between the two commands.
        app->PostToMainThread([&] {
            smatchet::cmd::CommandContext cc;
            cc.Source = smatchet::cmd::CommandSource::Lua;
            GridPane* const left = FindGridPaneById(g_ui.gridPanes, "main");
            if (left != nullptr &&
                app->Commands().Dispatch("pane.focus", nlohmann::json{{"id", panes.Second}}, cc).Ok) {
                const std::string kept = left->viewId;
                left->viewId = "no-such-view";
                const auto result = app->Commands().Dispatch("view.refresh_active", nlohmann::json::object(), cc);
                left->viewId = kept;
                if (result.Ok && result.Data) {
                    answer = *result.Data;
                }
            }
            ran.store(true);
        });
        while (!ran.load()) { // the posted call writes to this frame: never leave before it ran
            ctx->Yield();
        }
        IM_CHECK_STR_EQ(answer.dump().c_str(), "{\"full\":false,\"triggered\":false}");
    };
}

// view.refresh_active --full right after pane.focus downloads every ticket again, in the pane that shows the view.
static void RegisterFullRefreshRightAfterPaneFocus(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "FullRefreshRightAfterPaneFocus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        TwoPanesOnViews panes;
        IM_CHECK(OpenTwoPanesOnViews(ctx, app, guard, panes));
        // Without a pick the active view is still that of the pane being left. FocusBack: that pane owes the full run
        // and gets the focus again while another view is active.
        enum class Order { RefreshOnly, PickThenRefresh, RefreshThenPickAndFocusBack };
        for (const Order order : {Order::RefreshOnly, Order::PickThenRefresh, Order::RefreshThenPickAndFocusBack}) {
            const bool picksView = order == Order::PickThenRefresh;
            ctx->LogInfo("full refresh, order %d", static_cast<int>(order));
            const std::string target = picksView ? panes.Second : std::string("main");
            const std::string query = picksView ? "summary ~ zqxfirst" : "summary ~ zqxleft";
            IM_CHECK(FocusPane(ctx, app, "main"));
            // One plain run first, so that full is not just what a pane's first run is.
            const PaneSyncMark plain = MarkOf(app, "main");
            IM_CHECK(DispatchFromWorker(ctx, app, "view.refresh_active", nlohmann::json::object()).Ok);
            IM_CHECK(WaitForPaneQuery(ctx, app, "main", plain, "summary ~ zqxleft"));
            // A plain run that could not be a delta says why; a full one that was asked for has no reason to give.
            const auto wasAskedFull = [app](const std::string& pane) {
                const smatchet::sync::SyncSessionStats stats = app->GetPaneLastSyncSessionStats(pane);
                return stats.Mode == "full" && stats.FallbackReason.empty();
            };
            IM_CHECK(!wasAskedFull("main"));
            const PaneSyncMark before = MarkOf(app, target);
            std::vector<ScriptedCall> calls;
            calls.emplace_back("pane.focus", nlohmann::json{{"id", panes.Second}});
            if (picksView) {
                calls.emplace_back("view.activate", nlohmann::json{{"id", panes.First}});
            }
            calls.emplace_back("view.refresh_active", nlohmann::json{{"full", true}});
            if (order == Order::RefreshThenPickAndFocusBack) {
                calls.emplace_back("view.activate", nlohmann::json{{"id", panes.First}});
                calls.emplace_back("pane.focus", nlohmann::json{{"id", "main"}});
            }
            IM_CHECK(RunInNextFrame(ctx, app, calls));
            IM_CHECK(WaitForPaneQuery(ctx, app, target, before, query));
            IM_CHECK_NO_RET(wasAskedFull(target));
        }
    };
}

// A click moved the focus in the last frame, and a script moves it back and refreshes: the refresh is for the pane the
// click went to, which shows the active view, and the pane that gets the focus keeps its own query.
static void RegisterRefreshRightAfterClick(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "RefreshInTheFrameAfterAClickMovedTheFocus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        TwoPanesOnViews panes;
        IM_CHECK(OpenTwoPanesOnViews(ctx, app, guard, panes));
        const std::string window = FindGridPaneById(g_ui.gridPanes, panes.Second)->cachedWindowName;
        const PaneSyncMark before = MarkOf(app, panes.Second);
        std::string mainQuery;
        bool ok = false;
        bool moved = false;
        for (int i = 0; i < 60 && !moved; ++i) {
            std::atomic<bool> ran{false};
            app->PostToMainThread([&] {
                if (g_ui.focusedPaneId == panes.Second) { // the first frame after the host followed the window
                    smatchet::cmd::CommandContext cc;
                    cc.Source = smatchet::cmd::CommandSource::Lua;
                    ok = app->Commands().Dispatch("pane.focus", nlohmann::json{{"id", "main"}}, cc).Ok &&
                         app->Commands().Dispatch("view.refresh_active", nlohmann::json::object(), cc).Ok;
                    mainQuery = app->GetPaneLastSyncedJql("main");
                    moved = true;
                } else {
                    ImGui::FocusWindow(ImGui::FindWindowByName(window.c_str())); // what a click in it does
                }
                ran.store(true);
            });
            while (!ran.load()) {
                ctx->Yield(); // the posted call uses this function's locals: never leave before it ran
            }
        }
        IM_CHECK(moved && ok);
        IM_CHECK_STR_EQ_NO_RET(mainQuery.c_str(), "summary ~ zqxleft");
        IM_CHECK(WaitForPaneQuery(ctx, app, panes.Second, before, "summary ~ zqxright"));
        CheckPaneTookView(ctx, app, "main", panes.Left, "summary ~ zqxleft", panes.Second, panes.Right,
                          "summary ~ zqxright");
    };
}

// The mobile shell has no focus switch to wait for: a view command means the pane on screen, whatever is requested.
static void RegisterViewPickedInMobileMode(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridPanes", "ViewPickedInMobileModeGoesToThePaneOnScreen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootSyncPrimaryLive(ctx);
        if (app == nullptr) {
            return;
        }
        OwnViewsGuard guard{ctx, app, g_ui.focusedPane().viewId, {}};
        const std::string first = CreateView(ctx, app, "zz pick first", "summary ~ zqxfirst");
        guard.created.push_back(first);
        const std::string left = CreateView(ctx, app, "zz pick left", "summary ~ zqxleft");
        guard.created.push_back(left);
        IM_CHECK(!first.empty() && !left.empty());
        IM_CHECK(WaitForPaneQuery(ctx, app, "main", PaneSyncMark(), "summary ~ zqxleft"));
        const PaneSyncMark before = MarkOf(app, "main");
        std::atomic<bool> done{false};
        bool ok = false;
        bool requestTookView = true;
        app->PostToMainThread([&] {
            // Only while the command runs: no frame is drawn with it.
            const bool seeded = g_ui.mobileDockSeeded;
            g_ui.mobileDockSeeded = true;
            g_ui.paneAddRequest.sourceId = "main"; // what pane.new leaves behind there: nothing consumes it
            smatchet::cmd::CommandContext cc;
            cc.Source = smatchet::cmd::CommandSource::Lua;
            ok = app->Commands().Dispatch("view.activate", nlohmann::json{{"id", first}}, cc).Ok;
            requestTookView = !g_ui.paneAddRequest.targetViewId.empty();
            g_ui.paneAddRequest = PaneAddRequest();
            g_ui.mobileDockSeeded = seeded;
            done.store(true);
        });
        while (!done.load()) {
            ctx->Yield(); // the posted call uses this function's locals: never leave before it ran
        }
        IM_CHECK(ok);
        IM_CHECK_NO_RET(!requestTookView);
        IM_CHECK(WaitForPaneQuery(ctx, app, "main", before, "summary ~ zqxfirst"));
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().viewId.c_str(), first.c_str());
    };
}

extern "C" void SmatchetRegisterGridPaneWindowsTests(ImGuiTestEngine* engine) {
    RegisterGridPaneNewSplitFocusClose(engine);
    RegisterNonFocusedVisiblePaneSyncs(engine);
    RegisterQueryChangedInOtherPane(engine);
    RegisterTwoJiraSitesShowPickerCaret(engine);
    RegisterTwoJiraSitesRowOpensPaneOnSite(engine);
    RegisterTwoJiraSitesRowOpensPaneOffline(engine);
    RegisterTabKeys(engine);
    RegisterPaneFocusById(engine);
    RegisterCtrlTabHeld(engine);
    RegisterCloseAgain(engine);
    RegisterCloseAfterLog(engine);
    RegisterCloseKeepsLog(engine);
    RegisterAddReplacesLatch(engine);
    RegisterAddTooltipNamesItsKeys(engine);
    RegisterHiddenPaneRetires(engine);
    RegisterSortReachesOtherPane(engine);
    RegisterPaneSaveAtExit(engine);
    RegisterColumnChangeKeepsDraft(engine);
    RegisterCatalogCue(engine);
    RegisterSecondTrackerCreate(engine);
    RegisterUnsavedQueryPaneSwitch(engine);
    RegisterUnsavedQueryHiddenPaneKeepsRow(engine);
    RegisterUnsavedQueryEarlySearch(engine);
    RegisterUnsavedQuerySameView(engine);
    RegisterUnsavedQueryNewPane(engine);
    RegisterUnsavedQueryOffline(engine);
    RegisterUnsavedQueryViewCommands(engine);
    RegisterUnsavedQueryDiscard(engine);
    RegisterUnsavedQueryPaneClosed(engine);
    RegisterUnsavedQuerySave(engine);
    RegisterUnsavedQuerySaveAsNew(engine);
    RegisterUnsavedQueryTrackerPane(engine);
    RegisterUnsavedQueryTrackerSaved(engine);
    RegisterViewCommandsLengths(engine);
    RegisterViewPickedBeforePaneHasFocus(engine);
    RegisterViewActivatedBeforePaneHasFocus(engine);
    RegisterViewPickedDropsUnsavedQuery(engine);
    RegisterViewPickedThenFocusMovesOn(engine);
    RegisterViewPickedThenRefreshOrSecondRequest(engine);
    RegisterViewPickedOffline(engine);
    RegisterRefreshThatNoPaneShows(engine);
    RegisterFullRefreshRightAfterPaneFocus(engine);
    RegisterRefreshRightAfterClick(engine);
    RegisterViewPickedInMobileMode(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
