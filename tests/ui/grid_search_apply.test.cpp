// grid_search_apply.test.cpp — bucket-E (ImGui Test Engine) coverage for the grid header
// search box's Enter-apply path. The bucket-A suite
// (tests/Core/GridSearchInputClassifier.test.cpp) already locks the pure
// Jql|TicketKey|TitleSearch *classification*; this TU closes the gap that classifier
// coverage cannot reach — that the live search widget, drawn every frame by the pane
// header, actually ROUTES a committed Enter to the right per-pane side effect for each of
// the three kinds.
//
// WHAT THIS LOCKS IN — typing into the real "##GridFilter" input in the focused pane's
// header and pressing Enter:
//   1. TitleSearch (plain words) → filters the pane's loaded rows and NEVER mutates a saved
//      view (the text stays in the box; the filter is live, so Enter has nothing to apply).
//   2. Jql (a query carrying an operator) → mirrors into cfg.JqlQuery AND the dashboard
//      editor buffer (the applyQueryToPaneView shared-core lock-step), and does NOT leak
//      into the row filter (GridSearchFiltersRows is false for it — the regression that
//      would blank the grid right after a successful search).
//   3. TicketKey (a bare key for the backend) → narrows the rows as it is typed AND, on
//      Enter, selects the already-loaded row in the pane (SpreadsheetState::ActiveIssueId) —
//      the no-network jump.
//   4. TitleSearch goes through the shared matcher (docs/plans/input-ux-w2-one-matcher.md): the
//      words match in any order and any case, and when no row holds them as written the titles
//      that hold their letters in order are shown instead.
//   5. The line under the box (docs/plans/input-ux-w3-filter-without-jql.md S3): a query with an
//      unbalanced parenthesis is explained under the box and Enter leaves the view's query alone
//      (registered in the TolerantParse group); a query the tracker refuses has the tracker's text
//      under the box, an edit clears it, and the refusal stays under the pane it was applied in
//      after focus moves to another pane. The refusal is scripted on the live fake client
//      (FakeTrackerClient::SetFetchIssuesError, a non-transient InvalidRequest).
//
// HOW IT REACHES PRODUCTION — there is no standalone widget to instantiate; instead it
// drives the LIVE box the booted app already renders, observing the result through the live
// UiDrawSession singleton `g_ui` (the same idiom as grid_pane_windows.test.cpp). The engine
// types into the production InputText and presses Enter; the production
// ImGuiInputTextFlags_EnterReturnsTrue commit latches PaneDeferredActionKind::GridSearchCommit,
// which drawGridPaneWindows drains after the pane loop into applyGridSearchEnter → the
// classified branch. No mock of the classifier.
//
// Fixture-gated like every data-dependent bucket-E test: the deterministic Jira backend
// (SMATCHET_TEST_JIRA_BACKEND_FIXTURE → SMAT-1/SMAT-2) gives a loaded focused pane; without
// it the tests SKIP.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "FakeTrackerClient.h"                 // SetFetchIssuesError: the tracker refuses the next fetch
#include "GridPane.h"                          // GridPane, CachedTicket, gridSearchBuf, gridState
#include "ITrackerBackend.h"
#include "RecentSelections.h"       // the recent-queries list, inside a test scope
#include "SmatchetAutocompleteUi.h" // TrackerQueryAcp_TickPaneUserSearch
#include "SmatchetGridUiSupport.h"  // GridSearchFiltersRows
#include "SmatchetLocalization.h"   // the close-matches line, in the test's language
#include "SmatchetUiSession.h"      // UiDrawSession, focusedPane(), cfg
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/SmatchetInlineError.h" // InlineErrorTextForTests: the line under the box
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetToast.h"
#include "two_tracker_panes.h" // a GitHub pane beside the Jira one

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#include "imgui_te_internal.h" // ImGuiTestInputs: the second press of a double click

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

// Pump the test engine up to maxFrames, returning true as soon as pred() holds (false on timeout)
// — the bucket-E idiom for waiting on async UI / session state without a fixed sleep.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// True when an ImGui window named `title` exists and is being drawn this frame (submitted + active).
bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// True when the deterministic Jira backend fixture is injected (SMATCHET_TEST_JIRA_BACKEND_FIXTURE).
// Gates the suite so CI's fixture-less `--all` lane skip-passes these tests instead of failing.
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

// True once the focused pane's rendered snapshot carries `key`. The ticket-jump
// only takes its no-network in-grid branch (SetActiveIssue) when the row is
// already loaded; gate on this so Enter never falls through to OpenUrl (which
// would try to launch a browser in the headless harness).
bool FocusedSnapshotHasKey(const std::string& key) {
    const std::shared_ptr<const std::vector<CachedTicket>>& rows = g_ui.focusedPane().ticketsSnapshot;
    if (!rows) {
        return false;
    }
    for (const CachedTicket& ticket : *rows) {
        if (ticket.id == key) {
            return true;
        }
    }
    return false;
}

const char* kPrimaryWindow = "Smatchet - Active Project";

// Sync the deterministic backend, bring the primary grid pane live + focused so the
// focused pane resolves to a real loaded pane ("main"). Returns false (after a
// logged skip/check) when the backend never settled.
bool BootSyncFocusPrimary(ImGuiTestContext* ctx, AppController* app) {
    app->SyncWithBackend();
    const bool syncDone = YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); });
    IM_CHECK_NO_RET(syncDone);
    // Past the fixture gate the deterministic backend MUST yield rows — a completed-but-empty
    // sync is a real failure, not a silent skip. Hard-assert it (mirroring
    // grid_pane_windows.test.cpp:85) so the tests can't pass green while exercising nothing.
    const bool haveTickets = syncDone && !app->GetActiveTickets().empty();
    IM_CHECK_NO_RET(haveTickets);
    if (!haveTickets) {
        return false;
    }
    const bool primaryLive = YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        return WindowIsLive(kPrimaryWindow);
    });
    IM_CHECK_NO_RET(primaryLive);
    IM_CHECK_NO_RET(g_ui.gridPanesLoaded); // a live primary should imply panes loaded — fail loudly if not
    return primaryLive && g_ui.gridPanesLoaded;
}

// Replace the focused pane's search box with `text`, leaving its input active. The buffer is
// per-pane session state that persists across sibling tests, so it is zeroed first (directly:
// the production "Clear" button only exists while the box is non-empty).
void SetGridSearch(ImGuiTestContext* ctx, const char* text) {
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    ctx->SetRef(kPrimaryWindow);
    ctx->ItemInput("##GridFilter");
    ctx->KeyChars(text);
    ctx->Yield();
    ctx->Yield();
}

// Shared per-variant preamble: fixture gate, app gate, sync/focus.
// Returns the booted app, or nullptr after a logged skip/check (caller returns).
AppController* PrepareGridSearch(ImGuiTestContext* ctx) {
    if (!FixtureEnvSet()) {
        ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
        return nullptr;
    }
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
        return nullptr;
    }
    if (!BootSyncFocusPrimary(ctx, app)) {
        return nullptr;
    }
    // The search box lives in the pane header, which the live primary pane draws every frame.
    // "##GridFilter" is a window-relative id: without the ref it resolves at the root of the
    // id stack, where no such item exists, so the probe below could never succeed.
    ctx->SetRef(kPrimaryWindow);
    const bool boxLive = YieldUntil(ctx, [ctx] { return ctx->ItemExists("##GridFilter"); });
    IM_CHECK_NO_RET(boxLive);
    if (!boxLive) {
        return nullptr;
    }
    return app;
}

