// grid_facet_chips.test.cpp — bucket-E (ImGui Test Engine) coverage for the facet chip row under a grid pane's
// toolbar (docs/plans/input-ux-w3-filter-without-jql.md S6). It drives the LIVE row the booted app draws in the
// focused pane: "+ Filter", its field menu, the shared dropdown picker and a chip's remove cross, and observes the
// pane's own view query through the chip row's memo (GridPane::facetSource, re-read from the live view each frame).
//
// WHAT THIS LOCKS IN, on the deterministic Jira fixture (SMATCHET_TEST_JIRA_BACKEND_FIXTURE → SMAT-1 "In Progress",
// SMAT-2 "Open"):
//   1. + Filter → Status → "Open" adds `status = "Open"` to the view's query as an unsaved edit (the strip is raised),
//      and the chip's cross removes it again.
//   2. A chip edit latched from a query the view no longer holds, or for another view, is dropped; a second edit made
//      while the first is still unsaved is applied.
//   3. + Filter on an OR query wraps it, and the added condition is a chip that can be removed.
//   4. A pick on the second of two status chips changes the second clause only.
//   5. grid.search.add_filter opens the menu.
//   6. A chip applied from an empty search box shows the tracker's refusal under the box, and Esc clears it.
//   7. A shown refusal goes when the unsaved-query strip's Discard puts the saved query back.
//
//   8. On a GitHub pane `is:closed` is a status chip, and a value picked in it replaces the clause.
//   9. On a GitHub pane the assignee picker lists the people of the loaded rows, or says that none are known.
//
// The Linear and Plane cases (a locked field, a disabled + Filter on Plane) and GitHub's single-select label picker
// are pinned in bucket A (tests/Core/GridFacetChipsPure.test.cpp).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "ConfigManager.h"
#include "FakeTrackerClient.h" // SetFetchIssuesError: the tracker refuses the chip's query
#include "GridPane.h"
#include "ITrackerBackend.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h" // UiDrawSession, focusedPane(), the deferred-action latch
#include "Tracker/QueryFacetClausesPure.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/SmatchetInlineError.h" // InlineErrorTextForTests: the line under the box
#include "two_tracker_panes.h"      // a GitHub pane beside the Jira one

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace qf = query_facets;

const char* kPrimaryWindow = "Smatchet - Active Project";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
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

// Fixture gate, app gate, sync, the primary pane focused and its chip row drawn. Returns nullptr after a logged
// skip or a failed check.
AppController* PrepareChips(ImGuiTestContext* ctx) {
    if (!FixtureEnvSet()) {
        ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
        return nullptr;
    }
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
        return nullptr;
    }
    app->SyncWithBackend();
    const bool synced = YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); });
    IM_CHECK_NO_RET(synced);
    const bool haveTickets = synced && !app->GetActiveTickets().empty();
    IM_CHECK_NO_RET(haveTickets);
    if (!haveTickets) {
        return nullptr;
    }
    const bool live = YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        const ImGuiWindow* win = ImGui::FindWindowByName(kPrimaryWindow);
        return win != nullptr && win->Active && g_ui.gridPanesLoaded && g_ui.focusedPane().facetParsed;
    });
    IM_CHECK_NO_RET(live);
    if (!live) {
        return nullptr;
    }
    ctx->SetRef(kPrimaryWindow);
    const bool rowLive = YieldUntil(ctx, [ctx] { return ctx->ItemExists("facet_row/###facet_add"); });
    IM_CHECK_NO_RET(rowLive);
    return rowLive ? app : nullptr;
}

// The pane's own view query, as the chip row read it this frame.
const std::string& PaneQuery() { return g_ui.focusedPane().facetSource; }

std::string WithClause(const std::string& query, const char* field, const char* value) {
    qf::FacetClause c;
    c.FieldId = field;
    c.Values.push_back(value);
    return qf::AddFacetClause(query, qf::FacetDialect::Jql, c);
}

