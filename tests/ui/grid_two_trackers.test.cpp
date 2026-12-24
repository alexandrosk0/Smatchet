// grid_two_trackers.test.cpp — bucket-E: two visible grid panes on two trackers keep their own view, columns, query and
// parent switches when the focus moves between them (#3220, #3221, #3222, #3223, #3243).
//
// The first pane shows the Jira fixture; two_tracker_panes.h opens the GitHub one, docked beside it so both draw every
// frame. scripts/dev/test-ui-grid-pane-windows.sh runs the group; without its fixture every case skips.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "GridPane.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "two_tracker_panes.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdlib>
#include <set>
#include <string>

extern UiDrawSession g_ui;

namespace {

using two_tracker::YieldUntil;

const char* const kHomeWindow = "Smatchet - Active Project";

bool FixtureSet() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform
#endif
    return std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") != nullptr;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
}

// The Jira pane and a GitHub pane side by side. Start() leaves the GitHub pane focused; Finish() closes it.
class TwoPanes {
  public:
    explicit TwoPanes(ImGuiTestContext* ctx) : ctx_(ctx) {}

    bool Start() {
        app_ = SmatchetActiveUiTestAppController();
        IM_CHECK_RETV(app_ != nullptr, false);
        g_ui.cfg.WhisperSetupCompleted = true; // its banner floats over the header row
        app_->SyncWithBackend();
        const bool live = YieldUntil(ctx_, [this] {
            g_ui.requestActiveProjectFocus = true;
            const ImGuiWindow* win = ImGui::FindWindowByName(kHomeWindow);
            return win != nullptr && win->Active && g_ui.gridPanesLoaded && !app_->IsSyncPendingOrActive() &&
                   !app_->GetActiveTickets().empty();
        });
        IM_CHECK_RETV(live, false);
        homeId_ = g_ui.focusedPaneId;
        const bool open = gitHub_.Open(ctx_, *app_);
        IM_CHECK_RETV(open, false);
        ctx_->DockInto(GitHubRef().c_str(), HomeRef().c_str(), ImGuiDir_Right);
        const bool bothDrawn = YieldUntil(ctx_, [this] {
            const ImGuiWindow* home = ImGui::FindWindowByName(kHomeWindow);
            const ImGuiWindow* other = ImGui::FindWindowByName(gitHub_.WindowName().c_str());
            return home != nullptr && other != nullptr && home->Active && !home->Hidden && other->Active &&
                   !other->Hidden;
        });
        IM_CHECK_RETV(bothDrawn, false);
        return FocusGitHub();
    }
    void Finish() {
        if (app_ != nullptr) {
            IM_CHECK_NO_RET(gitHub_.Close(ctx_, *app_));
        }
    }

    bool FocusHome() { return Focus(HomeRef(), homeId_); }
    bool FocusGitHub() { return Focus(GitHubRef(), gitHub_.Id()); }

    GridPane* Home() const { return FindGridPaneById(g_ui.gridPanes, homeId_); }
    GridPane* GitHub() const { return FindGridPaneById(g_ui.gridPanes, gitHub_.Id()); }
    two_tracker::GitHubPane& Opener() { return gitHub_; }
    AppController& App() const { return *app_; }
    std::string HomeRef() const { return std::string("//") + kHomeWindow; }
    std::string GitHubRef() const { return std::string("//") + gitHub_.WindowName(); }

  private:
    bool Focus(const std::string& ref, const std::string& paneId) {
        ctx_->WindowFocus(ref.c_str());
        const bool focused =
            YieldUntil(ctx_, [&] { return g_ui.focusedPaneId == paneId && g_ui.focusedPane().focused; });
        ctx_->Yield(3); // both panes draw once more under the new focus
        IM_CHECK_RETV(focused, false);
        return true;
    }

    ImGuiTestContext* ctx_;
    AppController* app_ = nullptr;
    std::string homeId_;
    two_tracker::GitHubPane gitHub_;
};