// Case 1/3 — TitleSearch: plain words filter the pane's loaded rows live, and Enter leaves the
// saved view alone.
void RegisterTitleSearchFiltersRows(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "TitleSearch_FiltersLoadedRows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }

        const std::string queryBefore = g_ui.cfg.JqlQuery;
        const char* kQuery = "zqxgrid probe"; // plain words: no operator / colon / key shape → TitleSearch
        SetGridSearch(ctx, kQuery);
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, kQuery); // typed text reached the live box

        // Plain words feed the row filter WITHOUT an Enter — the box filters as you type.
        const bool filters = YieldUntil(ctx, [&] { return GridSearchFiltersRows(g_ui.focusedPane()); });
        IM_CHECK(filters);

        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        // Enter on plain words is a no-op: the text stays put and no view query was rewritten.
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, kQuery);
        IM_CHECK(g_ui.cfg.JqlQuery == queryBefore);

        g_ui.focusedPane().gridSearchBuf[0] = '\0'; // teardown: leave the box clean for siblings
    };
}

// Case 2/3 — Jql: an operator-bearing query + Enter must replace the pane view's query,
// mirrored into both cfg.JqlQuery and the dashboard editor buffer (applyQueryToPaneView) —
// and must NOT be applied as a row filter while it sits in the box.
void RegisterJqlReplacesViewQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Jql_ReplacesPaneViewQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }

        const char* kQuery = "summary ~ zqxgrid"; // '~' marks a structured query → Jql
        SetGridSearch(ctx, kQuery);
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, kQuery);
        // The regression this guards: a query left in the box must never be substring-matched
        // against the rows (it would blank the grid the moment its own Enter refilled it).
        IM_CHECK(!GridSearchFiltersRows(g_ui.focusedPane()));

        // Reset both observed sinks to a non-matching state BEFORE Enter so neither assertion
        // can pass vacuously on a same-process suite re-run (symmetric with the sibling tests,
        // which zero their observed field first) — only the production apply can restore kQuery.
        g_ui.cfg.JqlQuery.clear();
        g_ui.viewJqlEditor.buf.clear();

        ctx->KeyPress(ImGuiKey_Enter);
        // applyQueryToPaneView (Ok path) mirrors the query into BOTH cfg.JqlQuery and the
        // dashboard editor buffer — assert both so the apply can't pass on a partial write.
        const bool appliedToCfg = YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; });
        IM_CHECK(appliedToCfg);                                  // Jql Enter replaced the pane view's query
        IM_CHECK_STR_EQ(g_ui.viewJqlEditor.buf.c_str(), kQuery); // shared-core lock-step with the dashboard editor

        g_ui.focusedPane().gridSearchBuf[0] = '\0';
    };
}

// Case 3/3 — TicketKey: a bare backend key + Enter must select the already-loaded row in the
// focused pane (gridState.ActiveIssueId) — the no-network in-grid jump.
void RegisterTicketKeyJumpsToLoadedRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "TicketKey_JumpsToLoadedRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }

        const std::string kKey = "SMAT-1"; // a deterministic-fixture Jira key → TicketKey
        const bool rowLoaded = YieldUntil(ctx, [&] { return FocusedSnapshotHasKey(kKey); });
        IM_CHECK_NO_RET(rowLoaded); // require the loaded-row branch (no OpenUrl in the harness)
        if (!rowLoaded) {
            return;
        }
        g_ui.focusedPane().gridState.ActiveIssueId.clear(); // pre-condition: nothing selected

        SetGridSearch(ctx, kKey.c_str());
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, kKey.c_str());
        // A key narrows the rows as it is typed (the box's pre-existing behaviour) AND jumps
        // on Enter — both, unlike a structured query, which never reaches the row filter.
        IM_CHECK(GridSearchFiltersRows(g_ui.focusedPane()));

        ctx->KeyPress(ImGuiKey_Enter);
        const bool jumped = YieldUntil(ctx, [&] { return g_ui.focusedPane().gridState.ActiveIssueId == kKey; });
        IM_CHECK(jumped); // TicketKey Enter selected the loaded row in the focused pane

        g_ui.focusedPane().gridSearchBuf[0] = '\0';
    };
}

// The ids of the focused pane's visible rows, in grid order.
std::vector<std::string> FocusedVisibleKeys() {
    std::vector<std::string> keys;
    const GridPane& pane = g_ui.focusedPane();
    const std::shared_ptr<const std::vector<CachedTicket>>& rows = pane.ticketsSnapshot;
    if (!rows) {
        return keys;
    }
    for (const size_t idx : pane.filteredIndices) {
        if (idx < rows->size()) {
            keys.push_back((*rows)[idx].id);
        }
    }
    return keys;
}

// Replace the text of the (possibly still active) search box with `text`: select all, then type. An
// active InputText keeps its own copy of the text, so zeroing gridSearchBuf behind it would not clear it.
void ReplaceGridSearch(ImGuiTestContext* ctx, const char* text, const char* window = kPrimaryWindow) {
    ctx->SetRef(window);
    ctx->ItemInput("##GridFilter");
    ctx->KeyCharsReplace(text);
    ctx->Yield();
    ctx->Yield();
}

// True once the focused pane shows exactly `want` (grid order ignored).
bool VisibleKeysAre(std::vector<std::string> want) {
    std::vector<std::string> got = FocusedVisibleKeys();
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    return got == want;
}

// Case 4 — the shared matcher behind the title search. The fixture's titles are
// "First deterministic issue" (SMAT-1) and "Second deterministic issue" (SMAT-2).
void RegisterTitleSearchUsesTheSharedMatcher(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "TitleSearch_WordsAnyOrderCaseFoldedLettersInOrder");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        const bool loaded = YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); });
        IM_CHECK_NO_RET(loaded); // both fixture rows show with an empty box
        if (!loaded) {
            return;
        }

        // Words in any order, any case: only SMAT-1's title holds both.
        ReplaceGridSearch(ctx, "ISSUE first");
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, "ISSUE first");
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1"}); }));

        // One word both titles hold.
        ReplaceGridSearch(ctx, "Deterministic");
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); }));

        // No row holds "scnd" or "dtrm" as written: the titles with those letters in order are shown.
        ReplaceGridSearch(ctx, "scnd dtrm");
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-2"}); }));

        // Neither as written nor in order: nothing.
        ReplaceGridSearch(ctx, "zqxgrid");
        IM_CHECK_STR_EQ(g_ui.focusedPane().gridSearchBuf, "zqxgrid"); // the box was replaced, not appended to
        IM_CHECK(YieldUntil(ctx, [] { return FocusedVisibleKeys().empty(); }));

        ReplaceGridSearch(ctx, ""); // teardown: leave the box clean for siblings
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); }));
    };
}

// Case 5 — a query that cannot be sent: the reason is under the box while it is typed, and Enter leaves the
// view's query alone (no toast: the line already says why).
void RegisterUnbalancedQueryExplainedEnterKeepsViewQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "GridSearch_UnbalancedQueryExplained_EnterKeepsViewQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        smatchet::ui::ResetInlineErrorForTests();
        const char* kQuery = "(status = Open";
        ReplaceGridSearch(ctx, kQuery);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery);
        const bool explained = YieldUntil(ctx, [] {
            const TrackerParseExplain::ParseMessage& typed = g_ui.focusedPane().gridSearchTyped;
            return typed.Id == TrackerParseExplain::ParseMessageId::QueryUnbalancedOpen &&
                   smatchet::ui::InlineErrorTextForTests() == TrackerParseExplain::DescribeParseMessage(typed);
        });
        IM_CHECK_NO_RET(explained);

        // A sentinel only the production apply could overwrite: Enter must leave it in place.
        const std::string queryBefore = g_ui.cfg.JqlQuery;
        g_ui.cfg.JqlQuery = "zqx-sentinel-query";
        ctx->KeyPress(ImGuiKey_Enter);
        for (int i = 0; i < 5; ++i) {
            ctx->Yield();
        }
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "zqx-sentinel-query");
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery); // the text stays, to be fixed
        g_ui.cfg.JqlQuery = queryBefore;

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        smatchet::ui::ResetInlineErrorForTests();
    };
}