// Index of the first chip on `field`, or -1.
int ChipIndex(const char* field, int nth = 0) {
    const std::vector<qf::FacetClause>& chips = g_ui.focusedPane().facetParse.Clauses;
    for (std::size_t i = 0; i < chips.size(); ++i) {
        if (chips[i].FieldId == field && nth-- == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Applies `query` to the pane's view through the search box, as the user would type it.
bool ApplyTypedQuery(ImGuiTestContext* ctx, const char* query, const char* window = kPrimaryWindow) {
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    ctx->SetRef(window);
    ctx->ItemInput("##GridFilter");
    ctx->KeyChars(query);
    ctx->KeyPress(ImGuiKey_Enter);
    const bool applied = YieldUntil(ctx, [query] { return PaneQuery() == query; });
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    ctx->Yield();
    return applied;
}

// In the open picker: types `value` into its filter, toggles (or picks) the highlighted row, and closes the list.
void PickInOpenPicker(ImGuiTestContext* ctx, const char* value) {
    ctx->Yield();
    ctx->KeyChars(value);
    ctx->Yield();
    ctx->KeyPress(ImGuiKey_Enter);
    ctx->Yield();
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        ctx->KeyPress(ImGuiKey_Escape); // a tick-box list applies when it closes
    }
    ctx->Yield();
}

// + Filter → the field `fieldId` (menu items carry the field id, not the localized label), then `value` in its picker.
void AddFilter(ImGuiTestContext* ctx, const char* fieldId, const char* value) {
    ctx->SetRef(kPrimaryWindow);
    ctx->ItemClick("facet_row/###facet_add");
    ctx->Yield();
    ctx->ItemClick((std::string("//$FOCUSED/###") + fieldId).c_str());
    PickInOpenPicker(ctx, value);
}

void RemoveChip(ImGuiTestContext* ctx, int index) {
    ctx->SetRef(kPrimaryWindow);
    ctx->ItemClick((std::string("facet_row/$$") + std::to_string(index) + "/###facet_remove").c_str());
}

void Latch(const std::string& newQuery, const std::string& source, const std::string& viewId) {
    GridPane& pane = g_ui.focusedPane();
    g_ui.paneDeferredActionPaneId = pane.id;
    g_ui.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridFacetApply;
    g_ui.paneDeferredSearchText = newQuery;
    g_ui.paneDeferredFacetSource = source;
    g_ui.paneDeferredFacetViewId = viewId;
}

void RegisterAddAndRemoveStatusChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "Status_AddRewritesQueryRaisesStrip_RemoveRestores");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareChips(ctx) == nullptr) {
            return;
        }
        // Starts from a status-free query, so a status clause another test left behind cannot hide the add.
        const std::string original = PaneQuery();
        const char* kBase = "priority = \"High\"";
        IM_CHECK_NO_RET(ApplyTypedQuery(ctx, kBase));
        const std::string base = kBase;
        const std::string want = WithClause(base, "status", "Open");
        IM_CHECK_NO_RET(want != base);
        g_ui.viewsDirty = false;

        AddFilter(ctx, "status", "Open");
        const bool added = YieldUntil(ctx, [&] { return PaneQuery() == want; });
        IM_CHECK_NO_RET(added);
        IM_CHECK_NO_RET(g_ui.viewsDirty); // an unsaved edit: the Save / Discard strip decides it
        const int chip = ChipIndex("status");
        IM_CHECK_NO_RET(chip >= 0);
        if (chip < 0) {
            return;
        }

        RemoveChip(ctx, chip);
        const bool restored = YieldUntil(ctx, [&] { return PaneQuery() == base; });
        IM_CHECK_NO_RET(restored);

        Latch(original, PaneQuery(), g_ui.focusedPane().viewId); // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == original; }));
    };
}

// Whether the grid tried to empty cells: summary is required, so Delete on it leaves this notice and writes nothing.
bool GridClearWasTried() {
    const std::vector<ToastHistoryEntry>& all = SmatchetToastManager::Instance().History();
    return std::any_of(all.begin(), all.end(), [](const ToastHistoryEntry& entry) {
        return entry.Title == SmatchetLocalization::T("grid.clear.title", "Clear cells");
    });
}

// Delete on a chip hands the focus to the next one, then to "+ Filter": the Delete after the last chip never clears the
// grid's active cell (#2913).
void RegisterDeleteTwiceSparesTheGrid(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "DeleteAfterTheLastChipSparesTheGrid");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareChips(ctx) == nullptr) {
            return;
        }
        const std::string original = PaneQuery();
        IM_CHECK_NO_RET(ApplyTypedQuery(ctx, "status = \"Open\" AND priority = \"High\""));
        IM_CHECK(g_ui.focusedPane().facetChipText.size() == 2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.focusedPane().filteredIndices.empty(); }));

        // The summary cell of the first row is active: Delete on it is refused with a notice, so nothing is written.
        GridPane& pane = g_ui.focusedPane();
        const std::vector<std::string>& keys = pane.lastDrawnColumnKeys;
        const auto summary = std::find(keys.begin(), keys.end(), "field:summary");
        IM_CHECK(summary != keys.end() && pane.ticketsSnapshot && !pane.filteredIndices.empty());
        pane.gridState.ActiveIssueId = (*pane.ticketsSnapshot)[pane.filteredIndices.front()].id;
        pane.gridState.ActiveFieldId = "summary";
        ctx->Yield(2);
        IM_CHECK(pane.gridState.ActiveCol == static_cast<int>(summary - keys.begin()));

        ctx->SetRef(kPrimaryWindow);
        const ImGuiTestItemInfo chip =
            ctx->ItemInfo((std::string("facet_row/$$1/") + g_ui.focusedPane().facetChipText[1]).c_str());
        IM_CHECK(chip.ID != 0 && chip.Window != nullptr);
        ImGui::SetFocusID(chip.ID, chip.Window);
        ctx->Yield();
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
        ctx->KeyPress(ImGuiKey_Delete);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPane().facetChipText.size() == 1; }));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Delete); // the chip that is left took the focus
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPane().facetChipText.empty(); }));
        ctx->Yield(2);
        const ImGuiTestItemInfo add = ctx->ItemInfo("facet_row/###facet_add");
        IM_CHECK_NO_RET(add.ID != 0 && GImGui->NavId == add.ID);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(5);
        IM_CHECK_NO_RET(!GridClearWasTried());
        const std::string empty = PaneQuery();

        // Another cell picked: the grid has Delete again.
        pane.gridState.ActiveIssueId.clear();
        ctx->Yield(2);
        IM_CHECK_NO_RET(!pane.facetRemoval.OnAddButton);

        pane.gridState.ClearActiveCell();
        Latch(original, empty, pane.viewId); // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == original; }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// Runs a command on a worker (its handler blocks on the UI thread) while frames keep stepping.