// Runs `body` with both panes up, and closes the second one whatever happened.
template <typename Body> void WithTwoPanes(ImGuiTestContext* ctx, Body body) {
    if (!FixtureSet()) {
        ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
        return;
    }
    TwoPanes panes(ctx);
    if (panes.Start()) {
        body(panes);
    }
    panes.Finish();
}

// Types `query` into the focused pane's search box and applies it.
bool ApplyQuery(ImGuiTestContext* ctx, const std::string& windowRef, const char* query) {
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    ctx->SetRef(windowRef.c_str());
    ctx->ItemInput("##GridFilter");
    ctx->KeyChars(query);
    ctx->KeyPress(ImGuiKey_Enter);
    const bool applied = YieldUntil(ctx, [&] { return g_ui.focusedPane().facetSource == query; });
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    ctx->Yield();
    return applied;
}

bool FacetMenuEnabled(ImGuiTestContext* ctx, const std::string& windowRef) {
    ctx->SetRef(windowRef.c_str());
    const ImGuiTestItemInfo item = ctx->ItemInfo("facet_row/###facet_add", ImGuiTestOpFlags_NoError);
    return item.ID != 0 && (item.ItemFlags & ImGuiItemFlags_Disabled) == 0;
}

void RegisterUnsavedQueryStaysWithItsTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "UnsavedQueryEndsWhenAnotherTrackersPaneTakesFocus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            const std::string gitHubQuery = g_ui.focusedPane().facetSource;
            if (!panes.FocusHome()) {
                return;
            }
            const std::string homeQuery = g_ui.focusedPane().facetSource;
            IM_CHECK_NO_RET(ApplyQuery(ctx, panes.HomeRef(), "summary ~ twotrackers"));
            IM_CHECK_NO_RET(g_ui.viewsDirty);

            if (!panes.FocusGitHub()) {
                return;
            }
            IM_CHECK_NO_RET(!g_ui.viewsDirty); // the strip would name, and its Discard overwrite, the GitHub view
            IM_CHECK_NO_RET(!g_ui.viewsHasOriginalSnapshot);
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().facetSource.c_str(), gitHubQuery.c_str());
            // The pane left behind shows its confirmed query again, and its filters can still be edited.
            IM_CHECK_STR_EQ_NO_RET(panes.Home()->facetSource.c_str(), homeQuery.c_str());
            IM_CHECK_NO_RET(FacetMenuEnabled(ctx, panes.HomeRef()));
            // Its rows are fetched with that query again: they answered the dropped one.
            const std::string homeId = panes.Home()->id;
            IM_CHECK_NO_RET(
                YieldUntil(ctx, [&] { return panes.App().GetPaneLastSyncSessionStats(homeId).Query == homeQuery; }));
            SmatchetToastManager::Instance().DismissAllLive();

            if (panes.FocusHome()) {
                IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().facetSource.c_str(), homeQuery.c_str());
            }
        });
    };
}

// A pane that lost the focus shows the query its view has now, not the one its last sync started with (#3243).
void RegisterSavedQueryStaysOnTheUnfocusedPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "SavedQueryShowsOnTheUnfocusedPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            if (!panes.FocusHome()) {
                return;
            }
            const std::string homeQuery = g_ui.focusedPane().facetSource;
            IM_CHECK(!homeQuery.empty());
            const char* kSaved = "summary ~ savedquery";
            IM_CHECK_NO_RET(ApplyQuery(ctx, panes.HomeRef(), kSaved));
            g_ui.viewSaveRequestFrames = 3; // as Ctrl+S: the button can be cut off in a narrow pane
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }));
            if (panes.FocusGitHub()) {
                IM_CHECK_STR_EQ_NO_RET(panes.Home()->facetSource.c_str(), kSaved);
                IM_CHECK_NO_RET(FacetMenuEnabled(ctx, panes.HomeRef()));
            }
            if (panes.FocusHome()) { // teardown: the view was saved
                IM_CHECK_NO_RET(ApplyQuery(ctx, panes.HomeRef(), homeQuery.c_str()));
                g_ui.viewSaveRequestFrames = 3; // as Ctrl+S: the button can be cut off in a narrow pane
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }));
            }
            SmatchetToastManager::Instance().DismissAllLive();
        });
    };
}