const char* kRefusalReason = "Field 'zqxrefused' does not exist or you do not have permission to view it.";

// Scripts the next fetches of `app`'s focused backend to fail as Jira refuses a query. Returns the client so the
// caller can restore it, or null (after a failed check) when the backend is not the fixture's fake.
smatchet_tests::FakeTrackerClient* ScriptRefusal(AppController* app, std::shared_ptr<ITrackerBackend>& hold) {
    hold = app->BackendShared();
    auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(hold.get());
    IM_CHECK_NO_RET(fake != nullptr);
    if (fake != nullptr) {
        fake->SetFetchIssuesError(TrackerErrorInvalidRequest(kRefusalReason, 400));
    }
    return fake;
}

// Serves `rows` again (the fixture's own rows) and re-syncs, so sibling tests start from a loaded grid.
void RestoreFetches(ImGuiTestContext* ctx, AppController* app, smatchet_tests::FakeTrackerClient* fake,
                    const std::vector<CachedTicket>& rows) {
    fake->SetFetchIssuesResult(rows, /*fullSyncCompleted=*/true);
    app->SyncWithBackend();
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
}

bool RefusalShownOn(const GridPane& pane) {
    return pane.gridSearchRejection.Id == TrackerParseExplain::ParseMessageId::QueryRejectedByTracker &&
           pane.gridSearchRejection.Arg == kRefusalReason;
}

// Case 6 — the tracker refuses an applied query: its text is under the box, and the next edit clears it.
void RegisterTrackerRefusalShownUnderBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Jql_TrackerRefusalShownUnderBox_EditClearsIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        const std::vector<CachedTicket> rows = app->GetActiveTickets();
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = ScriptRefusal(app, hold);
        if (fake == nullptr) {
            return;
        }
        smatchet::ui::ResetInlineErrorForTests();
        const char* kQuery = "summary ~ zqxrefused";
        ReplaceGridSearch(ctx, kQuery);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; })); // the apply went through
        const bool refused = YieldUntil(ctx, [] { return RefusalShownOn(g_ui.focusedPane()); }, 1200);
        IM_CHECK_NO_RET(refused);
        if (refused) {
            const std::string expected =
                TrackerParseExplain::DescribeParseMessage(g_ui.focusedPane().gridSearchRejection);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return smatchet::ui::InlineErrorTextForTests() == expected; }));
            IM_CHECK_NO_RET(expected.find(kRefusalReason) != std::string::npos); // the tracker's own words
        }

        // The answer was about the text that was there: an edit drops it (Enter left the box, so click back in).
        ReplaceGridSearch(ctx, "summary ~ zqxrefused2");
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "summary ~ zqxrefused2");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.focusedPane().gridSearchRejection.IsError(); }));

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        RestoreFetches(ctx, app, fake, rows);
        smatchet::ui::ResetInlineErrorForTests();
    };
}

// Case 7 — the refusal belongs to the pane it was applied in: it is read from that pane's own sync stats, keeps
// showing under that pane's box after focus moves to a second pane, and never shows under the second pane's.
void RegisterTrackerRefusalStaysOnItsPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Jql_TrackerRefusalStaysOnItsPane_WhenUnfocused");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        IM_CHECK_NO_RET(g_ui.gridPanes.size() == 1);
        if (g_ui.gridPanes.size() != 1) {
            return;
        }
        const std::string primaryId = g_ui.gridPanes.front().id;
        const std::vector<CachedTicket> rows = app->GetActiveTickets();
        std::shared_ptr<ITrackerBackend> hold; // the primary pane's client; the second pane gets a fresh one
        smatchet_tests::FakeTrackerClient* fake = ScriptRefusal(app, hold);
        if (fake == nullptr) {
            return;
        }

        // A second pane beside the primary, so both headers draw in the same frame. The first-run Whisper banner
        // would float over the header row and take the "+" click.
        g_ui.cfg.WhisperSetupCompleted = true;
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("+##PaneAdd");
        const bool paneAdded = YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2; }) &&
                               YieldUntil(ctx, [] { return !g_ui.gridPanes[1].cachedWindowName.empty(); });
        IM_CHECK_NO_RET(paneAdded);
        if (!paneAdded) {
            RestoreFetches(ctx, app, fake, rows);
            return;
        }
        const std::string paneTwoId = g_ui.gridPanes[1].id;
        const std::string paneTwoRef = std::string("//") + g_ui.gridPanes[1].cachedWindowName;
        ctx->DockInto(paneTwoRef.c_str(), (std::string("//") + kPrimaryWindow).c_str(), ImGuiDir_Right);
        const bool bothVisible =
            YieldUntil(ctx, [&] { return WindowIsLive(kPrimaryWindow) && WindowIsLive(paneTwoRef.c_str() + 2); });
        IM_CHECK_NO_RET(bothVisible);

        if (bothVisible) {
            smatchet::ui::ResetInlineErrorForTests();
            const char* kQuery = "summary ~ zqxrefused";
            ReplaceGridSearch(ctx, kQuery); // the click moves focus to the primary pane
            ctx->KeyPress(ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; }));
            // Focus moves to the second pane before the answer is read.
            ctx->WindowFocus(paneTwoRef.c_str());
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.focusedPaneId == paneTwoId; }));
            const bool refused = YieldUntil(
                ctx,
                [&] {
                    const GridPane* primary = FindGridPaneById(g_ui.gridPanes, primaryId);
                    return primary != nullptr && RefusalShownOn(*primary);
                },
                1200);
            IM_CHECK_NO_RET(refused);
            if (refused) {
                const GridPane* primary = FindGridPaneById(g_ui.gridPanes, primaryId);
                const std::string expected = TrackerParseExplain::DescribeParseMessage(primary->gridSearchRejection);
                IM_CHECK_NO_RET(g_ui.focusedPaneId == paneTwoId); // read while the primary pane is not the focused one
                IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return smatchet::ui::InlineErrorTextForTests() == expected; }));
            }
            const GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId);
            IM_CHECK_NO_RET(paneTwo != nullptr && !paneTwo->gridSearchRejection.IsError() &&
                            !paneTwo->gridSearchRejectWatch.Armed);
        }

        // Teardown: close the second pane, empty the primary box, serve the fixture rows again.
        if (GridPane* paneTwo = FindGridPaneById(g_ui.gridPanes, paneTwoId)) {
            paneTwo->open = false;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; }));
        if (GridPane* primary = FindGridPaneById(g_ui.gridPanes, primaryId)) {
            primary->gridSearchBuf[0] = '\0';
        }
        RestoreFetches(ctx, app, fake, rows);
        smatchet::ui::ResetInlineErrorForTests();
    };
}

} // namespace

// The box's suggestion list is drawn this frame (its popup recorded a rectangle).
bool GridSearchListShowing() {
    const JqlEditorState& acp = g_ui.gridSearchAcp;
    return acp.jqlAcpPopupMax.y > acp.jqlAcpPopupMin.y;
}

bool GridSearchBoxActive() {
    const GridPane& pane = g_ui.focusedPane();
    return pane.gridSearchInputId != 0 && ImGui::GetActiveID() == pane.gridSearchInputId;
}