smatchet::cmd::CommandResult Run(ImGuiTestContext* ctx, AppController* app, const char* name, const char* arg = nullptr,
                                 const std::string& value = std::string()) {
    nlohmann::json args = nlohmann::json::object();
    if (arg != nullptr) {
        args[arg] = value;
    }
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app, name, args] {
        smatchet::cmd::CommandContext cmdCtx;
        cmdCtx.Threading = app;
        cmdCtx.ConfirmedDestructive = true; // view.delete
        return app->Commands().Dispatch(name, args, cmdCtx);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    ctx->Yield(3);
    return pending.get();
}

// The query the view holds in the store, or "(none)" when there is no such view.
std::string StoredQuery(ImGuiTestContext* ctx, AppController* app, const std::string& viewId) {
    const smatchet::cmd::CommandResult r = Run(ctx, app, "view.list");
    if (r.Ok && r.Data && r.Data->contains("items")) {
        for (const nlohmann::json& item : (*r.Data)["items"]) {
            if (item.value("id", std::string()) == viewId) {
                return item.value("jql", std::string());
            }
        }
    }
    return "(none)";
}

const char* const kUnsaved = "summary ~ unsaved2918";

// The focused view and two more, for the tests that leave it with an unsaved query. The switch used to write that
// query over the saved one (#2918).
struct LeavingView {
    ImGuiTestContext* Ctx = nullptr;
    AppController* App = nullptr;
    std::string Home;
    std::string Saved; ///< the query Home has in the store
    std::vector<std::string> Others;

    // A new view, made the active one.
    std::string Create(const char* name) {
        const smatchet::cmd::CommandResult r = Run(Ctx, App, "view.create", "name", name);
        IM_CHECK_NO_RET(r.Ok && r.Data);
        const std::string id = r.Ok && r.Data ? r.Data->value("id", std::string()) : std::string();
        Others.push_back(id);
        return id;
    }

    bool Setup(ImGuiTestContext* ctx) {
        Ctx = ctx;
        App = PrepareChips(ctx);
        if (App == nullptr) {
            return false;
        }
        Home = g_ui.focusedPane().viewId;
        Saved = StoredQuery(ctx, App, Home);
        IM_CHECK_NO_RET(!Saved.empty() && Saved != kUnsaved);
        return !Create("zz leaving 1").empty() && !Create("zz leaving 2").empty(); // so "next" is never Home itself
    }

    bool Activate(const std::string& id) { return Run(Ctx, App, "view.activate", "id", id).Ok; }

    // Home in the focused pane, with the unsaved query applied.
    void TypeOnHome() {
        IM_CHECK_NO_RET(Activate(Home));
        IM_CHECK_NO_RET(YieldUntil(Ctx, [this] { return g_ui.focusedPane().viewId == Home && PaneQuery() == Saved; }));
        IM_CHECK_NO_RET(ApplyTypedQuery(Ctx, kUnsaved, g_ui.focusedPane().cachedWindowName.c_str()));
        IM_CHECK_NO_RET(g_ui.viewsDirty);
    }

    // The view as the views file holds it; an empty one when it has none. Saves are written by a worker.
    static ViewDefinition InFile(const std::string& id) {
        const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        const auto bucket = disk.Backends.find(ConfigManager::NormalizeViewsBackendKey(g_ui.cfg.TrackerType));
        if (bucket != disk.Backends.end()) {
            for (const ViewDefinition& view : bucket->second.Views) {
                if (view.Id == id) {
                    return view;
                }
            }
        }
        return ViewDefinition();
    }