void RegisterSameViewIdOnTwoTrackers(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "SameViewIdIsNotTheSameView");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            if (!panes.FocusHome()) {
                return;
            }
            GridPane* other = panes.GitHub();
            IM_CHECK(other != nullptr);
            // "New View" gets the id new_view on every tracker: give the GitHub pane the id the Jira view has.
            const std::string ownViewId = other->viewId;
            const std::string homeViewId = panes.Home()->viewId;
            const std::vector<std::string> columnsBefore = other->lastDrawnColumnKeys;
            other->viewId = homeViewId;
            ctx->Yield(5);
            other = panes.GitHub();
            IM_CHECK(other != nullptr);
            IM_CHECK_NO_RET(other->lastGridActiveViewId != homeViewId); // Jira's view was not taken for its own
            IM_CHECK_NO_RET(other->cachedColumnsViewId != homeViewId);
            other->viewId = ownViewId;
            ctx->Yield(3);
            other = panes.GitHub();
            IM_CHECK(other != nullptr);
            IM_CHECK_NO_RET(other->lastDrawnColumnKeys == columnsBefore);
        });
    };
}

void RegisterParentSwitchesFollowTheOwnView(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "HideParentsStaysWithItsPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            if (!panes.FocusHome()) {
                return;
            }
            const auto toggleHideParents = [&] {
                g_ui.focusedPane().sortPopupRequestFrame = ImGui::GetFrameCount();
                ctx->Yield(3);
                ctx->ItemClick((std::string("//$FOCUSED/") +
                                SmatchetLocalization::T("grid.sort.hide_parents", "Hide parent stories"))
                                   .c_str());
                ctx->KeyPress(ImGuiKey_Escape);
                ctx->Yield(3);
            };
            const auto hidesParents = [](const GridPane* pane) {
                return pane != nullptr && pane->cachedSortFingerprint.find('H') != std::string::npos;
            };
            IM_CHECK_NO_RET(!hidesParents(panes.Home()));
            toggleHideParents();
            IM_CHECK_NO_RET(hidesParents(panes.Home()));
            IM_CHECK_NO_RET(!hidesParents(panes.GitHub())); // the unfocused pane does not take the switch over
            if (panes.FocusGitHub()) {
                IM_CHECK_NO_RET(hidesParents(panes.Home())); // and this one does not lose it
                IM_CHECK_NO_RET(!hidesParents(panes.GitHub()));
            }
            if (panes.FocusHome()) {
                toggleHideParents(); // teardown: the view is autosaved
                IM_CHECK_NO_RET(!hidesParents(panes.Home()));
            }
        });
    };
}

void RegisterColumnsRebuiltWithTheOwnCatalog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "RestoredPaneRebuildsColumnsWhenItsCatalogLands");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            IM_CHECK_NO_RET(panes.Opener().LoadCatalog(ctx, panes.App()));
            if (!panes.FocusHome()) {
                return;
            }
            // As after a restart: the columns were built from the pane's stored view while its own field catalog was
            // still loading, so they carry the other tracker's labels.
            GridPane* other = panes.GitHub();
            IM_CHECK(other != nullptr && !other->cachedColumns.empty());
            other->cachedColumnsFromOwnCatalog = false;
            for (TicketGridColumn& column : other->cachedColumns) {
                column.Label = "wrong";
            }
            const bool rebuilt = YieldUntil(
                ctx,
                [&] {
                    const GridPane* pane = panes.GitHub();
                    return pane != nullptr && !pane->cachedColumns.empty() &&
                           pane->cachedColumns.back().Label != "wrong";
                },
                30);
            IM_CHECK_NO_RET(rebuilt);
        });
    };
}