bool PaneCatalogHasStatus(const AppController* app) {
    const std::shared_ptr<const std::vector<TrackerField>> fields = app->GetPaneAvailableFields(g_ui.focusedPane().id);
    return fields &&
           std::any_of(fields->begin(), fields->end(), [](const TrackerField& f) { return f.Id == "status"; });
}

// Gives the fixture's backend a field catalog holding `status` (the fixture's own is empty) and reloads it, so the
// Jira suggestion engine has a field to offer. Returns the client to restore, or null after a failed check.
smatchet_tests::FakeTrackerClient* SeedStatusField(ImGuiTestContext* ctx, AppController* app,
                                                   std::shared_ptr<ITrackerBackend>& hold) {
    hold = app->BackendShared();
    auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(hold.get());
    IM_CHECK_NO_RET(fake != nullptr);
    if (fake == nullptr) {
        return nullptr;
    }
    TrackerFieldCatalogResult catalog;
    TrackerField status;
    status.Id = "status";
    status.Name = "Status";
    status.Family = TrackerFieldFamily::Status;
    catalog.Fields.push_back(status);
    fake->SetFieldCatalogResult(catalog);
    YieldUntil(ctx, [] { return !g_ui.fieldCatalogLoading; });
    g_ui.triggerCatalogRefetch = true;
    const bool loaded = YieldUntil(ctx, [app] { return PaneCatalogHasStatus(app); }, 600);
    IM_CHECK_NO_RET(loaded);
    if (!loaded) {
        fake->SetFieldCatalogResult(TrackerFieldCatalogResult()); // never leave the seeded catalog for siblings
        return nullptr;
    }
    return fake;
}

// Puts the fixture's empty catalog back, so sibling tests see the catalog they were written against.
void RestoreEmptyCatalog(ImGuiTestContext* ctx, AppController* app, smatchet_tests::FakeTrackerClient* fake) {
    fake->SetFieldCatalogResult(TrackerFieldCatalogResult());
    YieldUntil(ctx, [] { return !g_ui.fieldCatalogLoading; });
    g_ui.triggerCatalogRefetch = true;
    IM_CHECK_NO_RET(YieldUntil(ctx, [app] { return !PaneCatalogHasStatus(app); }, 600));
}

// Case 8 — a field prefix offers the field, and a bare Enter still runs the box as typed: no row is highlighted
// until Down, so "sta" + Enter filters titles. Down + Enter takes the row and keeps the caret in this box.
void RegisterFieldPrefixOffersFieldEnterFiltersTitles(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_FieldPrefixOffersField_EnterStillFiltersTitles");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = SeedStatusField(ctx, app, hold);
        if (fake == nullptr) {
            return;
        }
        const std::string queryBefore = g_ui.cfg.JqlQuery;
        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); })); // the engine offers a row
        IM_CHECK_NO_RET(g_ui.gridSearchAcpPaneId == g_ui.focusedPane().id);
        IM_CHECK_NO_RET(g_ui.gridSearchAcp.jqlAcpListSelected == -1); // nothing highlighted yet

        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "sta"); // no row was taken
        IM_CHECK_NO_RET(g_ui.cfg.JqlQuery == queryBefore);               // and no query was applied
        IM_CHECK_NO_RET(GridSearchFiltersRows(g_ui.focusedPane()));      // the title filter runs

        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_Enter);
        const bool taken =
            YieldUntil(ctx, [] { return std::string(g_ui.focusedPane().gridSearchBuf).compare(0, 6, "status") == 0; });
        IM_CHECK_NO_RET(taken);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchBoxActive(); })); // the caret came back to this box
        IM_CHECK_NO_RET(g_ui.cfg.JqlQuery == queryBefore); // a field row fills the box, it applies nothing

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        RestoreEmptyCatalog(ctx, app, fake);
    };
}

// Tab takes the highlighted suggestion and nothing when no row is highlighted.
void RegisterTabTakesHighlightedSuggestion(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_TabTakesOnlyAHighlightedRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = SeedStatusField(ctx, app, hold);
        if (fake == nullptr) {
            return;
        }
        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "sta");

        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_Tab);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [] { return std::string(g_ui.focusedPane().gridSearchBuf).compare(0, 6, "status") == 0; }));

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        RestoreEmptyCatalog(ctx, app, fake);
    };
}

// What Ctrl+Tab does while a suggestion is highlighted.
void RegisterCtrlTabOnHighlightedSuggestion(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_CtrlTabOnHighlightedRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = SeedStatusField(ctx, app, hold);
        if (fake == nullptr) {
            return;
        }
        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Tab);
        ctx->Yield(5); // a fixed wait, so "the row was not taken" can be asserted the same way
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "sta");
        IM_CHECK_NO_RET(g_ui.gridSearchAcp.jqlAcpListSelected == 0); // Down arrived; Ctrl+Tab took nothing

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        RestoreEmptyCatalog(ctx, app, fake);
    };
}

// Case 9 — Esc while the list shows closes it and keeps the text and the caret; a second Esc clears the box.
void RegisterEscClosesListThenClears(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_EscClosesListKeepsText_SecondEscClears");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = SeedStatusField(ctx, app, hold);
        if (fake == nullptr) {
            return;
        }
        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GridSearchListShowing(); }));
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "sta");
        IM_CHECK_NO_RET(GridSearchBoxActive());

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPane().gridSearchBuf[0] == '\0'; }));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GridSearchBoxActive(); }));

        g_ui.focusedPane().gridSearchBuf[0] = '\0'; // teardown
        RestoreEmptyCatalog(ctx, app, fake);
    };
}

// Case 10 — an applied query joins the tracker's recent queries; the empty box lists it, and Down + Enter applies
// it again. Runs inside a recents test scope, so the user's own list is never read or written.
void RegisterEmptyBoxListsRecentQueries(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_EmptyBoxListsRecentQueries_DownEnterApplies");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        smatchet::recents::BeginSharedTestScope();
        const char* kQuery = "summary ~ zqxrecent";
        ReplaceGridSearch(ctx, kQuery);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; }));
        const std::string scope = smatchet::recents::MakeScopeKey(app->PaneCacheBackendKey(g_ui.focusedPane().id),
                                                                  smatchet::recents::kQueryScopeFieldId);
        const std::vector<std::string> recent = smatchet::recents::SharedGet(scope);
        IM_CHECK_NO_RET(!recent.empty() && recent.front() == kQuery); // recorded as typed

        ReplaceGridSearch(ctx, ""); // an empty box with the caret lists the recent queries
        const bool listed = YieldUntil(ctx, [&] {
            const std::vector<QuerySuggestion>& rows = g_ui.gridSearchRecentsBuild.Items;
            return GridSearchListShowing() && !rows.empty() && rows.front().Insert == kQuery &&
                   rows.front().CommitOnPick;
        });
        IM_CHECK_NO_RET(listed);

        g_ui.cfg.JqlQuery.clear(); // only the pick can put the query back
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; }));
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery);

        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        smatchet::recents::EndSharedTestScope();
    };
}

// The centre of row `label` in the drawn suggestion list. Fails the test and returns false when the row is not there.
bool SuggestionRowCentre(ImGuiTestContext* ctx, const char* label, ImVec2& centre) {
    const ImGuiWindow* list = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->WasActive && std::strstr(w->Name, "##TrackerQueryAcpScroll") != nullptr) {
            list = w;
        }
    }
    IM_CHECK_RETV(list != nullptr, false);
    const ImGuiTestItemInfo row = ctx->ItemInfo(ImHashStr(label, 0, list->ID), ImGuiTestOpFlags_NoError);
    IM_CHECK_RETV(row.ID != 0, false);
    centre = row.RectClipped.GetCenter();
    return true;
}