    // The unsaved query ended; the store and the file hold the saved one.
    void CheckLeft(const char* how) {
        const bool ended = YieldUntil(Ctx, [this] { return !g_ui.viewsDirty && g_ui.focusedPane().viewId != Home; });
        const std::string now = StoredQuery(Ctx, App, Home);
        if (!ended || now != Saved) {
            Ctx->LogError("%s: ended=%d, the view holds '%s'", how, ended ? 1 : 0, now.c_str());
        }
        IM_CHECK_NO_RET(ended && now == Saved);
        IM_CHECK_NO_RET(YieldUntil(Ctx, [this] { return InFile(Home).Jql == Saved; }));
    }

    void Teardown() {
        for (const std::string& id : Others) {
            IM_CHECK_NO_RET(Run(Ctx, App, "view.delete", "id", id).Ok);
        }
        IM_CHECK_NO_RET(Activate(Home));
        IM_CHECK_STR_EQ_NO_RET(StoredQuery(Ctx, App, Home).c_str(), Saved.c_str());
        SmatchetToastManager::Instance().DismissAllLive();
    }
};

void RegisterSwitchEndsUnsavedQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "UnsavedQueryEndsOnAViewSwitch");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LeavingView v;
        if (!v.Setup(ctx)) {
            return;
        }
        v.TypeOnHome();
        IM_CHECK_NO_RET(v.Activate(v.Others[0]));
        v.CheckLeft("view.activate");

        v.TypeOnHome();
        IM_CHECK_NO_RET(Run(ctx, v.App, "view.next").Ok);
        v.CheckLeft("view.next");

        v.TypeOnHome();
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("##ViewSelectorCombo");
        PickInOpenPicker(ctx, "zz leaving 1");
        v.CheckLeft("the header's view picker");
        v.Teardown();
    };
}

void RegisterCreateAndDeleteKeepSavedQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "UnsavedQueryIsNotSavedByACreateOrDelete");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LeavingView v;
        if (!v.Setup(ctx)) {
            return;
        }
        v.TypeOnHome();
        v.Create("zz leaving 3");
        v.CheckLeft("view.create");

        v.TypeOnHome(); // what "Save as new" asks for: the query moves to the new view
        g_ui.viewsPendingCreatePayload = ViewDefinition();
        g_ui.viewsPendingCreatePayload.Name = "zz leaving 4";
        g_ui.viewsPendingCreatePayload.Jql = kUnsaved;
        g_ui.viewsPendingCreateAdoptCfg = true;
        g_ui.viewsPendingCreate = true;
        v.CheckLeft("a new view with the query");
        const std::string copyId = g_ui.focusedPane().viewId;
        IM_CHECK_STR_EQ_NO_RET(StoredQuery(ctx, v.App, copyId).c_str(), kUnsaved);

        v.TypeOnHome(); // deleting another view leaves the unsaved query on screen
        g_ui.viewsPendingDeleteId = copyId;
        g_ui.viewsPendingDeleteToastName = "zz leaving 4";
        g_ui.viewsPendingDeleteActive = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        IM_CHECK_STR_EQ_NO_RET(StoredQuery(ctx, v.App, copyId).c_str(), "(none)");
        IM_CHECK_STR_EQ_NO_RET(PaneQuery().c_str(), kUnsaved);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [&] { return v.InFile(copyId).Id.empty() && v.InFile(v.Home).Jql == v.Saved; }));
        IM_CHECK_NO_RET(v.Activate(v.Others[0]));
        v.CheckLeft("a switch after the delete");
        v.Teardown();
    };
}

// The commands that change a view's columns or name write the file; the query on screen is still not saved. A query
// given to view.update is.
void RegisterUpdateKeepsQueryUnsaved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "ViewCommandsDoNotSaveTheUnsavedQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LeavingView v;
        if (!v.Setup(ctx)) {
            return;
        }
        std::string name;
        IM_CHECK(YieldUntil(ctx, [&] {
            name = v.InFile(v.Home).Name; // written by a worker: not there at once
            return !name.empty();
        }));
        v.TypeOnHome();
        IM_CHECK_NO_RET(Run(ctx, v.App, "view.update", "name", "zz renamed").Ok);
        const bool kept = YieldUntil(ctx, [&] {
            const ViewDefinition file = v.InFile(v.Home);
            return file.Name == "zz renamed" && file.Jql == v.Saved;
        });
        IM_CHECK_NO_RET(kept);
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        IM_CHECK_STR_EQ_NO_RET(PaneQuery().c_str(), kUnsaved);

        const char* const kGiven = "summary ~ given2918";
        IM_CHECK_NO_RET(Run(ctx, v.App, "view.update", "jql", kGiven).Ok);
        IM_CHECK_NO_RET(!g_ui.viewsDirty && !g_ui.viewsHasOriginalSnapshot);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return v.InFile(v.Home).Jql == kGiven; }));

        IM_CHECK_NO_RET(Run(ctx, v.App, "view.update", "name", name).Ok);
        IM_CHECK_NO_RET(Run(ctx, v.App, "view.update", "jql", v.Saved).Ok);
        v.Teardown();
    };
}