// Edit > Copy on a pane hidden behind another tab copies the cells the user selected, also after a sync changed the
// tickets behind it: the pane's row indices fit only the tickets it last drew (#2915).
void RegisterMenuCopyOnAHiddenPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridTwoTrackers", "MenuCopyOnAHiddenPaneCopiesTheSelectedIssue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithTwoPanes(ctx, [ctx](TwoPanes& panes) {
            const auto sync = [&](std::initializer_list<const char*> ids) {
                std::vector<CachedTicket> rows;
                for (const char* id : ids) {
                    rows.emplace_back();
                    rows.back().id = id;
                }
                const std::size_t count = rows.size();
                panes.Opener().Client()->SetFetchIssuesResult(std::move(rows), /*fullSyncCompleted=*/true);
                panes.App().SyncWithBackend();
                return YieldUntil(ctx, [&] {
                    return !panes.App().IsSyncPendingOrActive() && panes.App().GetActiveTickets().size() == count;
                });
            };
            IM_CHECK_NO_RET(sync({"o/r#1", "o/r#2", "o/r#3"}));
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return panes.GitHub()->filteredIndices.size() == 3; }));
            ctx->Yield(3);
            GridPane* pane = panes.GitHub();
            IM_CHECK(pane != nullptr && pane->ticketsSnapshot && pane->filteredIndices.size() == 3);
            const std::string selected = (*pane->ticketsSnapshot)[pane->filteredIndices[1]].id;
            pane->gridState.RectSel.Rows = {1};
            pane->gridState.RectSel.KeepIssueIds = {selected};
            ctx->Yield(2);
            IM_CHECK_NO_RET(pane->gridState.RectSel.Rows == std::set<int>{1});

            const ImGuiWindow* paneWindow = ImGui::FindWindowByName(panes.Opener().WindowName().c_str());
            IM_CHECK(paneWindow != nullptr && paneWindow->DockId != 0);
            // The Log window becomes a tab of the pane's node and covers it.
            const bool logShown = g_ui.showLogWindow;
            g_ui.showLogWindow = true;
            ctx->Yield(3);
            const ImGuiWindow* logWindow = ImGui::FindWindowByName("Log");
            IM_CHECK(logWindow != nullptr);
            const ImGuiID logDock = logWindow->DockId;
            ctx->DockInto("//Log", panes.GitHubRef().c_str());
            ctx->WindowFocus("//Log");
            ctx->Yield(3);
            IM_CHECK_NO_RET(paneWindow->Hidden || paneWindow->SkipItems);
            IM_CHECK_NO_RET(pane->gridState.RectSel.Rows == std::set<int>{1});
            IM_CHECK_NO_RET(g_ui.focusedPaneId == panes.Opener().Id());
            IM_CHECK_NO_RET(sync({"o/r#7", "o/r#8", "o/r#9", "o/r#10"}));

            ImGui::SetClipboardText("");
            ctx->MenuClick("//##MainMenuBar/Edit/Copy");
            ctx->Yield(2);
            const char* clipboard = ImGui::GetClipboardText();
            const std::string copied = clipboard != nullptr ? clipboard : "";
            IM_CHECK_NO_RET(copied.compare(0, selected.size(), selected) == 0);
            ImGui::DockBuilderDockWindow("Log", logDock);
            g_ui.showLogWindow = logShown;
            ctx->Yield(3);
        });
    };
}

} // namespace

extern "C" void SmatchetRegisterGridTwoTrackersTests(ImGuiTestEngine* engine) {
    RegisterUnsavedQueryStaysWithItsTracker(engine);
    RegisterSavedQueryStaysOnTheUnfocusedPane(engine);
    RegisterSameViewIdOnTwoTrackers(engine);
    RegisterParentSwitchesFollowTheOwnView(engine);
    RegisterColumnsRebuiltWithTheOwnCatalog(engine);
    RegisterMenuCopyOnAHiddenPane(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