// Case 11 — a mouse click on a row of the list picks it, as Enter does: a recent query is applied, a suggestion is
// inserted and the caret comes back. The press ends the box's edit in the same frame, before the list is drawn.
void RegisterClickPicksRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_ClickPicksRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        smatchet::recents::BeginSharedTestScope();
        const char* kQuery = "summary ~ zqxclicked";
        const std::string scope = smatchet::recents::MakeScopeKey(app->PaneCacheBackendKey(g_ui.focusedPane().id),
                                                                  smatchet::recents::kQueryScopeFieldId);
        smatchet::recents::RecordAndPersist(scope, kQuery); // saving is off inside the test scope
        ReplaceGridSearch(ctx, "x"); // the box leaves any earlier edit, so its next activation reads the recents again
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !GridSearchBoxActive(); }));
        ReplaceGridSearch(ctx, "");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        g_ui.cfg.JqlQuery.clear(); // only the pick can put a query there
        ImVec2 at;
        if (SuggestionRowCentre(ctx, kQuery, at)) {
            // Something raised the grid's window over the list: the list comes back on top, or the click misses it.
            ImGuiWindow* const grid = ImGui::FindWindowByName(kPrimaryWindow);
            IM_CHECK(grid != nullptr);
            ImGui::BringWindowToDisplayFront(grid->RootWindowDockTree);
            ctx->Yield(2);
            ctx->MouseMoveToPos(at);
            ctx->MouseClick(ImGuiMouseButton_Left);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; }));
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery);
        }
        ReplaceGridSearch(ctx, "");
        smatchet::recents::EndSharedTestScope();

        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = SeedStatusField(ctx, app, hold);
        if (fake == nullptr) {
            return;
        }
        ReplaceGridSearch(ctx, "sta");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
        if (SuggestionRowCentre(ctx, "Status (status)", at)) {
            ctx->MouseMoveToPos(at);
            ctx->MouseDown(ImGuiMouseButton_Left);
            for (int step = 1; step <= 8; ++step) { // a hand that moves a little before it lets go
                ctx->MouseMoveToPos(ImVec2(at.x + static_cast<float>(step), at.y));
                ctx->Yield();
            }
            ctx->MouseUp(ImGuiMouseButton_Left);
            IM_CHECK_NO_RET(
                YieldUntil(ctx, [] { return std::strncmp(g_ui.focusedPane().gridSearchBuf, "status", 6) == 0; }));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchBoxActive(); }));
            const ImGuiInputTextState* edit = ImGui::GetInputTextState(g_ui.focusedPane().gridSearchInputId);
            IM_CHECK_NO_RET(edit != nullptr && !edit->HasSelection());

            // The second press of a double click picks nothing more. "status i" lists IN, IS, IS NOT; once IS is
            // picked the list is IS, IS NOT, so the mouse then rests on IS NOT.
            ReplaceGridSearch(ctx, "status = 1 AND status i");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchListShowing(); }));
            if (SuggestionRowCentre(ctx, "IS", at)) {
                const float doubleClickTime = ImGui::GetIO().MouseDoubleClickTime;
                ImGui::GetIO().MouseDoubleClickTime = 30.0f; // a slow renderer still makes it a double click
                ctx->MouseMoveToPos(at);
                ctx->MouseClick(ImGuiMouseButton_Left);
                // The list is back, still within the double-click time.
                IM_CHECK_NO_RET(YieldUntil(
                    ctx,
                    [] {
                        return GridSearchBoxActive() && GridSearchListShowing() &&
                               std::strcmp(g_ui.focusedPane().gridSearchBuf, "status = 1 AND status IS") == 0;
                    },
                    12));
                // Through the raw input: MouseDown() clears the click time, so it never makes a double click.
                ctx->Inputs->MouseButtonsValue = 1 << ImGuiMouseButton_Left;
                ctx->Yield();
                IM_CHECK_EQ_NO_RET(ImGui::GetMouseClickedCount(ImGuiMouseButton_Left), 2);
                ctx->Yield();
                ctx->Inputs->MouseButtonsValue = 0;
                ctx->Yield(2);
                ImGui::GetIO().MouseDoubleClickTime = doubleClickTime;
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GridSearchBoxActive(); }));
                IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "status = 1 AND status IS");
            }
        }
        ReplaceGridSearch(ctx, ""); // teardown
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        RestoreEmptyCatalog(ctx, app, fake);
    };
}

// A query field with the shared suggestion callback and one row, for the key rules of a list closed with Esc (#3231).
struct EscListHarness {
    bool Shown = false;
    JqlEditorState Editor;
    std::vector<TrackerField> Fields;
    std::vector<TrackerUser> Users;
    QuerySuggestBuild Rows;
    QuerySuggestBuild Preset;
    QuerySuggestMeta Meta;
} g_escList;

void DrawEscListHarness(ImGuiTestContext*) {
    if (!g_escList.Shown) {
        return;
    }
    TrackerQueryAcpCallbackUserData cb;
    cb.session = &g_ui;
    cb.editor = &g_escList.Editor;
    cb.fields = &g_escList.Fields;
    cb.users = &g_escList.Users;
    cb.suggestBuild = &g_escList.Rows;
    cb.meta = &g_escList.Meta;
    cb.runEngine = false;
    cb.presetBuild = &g_escList.Preset;
    if (ImGui::Begin("SmatchetTest::EscList", nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        SmatchetInput::GrowingText("##q", g_escList.Editor.buf,
                                   ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackHistory,
                                   &TrackerQueryAcp_InputTextCallback, &cb);
    }
    ImGui::End();
}

// Esc closes the list; Enter afterwards applies the query as typed and never takes the row that was highlighted.
void RegisterEscDropsTheHighlightedRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_EnterAfterEscTakesNoHiddenRow");
    t->GuiFunc = DrawEscListHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_escList = EscListHarness();
        QuerySuggestion row;
        row.Insert = "status";
        row.Label = "status";
        g_escList.Preset.Items.push_back(row);
        g_escList.Shown = true;
        ctx->Yield(2);
        ctx->SetRef("SmatchetTest::EscList");
        ctx->ItemClick("##q");
        ctx->KeyChars("sta");
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield();
        IM_CHECK_NO_RET(g_escList.Editor.jqlAcpListSelected == 0);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
        IM_CHECK_NO_RET(g_escList.Editor.jqlAcpListDismissed);
        ctx->ItemClick("##q");
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("x");
        g_escList.Editor.jqlWantsApplyFromEnter = false;
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_escList.Editor.jqlAcpApplyReplace);
        IM_CHECK_NO_RET(g_escList.Editor.buf.find("status") == std::string::npos);
        IM_CHECK_NO_RET(g_escList.Editor.jqlWantsApplyFromEnter);
        g_escList.Shown = false;
        ctx->Yield();
    };
}