void RegisterPaneCloseEndsUnsavedQuery(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "UnsavedQueryEndsWhenItsPaneCloses");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        LeavingView v;
        if (!v.Setup(ctx)) {
            return;
        }
        v.TypeOnHome();
        IM_CHECK_NO_RET(Run(ctx, v.App, "pane.duplicate").Ok);
        const bool opened = YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 2 && g_ui.focusedPaneId != "main"; });
        IM_CHECK_NO_RET(opened);
        ctx->Yield(10);
        IM_CHECK_NO_RET(g_ui.viewsDirty); // a second pane on the same view shares the query
        IM_CHECK_STR_EQ_NO_RET(PaneQuery().c_str(), kUnsaved);

        // The first pane on another view, the second one on Home: closing it hands over to that other view.
        IM_CHECK_NO_RET(Run(ctx, v.App, "pane.focus", "id", "main").Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPaneId == "main"; }));
        IM_CHECK_NO_RET(v.Activate(v.Others[0]));
        v.CheckLeft("a switch with the view open in the other pane");
        IM_CHECK_NO_RET(Run(ctx, v.App, "pane.next").Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPaneId != "main"; }));
        ctx->Yield(5);
        v.TypeOnHome();
        IM_CHECK_NO_RET(Run(ctx, v.App, "pane.close").Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; }));
        v.CheckLeft("closing the pane");
        v.Teardown();
    };
}

void RegisterStaleEditDroppedSecondEditApplied(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "StaleEditDropped_SecondUnsavedEditApplied");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareChips(ctx) == nullptr) {
            return;
        }
        const std::string base = PaneQuery();
        const std::string viewId = g_ui.focusedPane().viewId;

        // Computed from a query the view no longer holds (a Discard, a sync or another apply came in between).
        Latch(WithClause("project = OTHER", "status", "Open"), "project = OTHER", viewId);
        for (int i = 0; i < 5; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(PaneQuery() == base);
        // Computed on another view that happens to hold the same query.
        Latch(WithClause(base, "status", "Open"), base, viewId + "-other");
        for (int i = 0; i < 5; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(PaneQuery() == base);

        // Two edits in a row, the second computed from the first while it is still unsaved: both land.
        const std::string first = WithClause(base, "status", "Open");
        Latch(first, base, viewId);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == first; }));
        const std::string second = WithClause(first, "priority", "High");
        Latch(second, first, viewId);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == second; }));

        // Teardown: the view's query as it was.
        Latch(base, second, viewId);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == base; }));
    };
}

void RegisterOrQueryWrapsAndChipRemoves(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "OrQuery_AddWrapsIt_AddedChipRemoves");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareChips(ctx) == nullptr) {
            return;
        }
        const std::string base = PaneQuery();
        const char* kOr = "status = \"Open\" OR status = \"In Progress\"";
        IM_CHECK_NO_RET(ApplyTypedQuery(ctx, kOr));
        IM_CHECK_NO_RET(!g_ui.focusedPane().facetParse.Chippable); // the chip row shows "Custom query"

        AddFilter(ctx, "priority", "High");
        const std::string want = std::string("(") + kOr + ") AND priority = \"High\"";
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == want; }));
        const int chip = ChipIndex("priority");
        IM_CHECK_NO_RET(chip >= 0);
        if (chip >= 0) {
            RemoveChip(ctx, chip);
            const std::string grouped = std::string("(") + kOr + ")";
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == grouped; }));
        }

        Latch(base, PaneQuery(), g_ui.focusedPane().viewId); // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == base; }));
    };
}

void RegisterSecondOfTwoChipsEdited(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "PickOnSecondOfTwoStatusChips_ChangesSecondOnly");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (PrepareChips(ctx) == nullptr) {
            return;
        }
        const std::string base = PaneQuery();
        IM_CHECK_NO_RET(ApplyTypedQuery(ctx, "status = \"Open\" AND status = \"In Progress\""));
        const int second = ChipIndex("status", 1);
        IM_CHECK_NO_RET(second == 1);
        if (second != 1) {
            return;
        }
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemClick("facet_row/$$1/###facet_chip");
        PickInOpenPicker(ctx, "Open"); // ticks Open beside the In Progress the chip holds

        const bool changed = YieldUntil(ctx, [] {
            const std::vector<qf::FacetClause>& chips = g_ui.focusedPane().facetParse.Clauses;
            return chips.size() == 2 && chips[1].Values.size() == 2;
        });
        IM_CHECK_NO_RET(changed);
        const std::vector<qf::FacetClause>& chips = g_ui.focusedPane().facetParse.Clauses;
        if (chips.size() == 2) {
            IM_CHECK_NO_RET(chips[0].Values == std::vector<std::string>{"Open"});
            IM_CHECK_NO_RET(chips[0].Op == qf::FacetOp::Eq);
        }

        Latch(base, PaneQuery(), g_ui.focusedPane().viewId); // teardown
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == base; }));
    };
}

void RegisterAddFilterCommandOpensMenu(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "AddFilterCommand_OpensTheMenu");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareChips(ctx);
        if (app == nullptr) {
            return;
        }
        // The handler hops to the UI thread and blocks on it, so it runs on a worker while frames keep stepping.
        std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app] {
            smatchet::cmd::CommandContext cmdCtx;
            cmdCtx.Threading = app;
            return app->Commands().Dispatch("grid.search.add_filter", nlohmann::json::object(), cmdCtx);
        });
        while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(pending.get().Ok);
        const bool open = YieldUntil(ctx, [ctx] { return ctx->ItemExists("//$FOCUSED/###status"); });
        IM_CHECK_NO_RET(open);
        IM_CHECK_NO_RET(g_ui.focusedPane().gridFacetMenuFramesLeft == 0);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
    };
}

const char* const kRefusalReason = "Field 'zqxchiprefused' does not exist or you do not have permission to view it.";

bool RefusalShownOn(const GridPane& pane) {
    return pane.gridSearchRejection.Id == TrackerParseExplain::ParseMessageId::QueryRejectedByTracker &&
           pane.gridSearchRejection.Arg == kRefusalReason;
}

// The fixture's backend as the scripted fake, or null (checked).
smatchet_tests::FakeTrackerClient* FakeBackend(AppController& app, std::shared_ptr<ITrackerBackend>& hold) {
    hold = app.BackendShared();
    auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(hold.get());
    IM_CHECK_NO_RET(fake != nullptr);
    return fake;
}

// Applies a status chip from an empty box with the tracker scripted to refuse it, and waits for the refusal to show
// under the still-empty box in the tracker's own words. Returns whether it showed.
bool ShowChipRefusal(ImGuiTestContext* ctx, smatchet_tests::FakeTrackerClient& fake, const std::string& base,
                     const std::string& viewId) {
    g_ui.focusedPane().gridSearchBuf[0] = '\0';
    fake.SetFetchIssuesError(TrackerErrorInvalidRequest(kRefusalReason, 400));
    smatchet::ui::ResetInlineErrorForTests();

    const std::string withChip = WithClause(base, "status", "Open");
    Latch(withChip, base, viewId);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == withChip; })); // the chip apply went through
    IM_CHECK_NO_RET(g_ui.focusedPane().gridSearchBuf[0] == '\0');              // and left the box empty
    const bool refused = YieldUntil(ctx, [] { return RefusalShownOn(g_ui.focusedPane()); }, 1200);
    IM_CHECK_NO_RET(refused);
    if (refused) { // the line is drawn under the empty box, in the tracker's own words
        const std::string expected = TrackerParseExplain::DescribeParseMessage(g_ui.focusedPane().gridSearchRejection);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return smatchet::ui::InlineErrorTextForTests() == expected; }));
        IM_CHECK_NO_RET(expected.find(kRefusalReason) != std::string::npos);
    }
    return refused;
}

// Teardown: the fixture's rows again (set while no sync runs: the worker reads them unguarded), and the view's query
// as it was.
void RestoreAfterRefusal(ImGuiTestContext* ctx, AppController& app, smatchet_tests::FakeTrackerClient& fake,
                         const std::vector<CachedTicket>& rows, const std::string& base, const std::string& viewId) {
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app.IsSyncPendingOrActive(); }));
    fake.SetFetchIssuesResult(rows, /*fullSyncCompleted=*/true);
    if (PaneQuery() != base) {
        Latch(base, PaneQuery(), viewId);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == base; }));
    }
    app.SyncWithBackend();
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app.IsSyncPendingOrActive(); }));
    g_ui.viewsDirty = false;
    g_ui.viewsHasOriginalSnapshot = false;
    smatchet::ui::ResetInlineErrorForTests();
}