// Case 12 — the close-matches hint: the line under the box says so only while the rows shown came from the
// letters-in-order fallback, not for words a title holds as typed, and not when the fallback found nothing either.
void RegisterCloseMatchesHint(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "TitleSearch_CloseMatchesHintOnlyWhenFallbackMatched");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        const bool loaded = YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); });
        IM_CHECK_NO_RET(loaded);
        if (!loaded) {
            return;
        }
        smatchet::ui::ResetInlineErrorForTests();
        const auto hintShown = [] { return smatchet::ui::InlineErrorKindForTests() == "hint"; };

        // A word both titles hold as typed: no hint.
        ReplaceGridSearch(ctx, "deterministic");
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); }));
        IM_CHECK(!g_ui.focusedPane().gridFilterCloseMatches); // the flag is the assertion; nothing was drawn yet

        // Only the letters in order match: SMAT-2 shows, and the line says these are close matches.
        ReplaceGridSearch(ctx, "scnd dtrm");
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-2"}); }));
        IM_CHECK(g_ui.focusedPane().gridFilterCloseMatches);
        IM_CHECK(YieldUntil(ctx, hintShown));
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(),
                        SmatchetLocalization::T("gridsearch.close_matches",
                                                "No title has every word as typed: showing close matches"));

        // Clearing the box takes the hint with it.
        ReplaceGridSearch(ctx, "");
        IM_CHECK(YieldUntil(ctx, [&] { return !hintShown(); }));
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); }));

        // Nothing matches either way: no rows, and no hint about close matches.
        ReplaceGridSearch(ctx, "zqxgrid");
        IM_CHECK(YieldUntil(ctx, [] { return FocusedVisibleKeys().empty(); }));
        IM_CHECK(!g_ui.focusedPane().gridFilterCloseMatches);
        IM_CHECK(YieldUntil(ctx, [&] { return !hintShown(); }));

        ReplaceGridSearch(ctx, ""); // teardown: leave the box clean for siblings
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        IM_CHECK(YieldUntil(ctx, [] { return VisibleKeysAre({"SMAT-1", "SMAT-2"}); }));
        IM_CHECK(!g_ui.focusedPane().gridFilterCloseMatches);
    };
}

// A GitHub pane says before Enter which part of a query its translator will ignore; the same text on a Jira pane has
// nothing ignored. So the box validates against its own pane's tracker, not a fixed one.
void RegisterGitHubPaneNamesIgnoredClauses(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "GitHubPane_NamesTheClausesItIgnores");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        using TrackerParseExplain::ParseMessageId;
        const char* kQuery = "status = open OR labels = bug";
        ReplaceGridSearch(ctx, kQuery);
        ctx->Yield(5);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery);
        IM_CHECK_NO_RET(g_ui.focusedPane().gridSearchTyped.Id != ParseMessageId::QueryClausesDropped);
        ReplaceGridSearch(ctx, "");
        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        ctx->KeyPress(ImGuiKey_Escape);

        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            smatchet::ui::ResetInlineErrorForTests();
            ReplaceGridSearch(ctx, kQuery, (std::string("//") + gitHub.WindowName()).c_str());
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, kQuery);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] {
                const TrackerParseExplain::ParseMessage& typed = g_ui.focusedPane().gridSearchTyped;
                return typed.Id == ParseMessageId::QueryClausesDropped &&
                       smatchet::ui::InlineErrorTextForTests() == TrackerParseExplain::DescribeParseMessage(typed);
            }));
            ctx->KeyPress(ImGuiKey_Escape);
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        smatchet::ui::ResetInlineErrorForTests();
    };
}

// On a GitHub pane Enter puts the query into that pane's view, and the empty box lists it as recent under GitHub's
// own key: the Jira pane's box does not offer it.
void RegisterGitHubPaneEnterAppliesAndRecents(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "GitHubPane_EnterAppliesAndEmptyBoxListsIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        const char* kQuery = "is:closed label:zqxrecent";
        const auto recentOf = [app](const std::string& paneId) {
            return smatchet::recents::SharedGet(smatchet::recents::MakeScopeKey(app->PaneCacheBackendKey(paneId),
                                                                                smatchet::recents::kQueryScopeFieldId));
        };
        const std::string jiraPane = g_ui.focusedPaneId;
        const std::string jiraQuery = g_ui.cfg.JqlQuery;
        smatchet::recents::BeginSharedTestScope();
        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            const std::string window = std::string("//") + gitHub.WindowName();
            ReplaceGridSearch(ctx, kQuery, window.c_str());
            ctx->KeyPress(ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == kQuery; }));
            IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.TrackerType.c_str(), "GitHub");
            const std::vector<std::string> recent = recentOf(gitHub.Id());
            IM_CHECK_NO_RET(!recent.empty() && recent.front() == kQuery);
            IM_CHECK_NO_RET(recentOf(jiraPane).empty());

            ReplaceGridSearch(ctx, "", window.c_str());
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] {
                const std::vector<QuerySuggestion>& rows = g_ui.gridSearchRecentsBuild.Items;
                return GridSearchListShowing() && !rows.empty() && rows.front().Insert == kQuery;
            }));
            ctx->KeyPress(ImGuiKey_Escape);
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        smatchet::recents::EndSharedTestScope();
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), jiraQuery.c_str()); // the Jira view kept its query
    };
}

// User Info's "Add to view query" writes the query of the pane's own tracker, and an issue that tracker cannot name
// leaves the view's query alone: an empty query would list every issue.
void RegisterGitHubPaneUserInfoAddToQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "GitHubPane_UserInfoAddToViewQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareGridSearch(ctx);
        if (app == nullptr) {
            return;
        }
        IM_CHECK(YieldUntil(ctx, [] { return static_cast<bool>(g_ui.onUserInfoAddToQuery); }));
        const std::string jiraQuery = g_ui.cfg.JqlQuery;
        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            const std::string wanted = "key = \"ui-test-owner/ui-test-repo#7\"";
            g_ui.onUserInfoAddToQuery(gitHub.Id(), "ui-test-owner/ui-test-repo#7");
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == wanted; }));

            g_ui.onUserInfoAddToQuery(gitHub.Id(), "ui-test-owner/ui-test-repo@a1b2c3d4"); // a commit row
            ctx->Yield(10);
            IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), wanted.c_str());
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), jiraQuery.c_str()); // the Jira view kept its query
    };
}

// Stands in for AppController in the people search: which pane is focused, and the tracker layer's rule that only the
// focused pane is searched. The worker reads what the UI thread writes, hence the lock.
class FakePaneSearchApp {
  public:
    std::string FocusedCacheBackendKey() const {
        std::lock_guard<std::mutex> lock(Mutex);
        return Focused;
    }
    bool IsTrackerOffline() const { return Offline; }
    Result<std::vector<TrackerUser>, TrackerError> SearchUsersForBackendTyped(const std::string& key,
                                                                              const std::string& query) const {
        using Found = Result<std::vector<TrackerUser>, TrackerError>;
        std::unique_lock<std::mutex> lock(Mutex);
        Asked.push_back(key);
        Cv.wait_for(lock, std::chrono::seconds(10), [this] { return !Hold; });
        if (key != Focused || Refuse) {
            TrackerError refused;
            refused.Kind = TrackerErrorKind::InvalidRequest;
            refused.Detail = "search not sent";
            return Found::Err(refused);
        }
        TrackerUser user;
        user.AccountId = key + ":" + query;
        user.DisplayName = "Ana";
        return Found::Ok({user});
    }
    Result<std::vector<TrackerUser>, TrackerError>
    FetchUsersByAccountIdsForBackendTyped(const std::string& key, const std::vector<std::string>& ids) const {
        Result<std::vector<TrackerUser>, TrackerError> found = SearchUsersForBackendTyped(key, "");
        if (found.has_value() && NoSuchId) {
            found.value().clear();
        } else if (found.has_value()) {
            found.value()[0].AccountId = ids.front();
        }
        return found;
    }
    void Set(const std::string& focused, bool hold, bool refuse = false) {
        std::lock_guard<std::mutex> lock(Mutex);
        Focused = focused;
        Hold = hold;
        Refuse = refuse;
        Cv.notify_all();
    }
    std::vector<std::string> AskedKeys() const {
        std::lock_guard<std::mutex> lock(Mutex);
        return Asked;
    }
    bool Offline = false;              // UI thread only
    std::atomic<bool> NoSuchId{false}; // the id lookup answers with nobody