// A chip applied from an empty search box arms the same reject watch as a typed apply: the tracker's refusal shows
// under the box even though the box stays empty, and Esc in the box clears it.
void RegisterChipRefusalShownFromEmptyBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "ChipFromEmptyBox_TrackerRefusalShown_EscClears");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareChips(ctx);
        if (app == nullptr) {
            return;
        }
        const std::vector<CachedTicket> rows = app->GetActiveTickets();
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = FakeBackend(*app, hold);
        if (fake == nullptr) {
            return;
        }
        const std::string base = PaneQuery();
        const std::string viewId = g_ui.focusedPane().viewId;
        ShowChipRefusal(ctx, *fake, base, viewId);

        // Esc in the box drops the answer (a first Esc may only close the recents list the empty box shows).
        ctx->SetRef(kPrimaryWindow);
        ctx->ItemInput("##GridFilter");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
        if (g_ui.focusedPane().gridSearchRejection.IsError()) {
            ctx->KeyPress(ImGuiKey_Escape);
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.focusedPane().gridSearchRejection.IsError(); }));
        RestoreAfterRefusal(ctx, *app, *fake, rows, base, viewId);
    };
}

// The unsaved-query strip is a child window of the pane's own window, named "<pane window>/##UnsavedQueryStrip_<id>".
ImGuiWindow* FindUnsavedQueryStrip(const std::string& paneWindow) {
    const std::string prefix = paneWindow + "/##UnsavedQueryStrip";
    const ImGuiContext& g = *GImGui;
    for (int i = 0; i < g.Windows.Size; ++i) {
        ImGuiWindow* w = g.Windows[i];
        if (w != nullptr && w->Name != nullptr && w->Active &&
            std::strncmp(w->Name, prefix.c_str(), prefix.size()) == 0) {
            return w;
        }
    }
    return nullptr;
}

// A shown refusal is about the query the chip applied; the unsaved-query strip's Discard puts the saved query back,
// so the refusal goes with it even though the search box was never touched.
void RegisterChipRefusalDroppedByDiscard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "ChipRefusalShown_StripDiscardClears");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareChips(ctx);
        if (app == nullptr) {
            return;
        }
        const std::vector<CachedTicket> rows = app->GetActiveTickets();
        std::shared_ptr<ITrackerBackend> hold;
        smatchet_tests::FakeTrackerClient* fake = FakeBackend(*app, hold);
        if (fake == nullptr) {
            return;
        }
        const std::string base = PaneQuery();
        const std::string viewId = g_ui.focusedPane().viewId;
        g_ui.viewsDirty = false; // the strip's Discard restores the query the chip apply snapshots, not an older one
        g_ui.viewsHasOriginalSnapshot = false;
        if (ShowChipRefusal(ctx, *fake, base, viewId)) {
            IM_CHECK_NO_RET(g_ui.viewsDirty); // the chip apply raised the Save / Discard strip
            ImGuiWindow* strip = FindUnsavedQueryStrip(g_ui.focusedPane().cachedWindowName);
            IM_CHECK_NO_RET(strip != nullptr);
            if (strip != nullptr) {
                ctx->SetRef(strip->ID);
                ctx->ItemClick("Discard");
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PaneQuery() == base; }));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.focusedPane().gridSearchRejection.IsError(); }));
        }
        RestoreAfterRefusal(ctx, *app, *fake, rows, base, viewId);
    };
}

// The chips read a query as their own pane's tracker does: on a Jira pane `is:closed` is no chip.
void RegisterGitHubStatusChip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "GitHubPane_IsClosedIsAStatusChip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareChips(ctx);
        if (app == nullptr) {
            return;
        }
        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            const std::string window = std::string("//") + gitHub.WindowName();
            IM_CHECK_NO_RET(ApplyTypedQuery(ctx, "is:closed", window.c_str()));
            const int chip = ChipIndex("status");
            IM_CHECK_NO_RET(chip >= 0);
            if (chip >= 0) {
                const std::vector<std::string> values =
                    g_ui.focusedPane().facetParse.Clauses[static_cast<std::size_t>(chip)].Values;
                IM_CHECK_NO_RET(values.size() == 1 && values.front() == "Closed");
                ctx->SetRef(window.c_str());
                ctx->ItemClick((std::string("facet_row/$$") + std::to_string(chip) + "/###facet_chip").c_str());
                PickInOpenPicker(ctx, "Open");
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return PaneQuery() == "status = \"Open\""; }));
            }
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

// Case 9 — the people pickers of a GitHub pane list the people of its loaded rows (no roster is ever fetched there),
// and say so when nobody but the signed-in user is known.
void RegisterGitHubPeopleFromRows(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridFacetChips", "GitHubPane_PeopleComeFromTheRows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = PrepareChips(ctx);
        if (app == nullptr) {
            return;
        }
        g_ui.gridFacetPeopleSeen.clear();
        two_tracker::GitHubPane gitHub;
        const bool open = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(open);
        if (open) {
            const std::string window = std::string("//") + gitHub.WindowName();
            // A new pane starts with the query an earlier case left behind, which GitHub may not read as filters.
            IM_CHECK_NO_RET(ApplyTypedQuery(ctx, "is:open", window.c_str()));
            const auto openPicker = [&](const char* fieldId) {
                ctx->SetRef(window.c_str());
                ctx->ItemClick("facet_row/###facet_add");
                ctx->Yield();
                ctx->ItemClick((std::string("//$FOCUSED/###") + fieldId).c_str());
                ctx->Yield(2);
            };
            const auto listed = [](const char* id) {
                const std::vector<std::string>& ids = g_ui.gridFacetPicker.Ids;
                return std::find(ids.begin(), ids.end(), id) != ids.end();
            };
            openPicker("assignee");
            IM_CHECK_NO_RET(g_ui.gridFacetPicker.Open && g_ui.gridFacetPicker.NoPeople);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);

            // Linear's catalog names the team's members (GitHub's does not, but the picker reads both alike).
            TrackerFieldCatalogResult catalog = two_tracker::GitHubPane::StatusAndSummary();
            TrackerField assignee;
            assignee.Id = "assignee";
            assignee.Name = "Assignee";
            assignee.AllowedValueOptions.emplace_back();
            assignee.AllowedValueOptions.back().Id = "id-of-teammate";
            assignee.AllowedValueOptions.back().Value = "teammate";
            catalog.Fields.push_back(assignee);
            IM_CHECK_NO_RET(gitHub.LoadCatalog(ctx, *app, catalog));
            openPicker("assignee");
            IM_CHECK_NO_RET(listed("teammate") && !g_ui.gridFacetPicker.NoPeople);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);

            std::vector<CachedTicket> rows(2);
            rows[0].id = "ui-test-owner/ui-test-repo#1";
            rows[0].fieldValues["assignee"] = "octocat";
            rows[0].fieldValues["reporter"] = "hubot";
            rows[1].id = "ui-test-owner/ui-test-repo#2";
            rows[1].fieldValues["assignee"] = "monalisa";
            rows[1].fieldValues["reporter"] = "hubot";
            // Served by the pane's own client, as its sync would.
            gitHub.Client()->SetFetchIssuesResult(std::move(rows), /*fullSyncCompleted=*/true);
            app->SyncWithBackend();
            IM_CHECK_NO_RET(YieldUntil(ctx, [app] {
                const std::shared_ptr<const std::vector<CachedTicket>>& shown = g_ui.focusedPane().ticketsSnapshot;
                return !app->IsSyncPendingOrActive() && shown && shown->size() == 2;
            }));
            openPicker("assignee");
            IM_CHECK_NO_RET(listed("octocat") && listed("monalisa") && !listed("hubot"));
            IM_CHECK_NO_RET(!g_ui.gridFacetPicker.NoPeople);
            PickInOpenPicker(ctx, "octocat");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return PaneQuery().find("octocat") != std::string::npos; }));

            // The filter leaves only that person's rows; the others stay on offer.
            std::vector<CachedTicket> filtered(1);
            filtered[0].id = "ui-test-owner/ui-test-repo#1";
            filtered[0].fieldValues["assignee"] = "octocat";
            gitHub.Client()->SetFetchIssuesResult(std::move(filtered), /*fullSyncCompleted=*/true);
            app->SyncWithBackend();
            IM_CHECK_NO_RET(YieldUntil(ctx, [app] {
                const std::shared_ptr<const std::vector<CachedTicket>>& shown = g_ui.focusedPane().ticketsSnapshot;
                return !app->IsSyncPendingOrActive() && shown && shown->size() == 1;
            }));
            ctx->SetRef(window.c_str());
            const int chip = ChipIndex("assignee");
            IM_CHECK_NO_RET(chip >= 0);
            ctx->ItemClick((std::string("facet_row/$$") + std::to_string(chip) + "/###facet_chip").c_str());
            ctx->Yield(2);
            IM_CHECK_NO_RET(listed("monalisa"));
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

} // namespace

extern "C" void SmatchetRegisterGridFacetChipsTests(ImGuiTestEngine* engine) {
    RegisterAddAndRemoveStatusChip(engine);
    RegisterDeleteTwiceSparesTheGrid(engine);
    RegisterSwitchEndsUnsavedQuery(engine);
    RegisterCreateAndDeleteKeepSavedQuery(engine);
    RegisterUpdateKeepsQueryUnsaved(engine);
    RegisterPaneCloseEndsUnsavedQuery(engine);
    RegisterStaleEditDroppedSecondEditApplied(engine);
    RegisterOrQueryWrapsAndChipRemoves(engine);
    RegisterSecondOfTwoChipsEdited(engine);
    RegisterAddFilterCommandOpensMenu(engine);
    RegisterChipRefusalShownFromEmptyBox(engine);
    RegisterChipRefusalDroppedByDiscard(engine);
    RegisterGitHubStatusChip(engine);
    RegisterGitHubPeopleFromRows(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