  private:
    mutable std::mutex Mutex;
    mutable std::condition_variable Cv;
    mutable std::vector<std::string> Asked;
    std::string Focused = "Jira@one";
    bool Hold = false;
    bool Refuse = false;
};

// The people search of a query box asks for the box's own pane. When the focus leaves while the search runs, the
// refusal is not shown as the answer: nothing is sent for the other pane, and the search goes out again on return.
void RegisterUserSearchLatchesItsPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_UserSearchLatchesThePaneItStartedFrom");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakePaneSearchApp app;
        JqlEditorState box; // after `app`: its running search is joined before the app goes
        QuerySuggestMeta meta;
        meta.UserValueToken = true;
        meta.UserSearchPrefix = "ana";
        const auto tick = [&] {
            TrackerQueryAcp_TickPaneUserSearch(app, "Jira@one", box, meta, TrackerQuerySuggestKind::JiraJql);
        };
        app.Set("Jira@one", true);
        tick(); // arms the search
        IM_CHECK(app.AskedKeys().empty());
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return app.AskedKeys().size() == 1;
        }));
        // The user clicks into another pane while the worker runs. The grid box is not ticked without the caret, so
        // nothing on the UI thread sees the focus leave.
        app.Set("Jira@two", false);
        IM_CHECK(box.jqlAcpUserSearchFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        ctx->Yield(5);
        tick(); // the caret is back a frame before the focused pane is
        IM_CHECK(box.jqlAcpAsyncUserError.empty() && box.jqlAcpAsyncUserItems.empty());
        for (int i = 0; i < 30; ++i) {
            tick();
            ctx->Yield();
        }
        IM_CHECK_EQ(static_cast<int>(app.AskedKeys().size()), 1); // held while the other pane has the focus
        IM_CHECK(box.jqlAcpAsyncUserError.empty() && box.jqlAcpAsyncUserItems.empty());

        app.Set("Jira@one", false);
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return !box.jqlAcpAsyncUserItems.empty();
        }));
        const std::vector<std::string> asked = app.AskedKeys();
        IM_CHECK_EQ(static_cast<int>(asked.size()), 2);
        IM_CHECK_STR_EQ(asked[0].c_str(), "Jira@one");
        IM_CHECK_STR_EQ(asked[1].c_str(), "Jira@one");
        IM_CHECK_EQ(static_cast<int>(box.jqlAcpSearchResolvedUsers.size()), 1);
        IM_CHECK_STR_EQ(box.jqlAcpSearchResolvedUsers[0].AccountId.c_str(), "Jira@one:ana");

        // The same, coming back by the pane's tab: the first tick already sees the pane focused.
        app.Set("Jira@one", true);
        meta.UserSearchPrefix = "cat";
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return app.AskedKeys().size() == 3;
        }));
        app.Set("Jira@two", false);
        IM_CHECK(box.jqlAcpUserSearchFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        app.Set("Jira@one", false);
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            IM_CHECK_RETV(box.jqlAcpAsyncUserError.empty(), true);
            return !box.jqlAcpAsyncUserItems.empty();
        }));
        IM_CHECK_EQ(static_cast<int>(app.AskedKeys().size()), 4);

        // A refusal with the pane focused all along is an answer: shown, and not asked again in a loop.
        app.Set("Jira@one", false, true);
        meta.UserSearchPrefix = "bob";
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return !box.jqlAcpAsyncUserError.empty();
        }));
        for (int i = 0; i < 30; ++i) {
            tick();
            ctx->Yield();
        }
        IM_CHECK_EQ(static_cast<int>(app.AskedKeys().size()), 5);
    };
}

// The lookup that names the account ids already in a query asks the box's own pane too. A refusal because the focus
// left does not use up a retry, and the ids are asked for again on return.
void RegisterAccountIdLookupLatchesPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_AccountIdLookupLatchesThePaneItStartedFrom");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakePaneSearchApp app;
        JqlEditorState box; // after `app`: its running lookup is joined before the app goes
        const std::string id = "712020:0a1b2c3d-1111-2222-3333-444455556666";
        box.buf = "assignee = \"" + id + "\"";
        const std::vector<TrackerUser> noCatalog;
        const auto tick = [&] { TrackerQueryAcp_TickPaneAccountIdResolve(app, "Jira@one", noCatalog, box); };

        app.Set("Jira@two", false);
        tick();
        IM_CHECK(!box.jqlIdResolveInFlight); // another pane has the focus: nothing is sent

        app.Set("Jira@one", true);
        tick();
        IM_CHECK(YieldUntil(ctx, [&] { return app.AskedKeys().size() == 1; }));
        app.Set("Jira@two", false); // the user leaves while the worker runs
        IM_CHECK(box.jqlIdResolveFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        for (int i = 0; i < 30; ++i) {
            tick();
            ctx->Yield();
        }
        IM_CHECK_EQ(static_cast<int>(app.AskedKeys().size()), 1);
        IM_CHECK_EQ(box.jqlIdResolveFailures, 0);
        IM_CHECK(box.jqlAcpSearchResolvedUsers.empty());

        app.Set("Jira@one", false);
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return !box.jqlAcpSearchResolvedUsers.empty();
        }));
        const std::vector<std::string> asked = app.AskedKeys();
        IM_CHECK_EQ(static_cast<int>(asked.size()), 2);
        IM_CHECK_STR_EQ(asked[1].c_str(), "Jira@one");
        IM_CHECK_STR_EQ(box.jqlAcpSearchResolvedUsers[0].AccountId.c_str(), id.c_str());

        // A refusal with the pane focused all along is a failure: retried later, not every frame.
        app.Set("Jira@one", false, true);
        box.buf = "assignee = \"712020:9f8e7d6c-1111-2222-3333-444455556666\"";
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return box.jqlIdResolveFailures == 1;
        }));
        IM_CHECK(box.jqlIdResolveRetryAt > 0.0);
        IM_CHECK_EQ(static_cast<int>(app.AskedKeys().size()), 3);

        box.jqlIdResolveFailures = 5; // the last retry
        box.jqlIdResolveRetryAt = 0.0;
        IM_CHECK(YieldUntil(ctx, [&] {
            tick();
            return box.jqlIdResolveFailures == 6;
        }));

        // The same box on another site: an id the first site was given up on is asked there on the next frame.
        const auto tickOn = [&](const char* key) {
            TrackerQueryAcp_TickPaneAccountIdResolve(app, key, noCatalog, box);
        };
        app.Set("Jira@three", true);
        box.jqlIdResolveRetryAt = 0.0;
        tickOn("Jira@three");
        IM_CHECK(box.jqlIdResolveInFlight);
        IM_CHECK(YieldUntil(ctx, [&] { return app.AskedKeys().size() == 5; }));

        // Changed again while that lookup runs: its refusal is not this site's failure, and this one is asked at once.
        app.Set("Jira@four", true);
        tickOn("Jira@four"); // still waiting for the worker
        app.Set("Jira@four", false);
        IM_CHECK(box.jqlIdResolveFuture.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        tickOn("Jira@four");
        IM_CHECK_EQ(box.jqlIdResolveFailures, 0);
        IM_CHECK(box.jqlIdResolveInFlight);
        IM_CHECK(YieldUntil(ctx, [&] {
            tickOn("Jira@four");
            return box.jqlAcpSearchResolvedUsers.size() == 2;
        }));
        const std::vector<std::string> sites = app.AskedKeys();
        IM_CHECK_EQ(static_cast<int>(sites.size()), 6);
        IM_CHECK_STR_EQ(sites[4].c_str(), "Jira@three");
        IM_CHECK_STR_EQ(sites[5].c_str(), "Jira@four");
    };
}

// The lookup of the account ids in a query: a failure is retried later and at last given up, an outage asks nothing and
// starts afresh, and an id the tracker does not know costs one request.
void RegisterAccountIdLookupRetries(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Suggest_AccountIdLookupRetriesThenGivesUp");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakePaneSearchApp app;
        JqlEditorState box; // after `app`: its running lookup is joined before the app goes
        const std::string id = "712020:0a1b2c3d-1111-2222-3333-444455556666";
        box.buf = "assignee = \"" + id + "\"";
        const std::vector<TrackerUser> noCatalog;
        const auto tick = [&] { TrackerQueryAcp_TickPaneAccountIdResolve(app, "Jira@one", noCatalog, box); };
        const auto asked = [&] { return static_cast<int>(app.AskedKeys().size()); };
        const auto tickUntilAnswered = [&](int count) {
            return YieldUntil(ctx, [&] {
                tick();
                return asked() == count && !box.jqlIdResolveInFlight;
            });
        };

        app.Set("Jira@one", false, true);
        const double before = ImGui::GetTime();
        IM_CHECK(tickUntilAnswered(1));
        IM_CHECK_EQ(box.jqlIdResolveFailures, 1);
        IM_CHECK(box.jqlIdResolveRetryAt >= before + 2.0); // not on the next frame
        box.jqlIdResolveRetryAt = before;                  // the wait is over
        IM_CHECK(tickUntilAnswered(2));
        IM_CHECK_EQ(box.jqlIdResolveFailures, 2);

        box.jqlIdResolveFailures = 5; // the last retry
        box.jqlIdResolveRetryAt = before;
        IM_CHECK(tickUntilAnswered(3));
        box.jqlIdResolveRetryAt = before;
        for (int i = 0; i < 5; ++i) {
            tick();
            ctx->Yield();
        }
        IM_CHECK_EQ(asked(), 3); // given up

        app.Set("Jira@one", false);
        app.Offline = true;
        tick();
        IM_CHECK_EQ(asked(), 3);
        IM_CHECK_EQ(box.jqlIdResolveFailures, 0);
        app.Offline = false; // back online: the ids given up on are asked for again
        IM_CHECK(tickUntilAnswered(4));
        IM_CHECK_EQ(static_cast<int>(box.jqlAcpSearchResolvedUsers.size()), 1);
        IM_CHECK_STR_EQ(box.jqlAcpSearchResolvedUsers[0].AccountId.c_str(), id.c_str());

        app.NoSuchId = true;
        const char* unknown = "712020:9f8e7d6c-1111-2222-3333-444455556666";
        box.buf = std::string("assignee = \"") + unknown + "\"";
        IM_CHECK(tickUntilAnswered(5));
        box.buf += " "; // edited: scanned again
        for (int i = 0; i < 5; ++i) {
            tick();
            ctx->Yield();
        }
        IM_CHECK_EQ(asked(), 5);
    };
}

// Clear on a box that only filters rows empties it and touches nothing else: no view query was applied from it.
void RegisterClearOnTitleSearchKeepsViewQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Clear_TitleSearchKeepsViewQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareGridSearch(ctx) == nullptr) {
            return;
        }
        ReplaceGridSearch(ctx, "deterministic");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        // A sentinel that putting any query back, the view's saved one included, would overwrite.
        const std::string queryBefore = g_ui.cfg.JqlQuery;
        g_ui.cfg.JqlQuery = "zqx-sentinel-query";
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("Clear");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "");
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "zqx-sentinel-query");
        g_ui.cfg.JqlQuery = queryBefore;
    };
}

// Types `query` into the box, applies it with Enter and waits until the view runs it.
bool ApplyFromBox(ImGuiTestContext* ctx, const char* query) {
    ReplaceGridSearch(ctx, query);
    ctx->KeyPress(ImGuiKey_Enter);
    return YieldUntil(ctx, [query] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == query; });
}

// Clear and Esc empty the box AND take back the query its Enter applied: the view runs its saved query again and the
// Save / Discard strip goes (INPUT_UX_AUDIT.md #70).
void RegisterClearTakesBackAppliedQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSearch", "Clear_AndEsc_TakeBackTheAppliedQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareGridSearch(ctx) == nullptr) {
            return;
        }
        g_ui.viewsDirty = false; // an unsaved query a sibling test left is not this test's saved query
        g_ui.viewsHasOriginalSnapshot = false;
        const std::string saved = g_ui.cfg.JqlQuery;
        const auto back = [&saved] {
            return !g_ui.viewsDirty && g_ui.cfg.JqlQuery == saved && g_ui.focusedPane().gridSearchBuf[0] == '\0';
        };

        IM_CHECK(ApplyFromBox(ctx, "summary ~ zqxclear"));
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("Clear");
        IM_CHECK(YieldUntil(ctx, back));

        IM_CHECK(ApplyFromBox(ctx, "summary ~ zqxesc"));
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemInput("##GridFilter");
        for (int press = 0; press < 3 && g_ui.focusedPane().gridSearchBuf[0] != '\0'; ++press) {
            ctx->KeyPress(ImGuiKey_Escape); // the first press may only close the suggestion list
            ctx->Yield(2);
        }
        IM_CHECK(YieldUntil(ctx, back));

        // Another apply in between owns the unsaved query: clearing the box leaves it.
        IM_CHECK(ApplyFromBox(ctx, "summary ~ zqxmine"));
        g_ui.focusedPane().gridSearchAppliedQuery = "summary ~ zqxolder";
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("Clear");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "");
        IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "summary ~ zqxmine");
        IM_CHECK_NO_RET(g_ui.viewsDirty);
    };
}

// Registration entry point — called once from SmatchetRegisterAllUiTests (ui_tests_registry.cpp)
// to enroll the grid-search apply-path tests into the engine.
extern "C" void SmatchetRegisterGridSearchApplyTests(ImGuiTestEngine* engine) {
    RegisterAccountIdLookupLatchesPane(engine);
    RegisterAccountIdLookupRetries(engine);
    RegisterClearTakesBackAppliedQuery(engine);
    RegisterTitleSearchFiltersRows(engine);
    RegisterJqlReplacesViewQuery(engine);
    RegisterTicketKeyJumpsToLoadedRow(engine);
    RegisterTitleSearchUsesTheSharedMatcher(engine);
    RegisterUnbalancedQueryExplainedEnterKeepsViewQuery(engine);
    RegisterTrackerRefusalShownUnderBox(engine);
    RegisterTrackerRefusalStaysOnItsPane(engine);
    RegisterFieldPrefixOffersFieldEnterFiltersTitles(engine);
    RegisterEscClosesListThenClears(engine);
    RegisterEmptyBoxListsRecentQueries(engine);
    RegisterEscDropsTheHighlightedRow(engine);
    RegisterClickPicksRow(engine);
    RegisterCloseMatchesHint(engine);
    RegisterTabTakesHighlightedSuggestion(engine);
    RegisterCtrlTabOnHighlightedSuggestion(engine);
    RegisterGitHubPaneNamesIgnoredClauses(engine);
    RegisterGitHubPaneEnterAppliesAndRecents(engine);
    RegisterGitHubPaneUserInfoAddToQuery(engine);
    RegisterUserSearchLatchesItsPane(engine);
    RegisterClearOnTitleSearchKeepsViewQuery(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
